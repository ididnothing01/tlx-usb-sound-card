#include "iap_packet.h"
#include <string.h>
#include <errno.h>

/* ── CRC ─────────────────────────────────────────────────────────────────
 * Matches crc.go: sum all bytes, return two's complement.
 */
uint8_t iap_checksum(const uint8_t *data, size_t len)
{
    uint8_t crc = 0;
    for (size_t i = 0; i < len; i++) {
        crc += data[i];
    }
    return (uint8_t)(-(int8_t)crc);
}

/* ── Encoder ─────────────────────────────────────────────────────────────
 * Matches packet.go PacketWriter.WritePacket().
 *
 * packet.go uses len(payload) > largePacketMinLen (256) for the large path.
 * So:  payload_len >= 257 → 3-byte length field
 *      payload_len <= 256 → 1-byte length field
 */
int iap_encode(const uint8_t *payload, size_t payload_len,
               uint8_t *out_buf, size_t out_buf_size, size_t *out_len)
{
    if (payload_len == 0) {
        return -EINVAL;
    }

    /* Calculate required size */
    size_t hdr_len = (payload_len > IAP_LARGE_PKT_THRESH) ? 3U : 1U;
    size_t total   = 1U + hdr_len + payload_len + 1U; /* start+len+pay+crc */

    if (out_buf_size < total) {
        return -ENOMEM;
    }

    size_t pos = 0;

    /* Start byte */
    out_buf[pos++] = IAP_START_BYTE;

    /* Length field – checksum covers from here to end of payload */
    size_t crc_start = pos;

    if (payload_len > IAP_LARGE_PKT_THRESH) {
        out_buf[pos++] = 0x00;
        out_buf[pos++] = (uint8_t)((payload_len >> 8) & 0xFF);
        out_buf[pos++] = (uint8_t)(payload_len & 0xFF);
    } else {
        out_buf[pos++] = (uint8_t)payload_len;
    }

    memcpy(&out_buf[pos], payload, payload_len);
    pos += payload_len;

    /* Checksum over [length field .. end of payload] */
    out_buf[pos] = iap_checksum(&out_buf[crc_start], pos - crc_start);
    pos++;

    *out_len = pos;
    return 0;
}

/* ── Decoder ─────────────────────────────────────────────────────────────
 * Matches packet.go parsePacket() + PacketReader.ReadPacket().
 */
int iap_decode(const uint8_t *buf, size_t buf_len,
               const uint8_t **payload, size_t *payload_len,
               size_t *pkt_len)
{
    /* Scan for start byte */
    size_t start = 0;
    while (start < buf_len && buf[start] != IAP_START_BYTE) {
        start++;
    }
    if (start >= buf_len) {
        return -ENODATA;
    }

    /* Remainder after the start byte */
    const uint8_t *p   = buf + start + 1U;
    size_t         rem = buf_len - start - 1U;

    if (rem < 1U) {
        return -EAGAIN;   /* need more data */
    }

    /* Parse length field */
    size_t pay_off, pay_len;
    if (p[0] == 0x00) {
        /* Large packet: 3-byte length */
        if (rem < 3U) {
            return -EAGAIN;
        }
        pay_off = 3U;
        pay_len = ((size_t)p[1] << 8) | (size_t)p[2];
    } else {
        pay_off = 1U;
        pay_len = p[0];
    }

    /* Total packet bytes (after the start byte) = pay_off + pay_len + 1 crc */
    size_t inner_len = pay_off + pay_len + 1U;
    if (rem < inner_len) {
        return -EAGAIN;
    }

    /* Verify checksum: sum of p[0..inner_len-1] must be 0x00 */
    if (iap_checksum(p, inner_len) != 0x00) {
        return -EBADMSG;
    }

    *payload     = p + pay_off;
    *payload_len = pay_len;
    *pkt_len     = 1U + inner_len;   /* includes start byte */

    return 0;
}
