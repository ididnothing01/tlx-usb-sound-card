#include "iap_lingo.h"
#include "compat.h"
#include <string.h>
#include <errno.h>


/* ── Transaction counter (cmd.go trxCounter) ───────────────────────────
 * The daemon runs the whole iAP state machine on a single thread (one blocking
 * read loop over /dev/iap0), so a plain counter is race-free — no atomics
 * needed, unlike the Zephyr build where iap_rx and callbacks could interleave.
 */
static uint16_t trx_counter;

void iap_trx_reset(void)
{
    trx_counter = 0;
}

uint16_t iap_trx_next(void)
{
    /* Go's TrxNext (cmd.go) returns the post-increment value: first call after
     * reset yields 0x0001, matching the spec's device-side counter (Table 2-12
     * Step 11). Pre-increment ++ gives 1 on the first call after reset. */
    return ++trx_counter;
}

/* ── Determine if a lingo uses a 2-byte command ID ───────────────────── */
static bool cmd_id_is_wide(uint8_t lingo)
{
    return lingo == LINGO_EXT_REMOTE;
}

/* ── Parse iAP payload into iap_cmd_t ────────────────────────────────── */
int iap_cmd_parse(const uint8_t *buf, size_t len,
                  bool trx_enabled, iap_cmd_t *out)
{
    if (!buf || !out || len < 2U) {
        return -EINVAL;
    }

    size_t pos = 0;

    out->lingo = buf[pos++];

    if (cmd_id_is_wide(out->lingo)) {
        if (len - pos < 2U) {
            return -EINVAL;
        }
        out->cmd = ((uint16_t)buf[pos] << 8) | buf[pos + 1];
        pos += 2U;
    } else {
        out->cmd = buf[pos++];
    }

    /* Transaction field: present when trx_enabled (cmd.go CommandSerde) */
    out->has_transaction = false;
    if (trx_enabled && (len - pos) >= 2U) {
        out->transaction     = ((uint16_t)buf[pos] << 8) | buf[pos + 1];
        out->has_transaction = true;
        pos += 2U;
    }

    out->payload     = buf + pos;
    out->payload_len = len - pos;

    return 0;
}

/* ── Serialise a command into out_buf ──────────────────────────────────── */
int iap_cmd_build(uint8_t lingo, uint16_t cmd,
                  const uint16_t *transaction,
                  const uint8_t *payload, size_t payload_len,
                  bool trx_enabled,
                  uint8_t *out_buf, size_t out_buf_size)
{
    size_t pos = 0;
    size_t cmd_id_bytes = cmd_id_is_wide(lingo) ? 2U : 1U;
    size_t trx_bytes    = (trx_enabled && transaction) ? 2U : 0U;
    size_t needed       = 1U + cmd_id_bytes + trx_bytes + payload_len;

    if (out_buf_size < needed) {
        return -ENOMEM;
    }

    out_buf[pos++] = lingo;

    if (cmd_id_bytes == 2U) {
        out_buf[pos++] = (uint8_t)(cmd >> 8);
        out_buf[pos++] = (uint8_t)(cmd & 0xFF);
    } else {
        out_buf[pos++] = (uint8_t)cmd;
    }

    if (trx_bytes) {
        out_buf[pos++] = (uint8_t)(*transaction >> 8);
        out_buf[pos++] = (uint8_t)(*transaction & 0xFF);
    }

    if (payload && payload_len > 0) {
        memcpy(&out_buf[pos], payload, payload_len);
        pos += payload_len;
    }

    return (int)pos;
}
