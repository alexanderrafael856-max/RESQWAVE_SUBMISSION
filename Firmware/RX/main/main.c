#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "app_config.h"
#include "rw_protocol.h"

#define WIFI_CONNECTED_BIT       BIT0
#define CSI_OUTPUT_TASK_STACK    6144
#define UDP_TASK_STACK           4096
#define CSI_OUTPUT_TASK_PRIORITY 5
#define UDP_TASK_PRIORITY        6

static const char *TAG = "RQW_RX_V2";
static EventGroupHandle_t s_wifi_events;
static QueueHandle_t s_csi_queue;
static uint8_t s_tx_mac[6] = RW_TX_MAC_BYTES;
static uint32_t s_csi_callback_count;
static volatile uint32_t s_csi_queue_drops;
static volatile uint32_t s_csi_truncated;

/* Upper bound includes the ESP32 40 MHz / multi-LTF maximum plus headroom. */
typedef struct {
    uint32_t index;
    int64_t local_us;
    uint32_t driver_timestamp;
    int8_t rssi;
    int8_t noise_floor;
    uint8_t channel;
    uint8_t bandwidth_code;
    uint8_t rate;
    uint16_t signal_len;
    uint16_t csi_len;
    uint8_t first_word_invalid;
    uint8_t data[RW_CSI_MAX_LEN];
} csi_sample_t;

typedef struct {
    uint64_t valid_unique;
    uint64_t gap_estimate;
    uint64_t duplicates;
    uint64_t out_of_order;
    uint64_t bad_crc;
    uint64_t malformed;
    uint32_t highest_sequence;
    uint64_t received_window;
    bool have_sequence;
    uint64_t last_stats_us;
    uint64_t window_valid_start;
    uint64_t window_gap_start;
    uint64_t window_dup_start;
    uint64_t window_ooo_start;
    uint64_t window_crc_start;
    uint64_t window_malformed_start;
} udp_stats_t;

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "Wi-Fi started; joining AP");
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
    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();
    assert(sta_netif != NULL);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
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

static void csi_rx_callback(void *ctx, wifi_csi_info_t *info)
{
    (void)ctx;
    if (info == NULL || info->buf == NULL || info->len == 0U) {
        return;
    }

    /* Only retain frames whose source MAC is the V2 transmitter. */
    if (memcmp(info->mac, s_tx_mac, sizeof(s_tx_mac)) != 0) {
        return;
    }

    ++s_csi_callback_count;
    if ((s_csi_callback_count % RW_CSI_LOG_EVERY_N) != 0U) {
        return;
    }

    csi_sample_t sample = {0};
    sample.index = s_csi_callback_count;
    sample.local_us = esp_timer_get_time();
    sample.driver_timestamp = info->rx_ctrl.timestamp;
    sample.rssi = info->rx_ctrl.rssi;
    sample.noise_floor = info->rx_ctrl.noise_floor;
    sample.channel = info->rx_ctrl.channel;
    sample.bandwidth_code = info->rx_ctrl.cwb;
    sample.rate = info->rx_ctrl.rate;
    sample.signal_len = info->rx_ctrl.sig_len;
    sample.first_word_invalid = info->first_word_invalid ? 1U : 0U;

    uint16_t copy_len = info->len;
    if (copy_len > RW_CSI_MAX_LEN) {
        copy_len = RW_CSI_MAX_LEN;
        __atomic_add_fetch(&s_csi_truncated, 1U, __ATOMIC_RELAXED);
    }
    sample.csi_len = copy_len;
    memcpy(sample.data, info->buf, copy_len);

    /* Never format/print from the Wi-Fi callback. Drop instead of blocking. */
    if (xQueueSend(s_csi_queue, &sample, 0) != pdTRUE) {
        __atomic_add_fetch(&s_csi_queue_drops, 1U, __ATOMIC_RELAXED);
    }
}

static void csi_start_task(void *arg)
{
    (void)arg;
    (void)xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT,
                              pdFALSE, pdTRUE, portMAX_DELAY);

    wifi_csi_config_t csi_config = {
        .lltf_en = true,
        .htltf_en = true,
        .stbc_htltf2_en = true,
        .ltf_merge_en = false,
        .channel_filter_en = false,
        .manu_scale = false,
        .shift = 0,
        .dump_ack_en = false,
    };

    ESP_ERROR_CHECK(esp_wifi_set_csi_rx_cb(csi_rx_callback, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_csi_config(&csi_config));
    ESP_ERROR_CHECK(esp_wifi_set_csi(true));

    printf("RX2,BOOT,node=%s,udp_port=%u,csi_filter=%02X:%02X:%02X:%02X:%02X:%02X\n",
           RW_NODE_ID, (unsigned)RW_UDP_PORT,
           s_tx_mac[0], s_tx_mac[1], s_tx_mac[2], s_tx_mac[3], s_tx_mac[4], s_tx_mac[5]);
    printf("CSI2_HEADER,node,index,local_us,driver_timestamp,rssi,noise_floor,channel,cwb,rate,sig_len,csi_len,first_word_invalid,data_hex\n");
    ESP_LOGI(TAG, "CSI enabled; source-MAC filter active");

    /* The CSI callback is now active. This task can terminate. */
    vTaskDelete(NULL);
}

