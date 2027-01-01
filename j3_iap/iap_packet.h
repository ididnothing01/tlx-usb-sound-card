/*
 * iAP packet framing — port of ipod/packet.go and ipod/crc.go.
 *
 * Frame format (packet.go):
 *   [0x55] [LEN] [PAYLOAD] [CHECKSUM]
 *
 *   Short packet (payload ≤ 255 bytes):
 *     LEN = 1 byte (payload length)
 *
 *   Large packet (payload > 255 bytes):
 *     LEN = 3 bytes: 0x00 + uint16 big-endian length
 *
 * Checksum (crc.go):
 *   uint8  crc = 0;
 *   for each byte b from LEN through end of PAYLOAD: crc += b;
 *   CHECKSUM = -crc  (two's complement, mod 256)
 *
 * Verification: Checksum(LEN…CHECKSUM) == 0x00.
 */
#ifndef IAP_PACKET_H
#define IAP_PACKET_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define IAP_START_BYTE       0x55U
#define IAP_LARGE_PKT_THRESH 256U   /* payloads > 255 use the 3-byte length */

/* Maximum payload we'll encode/decode in one packet.
 * Matches Go's minPacketBufSize = 1024; practical iAP payloads are much
 * smaller but we keep headroom for certificate fragments.
 */
#define IAP_MAX_PAYLOAD  1024U
#define IAP_MAX_FRAME    (IAP_MAX_PAYLOAD + 5U)  /* start+3Blen+payload+crc */

/* ── CRC ─────────────────────────────────────────────────────────────────
 * Compute the checksum byte for the slice [data, data+len).
 * This is -(sum of all bytes) as uint8, matching ipod.Checksum().
 */
uint8_t iap_checksum(const uint8_t *data, size_t len);

/* ── Encoder ─────────────────────────────────────────────────────────────
 * Write one iAP packet into out_buf.
 * out_len is set to the number of bytes written.
 * Returns 0 on success, -EINVAL if payload is empty or buf too small.
 */
int iap_encode(const uint8_t *payload, size_t payload_len,
               uint8_t *out_buf, size_t out_buf_size, size_t *out_len);

/* ── Decoder ─────────────────────────────────────────────────────────────
 * Parse one iAP packet from buf[0..buf_len-1].
 * On success: *payload points into buf at the start of the payload,
 *             *payload_len is set, *pkt_len is the total packet size consumed.
 * Returns 0 on success, negative on error.
 *
 * The function scans for the 0x55 start byte first (matching Go's
 * bytes.IndexByte scan in PacketReader.ReadPacket()).
 */
int iap_decode(const uint8_t *buf, size_t buf_len,
               const uint8_t **payload, size_t *payload_len,
               size_t *pkt_len);

#endif /* IAP_PACKET_H */
