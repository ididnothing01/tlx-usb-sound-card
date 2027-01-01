/*
 * General lingo (0x00) handler — port of:
 *   ipod/lingo-general/handler.go  HandleGeneral()
 *   ipod/cmd/ipod/general.go       DevGeneral implementation
 *
 * Every command handled in HandleGeneral() is implemented here with
 * identical logic, including the exact identity strings, model ID,
 * lingo protocol versions, and auth dummy responses.
 */
#ifndef LINGO_GENERAL_H
#define LINGO_GENERAL_H

#include "iap_lingo.h"
#include <stdint.h>
#include <stdbool.h>

/* ── State shared with the audio lingo ───────────────────────────────────── */
typedef struct {
    uint8_t ui_mode;         /* UI_MODE_* */
    bool    trx_enabled;     /* mirrors CommandSerde.TrxEnabled */
    /* Certificate reassembly buffer (accCertBuf in handler.go) */
    uint8_t  cert_buf[4096];
    size_t   cert_len;
} general_state_t;

void general_state_init(general_state_t *s);

/* Process one parsed command from the General lingo.
 * out_cb is called once per response command to be sent.
 * Returns true if the audio lingo Start() should be triggered
 * (mirrors the check in main.go handlePacket: auth info received).
 */
typedef void (*iap_send_fn)(uint8_t lingo, uint16_t cmd,
                             const uint16_t *trx,
                             const uint8_t *payload, size_t len,
                             void *ctx);

bool lingo_general_handle(const iap_cmd_t *cmd,
                          general_state_t *s,
                          iap_send_fn send, void *send_ctx);

#endif /* LINGO_GENERAL_H */
