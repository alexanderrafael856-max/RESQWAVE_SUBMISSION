#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RW_PROTOCOL_MAGIC       0x52515732UL /* "RQW2" */
#define RW_PROTOCOL_VERSION     2U
#define RW_PROTOCOL_PAYLOAD_LEN 32U
#define RW_PROTOCOL_HEADER_LEN  32U
#define RW_PROTOCOL_PACKET_LEN  (RW_PROTOCOL_HEADER_LEN + RW_PROTOCOL_PAYLOAD_LEN)

#if defined(__GNUC__)
#define RW_PACKED __attribute__((packed))
#else
#define RW_PACKED
#endif

typedef struct RW_PACKED {
    uint32_t magic_be;
    uint16_t version_be;
    uint16_t header_len_be;
    uint32_t tx_id_be;
    uint32_t sequence_be;
    uint64_t tx_time_us_be;
    uint16_t payload_len_be;
    uint16_t flags_be;
    uint32_t crc32_be;
    uint8_t payload[RW_PROTOCOL_PAYLOAD_LEN];
} rw_packet_t;

_Static_assert(sizeof(rw_packet_t) == RW_PROTOCOL_PACKET_LEN,
               "ResQWave wire packet size changed; update protocol version");

uint16_t rw_to_be16(uint16_t value);
uint32_t rw_to_be32(uint32_t value);
uint64_t rw_to_be64(uint64_t value);
uint32_t rw_crc32_packet(const rw_packet_t *packet);
void rw_packet_build(rw_packet_t *packet, uint32_t tx_id, uint32_t sequence,
                     uint64_t tx_time_us);
bool rw_packet_validate(const rw_packet_t *packet, size_t received_len);
