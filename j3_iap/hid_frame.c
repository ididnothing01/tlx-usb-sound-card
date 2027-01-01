#include "hid_frame.h"
#include "compat.h"
#include <string.h>


/* ── DefaultReportDefs (report_def.go) ─────────────────────────────────── */
static const hid_report_def_t report_defs[] = {
    /* IN: MCU → car */
    { 0x01, 12, REPORT_DIR_IN },
    { 0x02, 14, REPORT_DIR_IN },
    { 0x03, 20, REPORT_DIR_IN },
    { 0x04, 63, REPORT_DIR_IN },
    /* OUT: car → MCU */
    { 0x05,  8, REPORT_DIR_OUT },
    { 0x06, 10, REPORT_DIR_OUT },
    { 0x07, 14, REPORT_DIR_OUT },
    { 0x08, 20, REPORT_DIR_OUT },
    { 0x09, 63, REPORT_DIR_OUT },
};
#define NUM_REPORT_DEFS (sizeof(report_defs) / sizeof(report_defs[0]))

/* ── Pick: find the smallest IN report whose payload fits payloadSize ────
 * Mirrors ReportDefs.Pick() in report_def.go.
 * Returns NULL if nothing fits (caller uses the last/largest IN def).
 */
static const hid_report_def_t *pick_report(size_t payload_size)
{
    const hid_report_def_t *best = NULL;

    for (size_t i = 0; i < NUM_REPORT_DEFS; i++) {
        if (report_defs[i].dir != REPORT_DIR_IN) {
            continue;
        }
        best = &report_defs[i];
        if (hid_report_max_payload(best) >= payload_size) {
            break;
        }
    }
    return best;
}

/* ── Encoder ─────────────────────────────────────────────────────────────
 * Mirrors hid.Encoder.WriteFrame().
 *
 * For each chunk:
 *   1. Choose the smallest IN report that fits the remaining bytes
 *      (or the largest if nothing fits – the Go Pick() returns the last
 *       matching dir entry when no exact fit exists).
 *   2. Set LinkControl based on position in the sequence.
 *   3. Build the raw report: [ID][LC][payload padded to MaxPayload].
 *   4. Call out_fn.
 */
int hid_encode_frame(const uint8_t *frame, size_t frame_len,
                     hid_write_report_fn out_fn, void *ctx)
{
    size_t offset    = 0;
    size_t bytes_left = frame_len;

    while (bytes_left > 0) {
        const hid_report_def_t *def = pick_report(bytes_left);
        if (!def) {
            return -1;
        }

        size_t  max_pay    = hid_report_max_payload(def);
        size_t  chunk      = (bytes_left > max_pay) ? max_pay : bytes_left;
        uint8_t lc;

        if (bytes_left > max_pay) {
            lc = (offset == 0) ? HID_LC_MORE_FOLLOW : HID_LC_CONT_MORE;
        } else {
            lc = (offset > 0)  ? HID_LC_CONTINUE    : HID_LC_DONE;
        }

        /* Build raw report: [ID][LC][payload, zero-padded to max_pay] */
        uint8_t raw[64];   /* max_pay <= 62 for ID=0x04 (len=63, pay=62) */
        raw[0] = def->id;
        raw[1] = lc;
        memset(&raw[2], 0, max_pay);
        memcpy(&raw[2], frame + offset, chunk);

        int rc = out_fn(raw, 2U + max_pay, ctx);
        if (rc != 0) {
            return rc;
        }

        offset    += chunk;
        bytes_left -= chunk;
    }
    return 0;
}

/* ── Decoder ─────────────────────────────────────────────────────────────
 * Mirrors hid.Decoder.ReadFrame().
 *
 * LC semantics (from hid.go switch statement):
 *   Done         → reset buf, append data, frame complete
 *   MoreToFollow → reset buf, append data, not done
 *   Cont|More    → append data, not done
 *   Continue     → append data, frame complete
 */
void hid_decoder_init(hid_decoder_t *dec)
{
    dec->len      = 0;
    dec->in_frame = false;
}

/* Find the report def for id; returns NULL if unknown */
static const hid_report_def_t *find_def(uint8_t id)
{
    for (size_t i = 0; i < NUM_REPORT_DEFS; i++) {
        if (report_defs[i].id == id) {
            return &report_defs[i];
        }
    }
    return NULL;
}

bool hid_decoder_push(hid_decoder_t *dec, const uint8_t *raw, size_t raw_len)
{
    if (raw_len < 2U) {
        return false;
    }

    uint8_t id = raw[0];
    uint8_t lc = raw[1];
    const uint8_t *data = raw + 2;
    size_t data_len     = raw_len - 2U;

    const hid_report_def_t *def = find_def(id);
    if (!def) {
        LOG_WRN("unknown report id 0x%02x", id);
        return false;
    }

    /* Clamp to MaxPayload */
    size_t max_pay = hid_report_max_payload(def);
    if (data_len > max_pay) {
        data_len = max_pay;
    }

    bool done = false;

    switch (lc) {
    case HID_LC_DONE:
        dec->len = 0;
        if (data_len <= HID_DECODE_BUF_SIZE) {
            memcpy(dec->buf, data, data_len);
            dec->len = data_len;
        }
        done = true;
        break;

    case HID_LC_MORE_FOLLOW:
        dec->len = 0;
        if (data_len <= HID_DECODE_BUF_SIZE) {
            memcpy(dec->buf, data, data_len);
            dec->len = data_len;
        }
        break;

    case HID_LC_CONT_MORE:
        if (dec->len + data_len <= HID_DECODE_BUF_SIZE) {
            memcpy(dec->buf + dec->len, data, data_len);
            dec->len += data_len;
        }
        break;

    case HID_LC_CONTINUE:
        if (dec->len + data_len <= HID_DECODE_BUF_SIZE) {
            memcpy(dec->buf + dec->len, data, data_len);
            dec->len += data_len;
        }
        done = true;
        break;

    default:
        LOG_WRN("unknown LC 0x%02x", lc);
        break;
    }

    return done;
}