static void sequence_update(udp_stats_t *stats, uint32_t sequence)
{
    if (!stats->have_sequence) {
        stats->have_sequence = true;
        stats->highest_sequence = sequence;
        stats->received_window = 1ULL;
        stats->valid_unique = 1U;
        return;
    }

    const uint32_t forward_delta = sequence - stats->highest_sequence;
    if (forward_delta == 0U) {
        ++stats->duplicates;
        return;
    }

    if (forward_delta < 0x80000000UL) {
        if (forward_delta > 1U) {
            stats->gap_estimate += (uint64_t)(forward_delta - 1U);
        }
        if (forward_delta >= 64U) {
            stats->received_window = 1ULL;
        } else {
            stats->received_window = (stats->received_window << forward_delta) | 1ULL;
        }
        stats->highest_sequence = sequence;
        ++stats->valid_unique;
        return;
    }

    /* Older packet: repair a gap if it is still inside the 64-packet window. */
    const uint32_t behind = stats->highest_sequence - sequence;
    if (behind < 64U) {
        const uint64_t mask = 1ULL << behind;
        if ((stats->received_window & mask) != 0ULL) {
            ++stats->duplicates;
        } else {
            stats->received_window |= mask;
            if (stats->gap_estimate > 0U) {
                --stats->gap_estimate;
            }
            ++stats->valid_unique;
            ++stats->out_of_order;
        }
    } else {
        ++stats->out_of_order;
    }
}

static void print_udp_stats(udp_stats_t *stats)
{
    const uint64_t now_us = (uint64_t)esp_timer_get_time();
    if (stats->last_stats_us == 0U) {
        stats->last_stats_us = now_us;
        return;
    }
    const uint64_t elapsed_us = now_us - stats->last_stats_us;
    if (elapsed_us < ((uint64_t)RW_UDP_STATS_PERIOD_MS * 1000ULL)) {
        return;
    }

    const uint64_t expected = stats->valid_unique + stats->gap_estimate;
    const double loss_pct = (expected > 0U)
        ? (100.0 * (double)stats->gap_estimate / (double)expected) : 0.0;
    const double elapsed_s = (double)elapsed_us / 1000000.0;
    const uint64_t valid_delta = stats->valid_unique - stats->window_valid_start;
    const double rx_pps = (elapsed_s > 0.0) ? ((double)valid_delta / elapsed_s) : 0.0;
    const uint32_t queue_drops = __atomic_load_n(&s_csi_queue_drops, __ATOMIC_RELAXED);
    const uint32_t truncated = __atomic_load_n(&s_csi_truncated, __ATOMIC_RELAXED);

    printf("UDP2,%s,valid=%" PRIu64 ",gap_est=%" PRIu64 ",duplicates=%" PRIu64
           ",out_of_order=%" PRIu64 ",bad_crc=%" PRIu64 ",malformed=%" PRIu64
           ",loss_pct=%.2f,rx_pps=%.2f,csi_callbacks=%" PRIu32 ",csi_queue_drop=%" PRIu32
           ",csi_truncated=%" PRIu32 "\n",
           RW_NODE_ID, stats->valid_unique, stats->gap_estimate, stats->duplicates,
           stats->out_of_order, stats->bad_crc, stats->malformed, loss_pct, rx_pps,
           s_csi_callback_count, queue_drops, truncated);

    stats->window_valid_start = stats->valid_unique;
    stats->last_stats_us = now_us;
}

