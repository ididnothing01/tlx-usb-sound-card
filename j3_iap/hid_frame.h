/*
 * HID transport layer — port of ipod/hid/hid.go + report_def.go.
 *
 * The iAP byte-stream is fragmented into HID reports and reassembled.
 * Each report has the layout:
 *
 *   [Report-ID : 1B] [LinkControl : 1B] [Payload : (Len-2) bytes]
 *
 * DefaultReportDefs (from report_def.go):
 *   IN  (MCU → car): ID 0x01 len=12  0x02 len=14  0x03 len=20  0x04 len=63
 *   OUT (car → MCU): ID 0x05 len=8   0x06 len=10  0x07 len=14  0x08 len=20
 *                    ID 0x09 len=63
 *
 * "Len" includes the 1-byte report-ID; payload capacity = Len - 2
 * (subtract ID byte and LinkControl byte).
 *
 * LinkControl values (hid.go):
 *   0x00 Done           – last (or only) report of a frame
 *   0x01 Continue       – last report of a multi-report frame
 *   0x02 MoreToFollow   – first report of a multi-report frame
 *   0x03 Cont|More      – middle report of a multi-report frame
 */
#ifndef HID_FRAME_H
#define HID_FRAME_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ── LinkControl flags ──────────────────────────────────────────────────── */
#define HID_LC_DONE        0x00U
#define HID_LC_CONTINUE    0x01U
#define HID_LC_MORE_FOLLOW 0x02U
#define HID_LC_CONT_MORE   0x03U   /* CONTINUE | MORE_TO_FOLLOW */

/* ── Report direction ───────────────────────────────────────────────────── */
typedef enum {
    REPORT_DIR_IN  = 0,   /* MCU → car (interrupt IN endpoint) */
    REPORT_DIR_OUT = 1,   /* car → MCU (SET_REPORT)            */
} hid_report_dir_t;

/* ── Single parsed report ───────────────────────────────────────────────── */
typedef struct {
    uint8_t  id;
    uint8_t  lc;
    uint8_t *data;
    size_t   data_len;
} hid_report_t;

/* ── Report definition (maps to ReportDef in report_def.go) ─────────────── */
typedef struct {
    uint8_t          id;
    uint8_t          len;   /* total including id byte, excl. LC byte */
    hid_report_dir_t dir;
} hid_report_def_t;

/* Maximum payload a single report can carry = def.len - 1 (id byte)
 * minus 1 more for the LC byte → def.len - 2.
 * The Go MaxPayload() returns def.Len - 1 (only subtracts ID), but the
 * actual bytes written into the report buffer are [LC][data…] where data
 * is MaxPayload() bytes — the ID byte is prepended by the USB layer.
 * To stay consistent with the Go encoder we define max_payload the same way:
 */
static inline uint8_t hid_report_max_payload(const hid_report_def_t *d)
{
    return d->len - 1U;   /* matches Go: def.Len - 1 */
}

/* ── Encoder: iAP frame bytes → sequence of HID reports ─────────────────
 *
 * Mirrors hid.Encoder.WriteFrame().
 * Calls out_fn for each report to be sent.  Returns 0 on success.
 */
typedef int (*hid_write_report_fn)(const uint8_t *raw, size_t raw_len,
                                   void *ctx);

int hid_encode_frame(const uint8_t *frame, size_t frame_len,
                     hid_write_report_fn out_fn, void *ctx);

/* ── Decoder: HID reports → iAP frame bytes ─────────────────────────────
 *
 * Mirrors hid.Decoder.ReadFrame().
 * Feed raw reports one at a time with hid_decoder_push(); when a complete
 * frame is ready the function returns true and writes *out_len.
 * out_buf must be at least HID_DECODE_BUF_SIZE bytes.
 */
#define HID_DECODE_BUF_SIZE 2048U

typedef struct {
    uint8_t  buf[HID_DECODE_BUF_SIZE];
    size_t   len;
    bool     in_frame;
} hid_decoder_t;

void hid_decoder_init(hid_decoder_t *dec);

/* Push one raw report (id + lc + payload bytes).
 * Returns true when a complete frame is available in dec->buf[0..dec->len-1].
 */
bool hid_decoder_push(hid_decoder_t *dec,
                      const uint8_t *raw, size_t raw_len);

#endif /* HID_FRAME_H */
