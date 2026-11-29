#pragma once

/* Keep these values synchronized with TX. Store real credentials locally. */
#define RW_WIFI_SSID       "WIFI24GHZSSID"
#define RW_WIFI_PASSWORD   "WIFIPASSWORD"

#define RW_UDP_PORT        3333
#define RW_EXPECTED_TX_ID  0x52515732UL
#define RW_NODE_ID         "RX1" /* Change to RX2 / RX3 for each receiver build. */
#define RW_TX_MAC_BYTES    { 0x02, 0x52, 0x51, 0x57, 0x56, 0x32 }
#define RW_WIFI_BANDWIDTH  WIFI_BW_HT40

#define RW_CSI_MAX_LEN         768U
#define RW_CSI_QUEUE_LENGTH    8U
#define RW_CSI_LOG_EVERY_N     1U /* Print every CSI callback; raise to 2/4 if UART is saturated. */
#define RW_UDP_STATS_PERIOD_MS 5000U
