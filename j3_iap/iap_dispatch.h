/*
 * iAP frame dispatcher — port of cmd/ipod/main.go processFrames().
 *
 * Accepts a complete iAP frame (HID-reassembled, packet-parsed),
 * routes each command to the correct lingo handler, and queues any
 * response frames for transmission.
 *
 * TrxEnabled state (CommandSerde) is tracked here, matching the
 * handleCmdID() transitions in cmd.go:
 *   - StartIDPS (0x38)  → trx_enabled = true
 *   - RequestIdentify / IdentifyDeviceLingoes → trx_enabled = false
 */
#ifndef IAP_DISPATCH_H
#define IAP_DISPATCH_H

#include "iap_lingo.h"
#include "lingo_general.h"
#include <stdint.h>
#include <stddef.h>

/* Opaque send callback: called once per outgoing response packet.
 * The implementation should HID-encode and transmit the packet.
 */
typedef void (*dispatch_send_fn)(const uint8_t *packet, size_t len, void *ctx);

typedef struct {
    general_state_t general;
    dispatch_send_fn send_fn;
    void            *send_ctx;
} iap_dispatch_t;

void iap_dispatch_init(iap_dispatch_t *d,
                       dispatch_send_fn send_fn, void *send_ctx);

/* Process one complete iAP frame (the byte slice after HID reassembly).
 * May call send_fn zero or more times for response packets.
 */
void iap_dispatch_frame(iap_dispatch_t *d,
                        const uint8_t *frame, size_t frame_len);

#endif /* IAP_DISPATCH_H */