static void udp_receiver_task(void *arg)
{
    (void)arg;
    udp_stats_t stats = {0};
    uint8_t rx_buffer[RW_PROTOCOL_PACKET_LEN + 32U];

    while (true) {
        (void)xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT,
                                  pdFALSE, pdTRUE, portMAX_DELAY);

        const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
        if (sock < 0) {
            ESP_LOGE(TAG, "UDP socket failed: errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        const struct timeval timeout = {.tv_sec = 1, .tv_usec = 0};
        (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

        struct sockaddr_in local = {0};
        local.sin_family = AF_INET;
        local.sin_port = htons(RW_UDP_PORT);
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(sock, (struct sockaddr *)&local, sizeof(local)) < 0) {
            ESP_LOGE(TAG, "UDP bind port %u failed: errno=%d", (unsigned)RW_UDP_PORT, errno);
            close(sock);
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        ESP_LOGI(TAG, "Listening for UDP broadcast on port %u", (unsigned)RW_UDP_PORT);
        while ((xEventGroupGetBits(s_wifi_events) & WIFI_CONNECTED_BIT) != 0U) {
            const int received = recvfrom(sock, rx_buffer, sizeof(rx_buffer), 0, NULL, NULL);
            if (received < 0) {
                if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) {
                    ESP_LOGW(TAG, "recvfrom error: errno=%d; recreating socket", errno);
                    break;
                }
                print_udp_stats(&stats);
                continue;
            }

            if (received != (int)sizeof(rw_packet_t)) {
                ++stats.malformed;
                print_udp_stats(&stats);
                continue;
            }

            rw_packet_t packet;
            memcpy(&packet, rx_buffer, sizeof(packet));
            if (!rw_packet_validate(&packet, (size_t)received) ||
                rw_to_be32(packet.tx_id_be) != RW_EXPECTED_TX_ID) {
                ++stats.bad_crc;
                print_udp_stats(&stats);
                continue;
            }

            const uint32_t sequence = rw_to_be32(packet.sequence_be);
            sequence_update(&stats, sequence);
            print_udp_stats(&stats);
        }

        close(sock);
        ESP_LOGW(TAG, "UDP listener stopped; waiting for Wi-Fi reconnect");
    }
}

static void csi_output_task(void *arg)
{
    (void)arg;
    csi_sample_t sample;
    static const char hex[] = "0123456789ABCDEF";
    char hex_data[(RW_CSI_MAX_LEN * 2U) + 1U];

    while (true) {
        if (xQueueReceive(s_csi_queue, &sample, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        for (uint16_t i = 0; i < sample.csi_len; ++i) {
            const uint8_t value = sample.data[i];
            hex_data[(size_t)i * 2U] = hex[value >> 4U];
            hex_data[((size_t)i * 2U) + 1U] = hex[value & 0x0FU];
        }
        hex_data[(size_t)sample.csi_len * 2U] = '\0';

        printf("CSI2,%s,%" PRIu32 ",%" PRId64 ",%" PRIu32 ",%d,%d,%u,%u,%u,%u,%u,%u,%s\n",
               RW_NODE_ID, sample.index, sample.local_us, sample.driver_timestamp,
               (int)sample.rssi, (int)sample.noise_floor, (unsigned)sample.channel,
               (unsigned)sample.bandwidth_code, (unsigned)sample.rate,
               (unsigned)sample.signal_len, (unsigned)sample.csi_len,
               (unsigned)sample.first_word_invalid, hex_data);
    }
}

void app_main(void)
{
    nvs_init_checked();
    s_wifi_events = xEventGroupCreate();
    s_csi_queue = xQueueCreate(RW_CSI_QUEUE_LENGTH, sizeof(csi_sample_t));
    assert(s_wifi_events != NULL);
    assert(s_csi_queue != NULL);

    ESP_LOGI(TAG, "Starting ResQWave RX V2 (%s); protocol v%u", RW_NODE_ID,
             RW_PROTOCOL_VERSION);
    ESP_LOGI(TAG, "UDP=%u, CSI max=%u bytes, log every %u CSI callbacks, bandwidth=%s",
             (unsigned)RW_UDP_PORT, (unsigned)RW_CSI_MAX_LEN,
             (unsigned)RW_CSI_LOG_EVERY_N,
             (RW_WIFI_BANDWIDTH == WIFI_BW_HT40) ? "HT40" : "HT20");

    BaseType_t ok = xTaskCreate(csi_output_task, "rqw_csi_out", CSI_OUTPUT_TASK_STACK,
                                NULL, CSI_OUTPUT_TASK_PRIORITY, NULL);
    assert(ok == pdPASS);
    ok = xTaskCreate(udp_receiver_task, "rqw_udp_rx", UDP_TASK_STACK,
                     NULL, UDP_TASK_PRIORITY, NULL);
    assert(ok == pdPASS);
    ok = xTaskCreate(csi_start_task, "rqw_csi_start", 4096,
                     NULL, 7, NULL);
    assert(ok == pdPASS);

    wifi_init_station();
}
