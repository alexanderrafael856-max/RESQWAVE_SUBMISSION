#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "app_config.h"
#include "rw_protocol.h"

#define WIFI_CONNECTED_BIT BIT0
#define TX_TASK_STACK      4096
#define TX_TASK_PRIORITY   8

static const char *TAG = "RQW_TX_V2";
static EventGroupHandle_t s_wifi_events;
static esp_netif_t *s_sta_netif;
static TaskHandle_t s_tx_task_handle;
static esp_timer_handle_t s_tx_timer;
static uint8_t s_tx_mac[6] = RW_TX_MAC_BYTES;
static uint32_t s_sequence;
static uint64_t s_sent_ok;
static uint64_t s_send_errors;
static uint64_t s_timer_coalesced;

static void tx_timer_callback(void *arg)
{
    (void)arg;
    if (s_tx_task_handle != NULL) {
        xTaskNotifyGive(s_tx_task_handle);
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "Wi-Fi started; connecting to configured AP");
        (void)esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT);
        ESP_LOGW(TAG, "Wi-Fi disconnected; reconnecting");
        (void)esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static void nvs_init_checked(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

static void wifi_init_station(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    assert(s_sta_netif != NULL);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_mac(WIFI_IF_STA, s_tx_mac));
    ESP_ERROR_CHECK(esp_wifi_set_bandwidth(WIFI_IF_STA, RW_WIFI_BANDWIDTH));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    wifi_config_t wifi_cfg = {0};
    strlcpy((char *)wifi_cfg.sta.ssid, RW_WIFI_SSID, sizeof(wifi_cfg.sta.ssid));
    strlcpy((char *)wifi_cfg.sta.password, RW_WIFI_PASSWORD, sizeof(wifi_cfg.sta.password));
    wifi_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_cfg.sta.pmf_cfg.capable = true;
    wifi_cfg.sta.pmf_cfg.required = false;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_wifi_start());
}

static bool make_broadcast_destination(struct sockaddr_in *destination)
{
    esp_netif_ip_info_t ip_info = {0};
    if (esp_netif_get_ip_info(s_sta_netif, &ip_info) != ESP_OK || ip_info.ip.addr == 0U) {
        return false;
    }

    /* ip/netmask are both stored in network byte order by lwIP. */
    destination->sin_family = AF_INET;
    destination->sin_port = htons(RW_UDP_PORT);
    destination->sin_addr.s_addr = ip_info.ip.addr | ~ip_info.netmask.addr;
    return true;
}

static int create_broadcast_socket(struct sockaddr_in *destination)
{
    if (!make_broadcast_destination(destination)) {
        return -1;
    }

    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock < 0) {
        ESP_LOGE(TAG, "socket() failed: errno=%d", errno);
        return -1;
    }

    const int broadcast_enabled = 1;
    const struct timeval send_timeout = {.tv_sec = 0, .tv_usec = 100000};
    if (setsockopt(sock, SOL_SOCKET, SO_BROADCAST,
                   &broadcast_enabled, sizeof(broadcast_enabled)) < 0) {
        ESP_LOGE(TAG, "SO_BROADCAST failed: errno=%d", errno);
        close(sock);
        return -1;
    }
    (void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));
    return sock;
}

static void tx_task(void *arg)
{
    (void)arg;
    s_tx_task_handle = xTaskGetCurrentTaskHandle();

    const esp_timer_create_args_t timer_args = {
        .callback = &tx_timer_callback,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "rqw_tx_tick",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_tx_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_tx_timer, 1000000ULL / RW_TX_RATE_HZ));

    uint64_t last_stats_us = (uint64_t)esp_timer_get_time();
    uint64_t last_sent_ok = 0;

    while (true) {
        (void)xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT,
                                  pdFALSE, pdTRUE, portMAX_DELAY);

        struct sockaddr_in destination = {0};
        int sock = -1;
        while (sock < 0 && (xEventGroupGetBits(s_wifi_events) & WIFI_CONNECTED_BIT) != 0U) {
            sock = create_broadcast_socket(&destination);
            if (sock < 0) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
        if (sock < 0) {
            continue;
        }

        esp_netif_ip_info_t ip_info = {0};
        (void)esp_netif_get_ip_info(s_sta_netif, &ip_info);
        printf("TX2,NET,local_ip=" IPSTR ",udp_port=%u\n",
               IP2STR(&ip_info.ip), (unsigned)RW_UDP_PORT);
        ESP_LOGI(TAG, "UDP subnet-broadcast socket ready on port %u", (unsigned)RW_UDP_PORT);

        /* Discard stale timer notifications accumulated while Wi-Fi was reconnecting. */
        (void)ulTaskNotifyTake(pdTRUE, 0);

        while ((xEventGroupGetBits(s_wifi_events) & WIFI_CONNECTED_BIT) != 0U) {
            const uint32_t pending_ticks = ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            if ((xEventGroupGetBits(s_wifi_events) & WIFI_CONNECTED_BIT) == 0U) {
                break;
            }
            if (pending_ticks > 1U) {
                s_timer_coalesced += (uint64_t)(pending_ticks - 1U);
            }

            rw_packet_t packet;
            const uint64_t now_us = (uint64_t)esp_timer_get_time();
            rw_packet_build(&packet, RW_TX_ID, s_sequence, now_us);
            const int sent = sendto(sock, &packet, sizeof(packet), 0,
                                    (const struct sockaddr *)&destination, sizeof(destination));
            if (sent == (int)sizeof(packet)) {
                ++s_sent_ok;
                ++s_sequence;
            } else {
                ++s_send_errors;
                ESP_LOGW(TAG, "sendto failed: result=%d errno=%d", sent, errno);
            }

            const uint64_t stats_now_us = (uint64_t)esp_timer_get_time();
            if (stats_now_us - last_stats_us >= ((uint64_t)RW_STATS_PERIOD_MS * 1000ULL)) {
                const double elapsed_s = (double)(stats_now_us - last_stats_us) / 1000000.0;
                const uint64_t sent_delta = s_sent_ok - last_sent_ok;
                const double rate = (elapsed_s > 0.0) ? ((double)sent_delta / elapsed_s) : 0.0;
                printf("TX2,STAT,elapsed_s=%.2f,seq=%" PRIu32 ",sent_ok=%" PRIu64
                       ",send_errors=%" PRIu64 ",timer_coalesced=%" PRIu64 ",rate_hz=%.2f\n",
                       elapsed_s, s_sequence, s_sent_ok, s_send_errors, s_timer_coalesced, rate);
                last_stats_us = stats_now_us;
                last_sent_ok = s_sent_ok;
            }
        }

        close(sock);
        ESP_LOGW(TAG, "TX socket closed after Wi-Fi loss; will recreate after reconnect");
    }
}

void app_main(void)
{
    nvs_init_checked();
    s_wifi_events = xEventGroupCreate();
    assert(s_wifi_events != NULL);

    ESP_LOGI(TAG, "Starting ResQWave TX V2; protocol v%u", RW_PROTOCOL_VERSION);
    ESP_LOGI(TAG, "Configured rate=%u Hz, UDP port=%u, bandwidth=%s",
             (unsigned)RW_TX_RATE_HZ, (unsigned)RW_UDP_PORT,
             (RW_WIFI_BANDWIDTH == WIFI_BW_HT40) ? "HT40" : "HT20");

    wifi_init_station();
    BaseType_t task_ok = xTaskCreate(tx_task, "rqw_tx", TX_TASK_STACK,
                                     NULL, TX_TASK_PRIORITY, NULL);
    assert(task_ok == pdPASS);
}
