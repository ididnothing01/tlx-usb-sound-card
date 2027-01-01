/* audio_probe.h — M5 bench probe: does ISO IN work on the CH32 fsdev dcd?
 *
 * This is NOT the audio driver. It exists to answer three questions in one
 * flash, before any ring buffer or source code is written:
 *
 *   1. does usbd_edpt_iso_alloc() fit in the 512 B PMA?
 *      (arithmetic says 64 BTABLE + 128 EP0 + 64 HID OUT + 64 HID IN + 192
 *       ISO = exactly 512, so the TU_ASSERT at dcd_pma_alloc is the only
 *       proof — and "exactly full" is a place to be wrong)
 *   2. does the host accept SET_INTERFACE alt=1 without timing out (-110)?
 *      Board B's comment at audio_stream.c:506-521 says the missing
 *      tud_control_status() is what caused every -110; we port that fix.
 *   3. does the xfer_isr hook fire at ~1 kHz on this dcd?
 *      Board B refilled from a vendored rp2040 dcd patch. TinyUSB now has
 *      .xfer_isr in usbd_class_driver_t, and TUP_USBD_XFER_ISR is 1 on
 *      fsdev (only CFG_TUD_WCH_USBIP_USBFS sets it to 0) — but no CH32 board
 *      exercises it. If it fires, M5 refills in ISR context exactly like
 *      board B's drift16. If it does not, M5 falls back to xfer_cb.
 *
 * The packet is a fixed zero-filled 176/180 alternating pattern, so a host
 * capture sees correct ISO cadence with silence content.
 */
#ifndef AUDIO_PROBE_H_
#define AUDIO_PROBE_H_

#include <stdint.h>

typedef struct {
    uint16_t open_len;      /* bytes claimed by open() (AC+AS block, expect 104) */
    uint16_t last_len;      /* length of the most recently armed packet        */

    uint32_t alloc_ok;      /* usbd_edpt_iso_alloc() succeeded                 */
    uint32_t alloc_fail;
    uint32_t act_ok;        /* usbd_edpt_iso_activate() succeeded              */
    uint32_t act_fail;
    uint32_t arm_ok;        /* packets successfully armed (task + ISR)         */
    uint32_t arm_fail;      /* usbd_edpt_xfer() refused                        */
    uint32_t isr_count;     /* .xfer_isr invocations (expect ~1000/s)          */
    uint32_t cb_count;      /* .xfer_cb invocations (expect 0 while isr works) */
    uint32_t alt1_count;    /* SET_INTERFACE alt=1 requests seen               */
    uint32_t alt0_count;    /* SET_INTERFACE alt=0 requests seen               */
    uint16_t pma_addr;      /* BTABLE address word the dcd wrote for the ISO EP */
    uint16_t pma_cnt;       /* BTABLE count word (block encoding, not bytes)   */
    uint8_t  streaming;
} audio_probe_diag_t;

/* Snapshot of the counters, for the main loop's print-on-change line. */
void audio_probe_diag( audio_probe_diag_t *out );

#endif /* AUDIO_PROBE_H_ */
