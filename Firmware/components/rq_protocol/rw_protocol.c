#include "rw_protocol.h"

#include <string.h>

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
uint16_t rw_to_be16(uint16_t value) { return value; }
uint32_t rw_to_be32(uint32_t value) { return value; }
uint64_t rw_to_be64(uint64_t value) { return value; }
#else
uint16_t rw_to_be16(uint16_t value) { return __builtin_bswap16(value); }
uint32_t rw_to_be32(uint32_t value) { return __builtin_bswap32(value); }
uint64_t rw_to_be64(uint64_t value) { return __builtin_bswap64(value); }
#endif

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1U) ^ (0xEDB88320UL & mask);
        }
    }
    return crc;
}

uint32_t rw_crc32_packet(const rw_packet_t *packet)
{
    if (packet == NULL) {
        return 0U;
    }

    const uint8_t *raw = (const uint8_t *)packet;
    uint32_t crc = 0xFFFFFFFFUL;
    crc = crc32_update(crc, raw, offsetof(rw_packet_t, crc32_be));
    crc = crc32_update(crc, raw + offsetof(rw_packet_t, payload),
                       sizeof(packet->payload));
    return crc ^ 0xFFFFFFFFUL;
}

void rw_packet_build(rw_packet_t *packet, uint32_t tx_id, uint32_t sequence,
                     uint64_t tx_time_us)
{
    if (packet == NULL) {
        return;
    }

    memset(packet, 0, sizeof(*packet));
    packet->magic_be = rw_to_be32(RW_PROTOCOL_MAGIC);
    packet->version_be = rw_to_be16(RW_PROTOCOL_VERSION);
    packet->header_len_be = rw_to_be16(RW_PROTOCOL_HEADER_LEN);
    packet->tx_id_be = rw_to_be32(tx_id);
    packet->sequence_be = rw_to_be32(sequence);
    packet->tx_time_us_be = rw_to_be64(tx_time_us);
    packet->payload_len_be = rw_to_be16(RW_PROTOCOL_PAYLOAD_LEN);
    packet->flags_be = rw_to_be16(0U);

    /* A deterministic changing payload helps make each test frame observable. */
    for (size_t i = 0; i < sizeof(packet->payload); ++i) {
        const uint32_t mix = (sequence * 0x9E3779B1UL) ^
                             (tx_id >> ((i & 3U) * 8U)) ^
                             ((uint32_t)i * 0x45D9F3BUL);
        packet->payload[i] = (uint8_t)(mix >> ((i & 3U) * 8U));
    }

    packet->crc32_be = rw_to_be32(rw_crc32_packet(packet));
}

bool rw_packet_validate(const rw_packet_t *packet, size_t received_len)
{
    if (packet == NULL || received_len != sizeof(*packet)) {
        return false;
    }
    if (rw_to_be32(packet->magic_be) != RW_PROTOCOL_MAGIC ||
        rw_to_be16(packet->version_be) != RW_PROTOCOL_VERSION ||
        rw_to_be16(packet->header_len_be) != RW_PROTOCOL_HEADER_LEN ||
        rw_to_be16(packet->payload_len_be) != RW_PROTOCOL_PAYLOAD_LEN) {
        return false;
    }
    return rw_to_be32(packet->crc32_be) == rw_crc32_packet(packet);
}
