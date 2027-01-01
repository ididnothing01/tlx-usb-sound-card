/*
 * iAP frame dispatcher — port of cmd/ipod/main.go processFrames().
 *
 * processFrames() loop (main.go):
 *   1. ReadFrame() from HID transport
 *   2. Parse all iAP packets from the frame (PacketReader loop)
 *   3. UnmarshalCmd each packet → inCmdBuf
 *   4. handlePacket() for each command → outCmdBuf
 *   5. MarshalCmd + WritePacket + WriteFrame for each response
 *
 * handlePacket() (main.go):
 *   - General lingo:   HandleGeneral(); if RetDevAuthenticationInfo
 *                      received at the right point → audio.Start()
 *   - DispRemote:      HandleDispRemote()
 *   - ExtRemote:       HandleExtRemote() (no-op for our purposes)
 *   - DigitalAudio:    HandleAudio()
 *   - SimpleRemote:    logged as unsupported
 */
#include "iap_dispatch.h"
#include "compat.h"
#include "iap_packet.h"
#include "lingo_general.h"
#include "lingo_audio.h"
#include "lingo_dispremote.h"
#include "lingo_extremote.h"
#include <string.h>
#include <errno.h>


/* ── trx_enabled state (mirrors CommandSerde) ──────────────────────────── */
static void update_trx_state(uint8_t lingo, uint16_t cmd,
                             general_state_t *gs)
{
    if (lingo != LINGO_GENERAL) return;
    switch (cmd) {
    case GEN_RequestIdentify:
    case GEN_IdentifyDeviceLingoes:
        gs->trx_enabled = false;
        break;
    case GEN_StartIDPS:
        gs->trx_enabled = true;
        break;
    }
}

/* ── send_fn wrapper exposed as iap_send_fn to lingo handlers ──────────── */
typedef struct {
    iap_dispatch_t *d;
    bool            trx_enabled;  /* snapshot at dispatch time */
} send_ctx_t;

static void do_send(uint8_t lingo, uint16_t cmd,
                    const uint16_t *trx,
                    const uint8_t *payload, size_t payload_len,
                    void *ctx)
{
    send_ctx_t     *sc = ctx;
    iap_dispatch_t *d  = sc->d;

    /* These ~1 KB buffers are static, not on-stack: do_send runs only on the
     * single iap_rx thread, so there is no reentrancy.  On-stack they would
     * overflow the thread stack (~2 KB of locals on top of hid_decoder_t). */
    static uint8_t cmd_buf[IAP_MAX_PAYLOAD];
    static uint8_t pkt_buf[IAP_MAX_FRAME];

    /* Build the iAP command payload buffer */
    int cmd_len = iap_cmd_build(lingo, cmd, trx,
                                payload, payload_len,
                                sc->trx_enabled,
                                cmd_buf, sizeof(cmd_buf));
    if (cmd_len <= 0) {
        LOG_ERR("iap_cmd_build failed: %d", cmd_len);
        return;
    }

    /* Wrap in iAP packet (start byte + length + checksum) */
    size_t  pkt_len = 0;
    int rc = iap_encode(cmd_buf, (size_t)cmd_len,
                        pkt_buf, sizeof(pkt_buf), &pkt_len);
    if (rc != 0) {
        LOG_ERR("iap_encode failed: %d", rc);
        return;
    }

    LOG_DBG(">> lingo=0x%02x cmd=0x%02x pkt_len=%zu", lingo, cmd, pkt_len);
    d->send_fn(pkt_buf, pkt_len, d->send_ctx);
}

/* ── Init ───────────────────────────────────────────────────────────────── */
void iap_dispatch_init(iap_dispatch_t *d,
                       dispatch_send_fn send_fn, void *send_ctx)
{
    general_state_init(&d->general);
    d->send_fn  = send_fn;
    d->send_ctx = send_ctx;
}

/* ── Process one complete iAP frame ─────────────────────────────────────── */
void iap_dispatch_frame(iap_dispatch_t *d,
                        const uint8_t *frame, size_t frame_len)
{
    size_t offset = 0;

    /* Iterate over all iAP packets embedded in this frame */
    while (offset < frame_len) {
        const uint8_t *payload    = NULL;
        size_t         payload_len = 0;
        size_t         pkt_consumed = 0;

        int rc = iap_decode(frame + offset, frame_len - offset,
                            &payload, &payload_len, &pkt_consumed);
        if (rc == -ENODATA) break;          /* no more start bytes */
        if (rc == -EAGAIN)  break;          /* truncated, wait for more */
        if (rc != 0) {
            LOG_WRN("iap_decode err=%d at offset=%zu", rc, offset);
            offset++;
            continue;
        }
        offset += pkt_consumed;

        /* Parse the command header from the payload */
        iap_cmd_t cmd;
        rc = iap_cmd_parse(payload, payload_len,
                           d->general.trx_enabled, &cmd);
        if (rc != 0) {
            LOG_WRN("iap_cmd_parse err=%d", rc);
            continue;
        }

        LOG_DBG("<< lingo=0x%02x cmd=0x%02x pay_len=%zu trx=%d",
                cmd.lingo, cmd.cmd, cmd.payload_len, cmd.has_transaction);

        /* Update trx state before handling (mirrors handleCmdID()) */
        update_trx_state(cmd.lingo, cmd.cmd, &d->general);

        /* Build the send context (trx_enabled snapshot) */
        send_ctx_t sc = {
            .d           = d,
            .trx_enabled = d->general.trx_enabled,
        };

        /* Dispatch to the correct lingo handler */
        switch (cmd.lingo) {

        case LINGO_GENERAL: {
            bool start_audio = lingo_general_handle(&cmd, &d->general,
                                                    do_send, &sc);
            if (start_audio) {
                LOG_INF("Auth complete → starting audio negotiation");
                lingo_audio_start(do_send, &sc);
            }
            break;
        }

        case LINGO_SIMPLE_REMOTE:
            LOG_WRN("SimpleRemote not supported cmd=0x%02x pay_len=%zu (like the Go source)",
                    cmd.cmd, cmd.payload_len);
            break;

        case LINGO_DISP_REMOTE:
            lingo_dispremote_handle(&cmd, do_send, &sc);
            break;

        case LINGO_EXT_REMOTE:
            /* Extended Interface: the head-unit drives this once it enters
             * extended UI mode (GetPlayStatus 0x001C etc.).  Answering it is
             * what gets past the post-audio re-IDPS loop. */
            lingo_extremote_handle(&cmd, do_send, &sc);
            break;

        case LINGO_DIGITAL_AUDIO:
            lingo_audio_handle(&cmd, do_send, &sc);
            break;

        default:
            LOG_WRN("unknown lingo 0x%02x", cmd.lingo);
            break;
        }
    }
}
