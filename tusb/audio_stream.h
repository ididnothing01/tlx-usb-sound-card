/* audio_stream.h — UAC1 ISO IN driver for the car-facing port (J3).
 *
 * Ported from board B's audio_stream.c. Claims AudioControl (itf 1) and
 * AudioStreaming (itf 2, alt 0 idle / alt 1 active), opens the isochronous IN
 * endpoint on SET_INTERFACE alt=1, and keeps it fed from audio_source.c at the
 * 176/180-byte cadence the head unit expects.
 *
 * Refill runs in USB ISR context via TinyUSB's .xfer_isr hook, which the M5
 * probe confirmed fires at ~1000/s on the CH32 fsdev dcd (no vendored patch
 * needed, unlike board B).
 *
 * Single-buffered by necessity: fsdev_ch32.h pins FSDEV_USE_SBUF_ISO to 0 and
 * the 512 B PMA is exactly full at 192 B of ISO buffer.
 */
#ifndef AUDIO_STREAM_H_
#define AUDIO_STREAM_H_

#include <stdint.h>

/* True once the head unit has SET_INTERFACE'd AS alt=1, i.e. the audio session
 * is open. j3_iap/lingo_audio.c uses this to decide whether it is safe to
 * report an active Digital Audio session. */
bool audio_stream_is_active( void );

typedef struct {
    uint16_t open_len;      /* bytes claimed by open() (AC+AS block)          */
    uint16_t last_len;      /* length of the most recently armed packet       */

    uint32_t alloc_ok;      /* usbd_edpt_iso_alloc() succeeded                */
    uint32_t alloc_fail;
    uint32_t act_ok;        /* usbd_edpt_iso_activate() succeeded             */
    uint32_t act_fail;
    uint32_t arm_ok;        /* packets successfully armed                     */
    uint32_t arm_fail;      /* usbd_edpt_xfer() refused                       */
    uint32_t isr_count;     /* .xfer_isr invocations                          */
    uint32_t cb_count;      /* .xfer_cb invocations (0 while isr works)       */
    uint32_t alt1_count;    /* SET_INTERFACE alt=1 requests seen              */
    uint32_t alt0_count;    /* SET_INTERFACE alt=0 requests seen              */
    uint16_t pma_addr;      /* BTABLE address word for the ISO endpoint       */
    uint16_t pma_cnt;
    uint8_t  streaming;
} audio_stream_diag_t;

void audio_stream_diag( audio_stream_diag_t *out );

#endif /* AUDIO_STREAM_H_ */
