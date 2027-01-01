/*
 * Digital Audio lingo — port of lingo-audio/handler.go.
 *
 * Protocol sequence (handler.go + audio.go):
 *
 *   1. auth complete → Send GetAccSampleRateCaps (Start())
 *   2. car responds RetAccSampleRateCaps
 *      → we send TrackNewAudioAttributes{ SampleRate=44100, SoundCheck=0, Vol=0 }
 *   3. car sends AccAck (status=0x00) for TrackNewAudioAttributes
 *      → no further action needed here; car will issue SET_INTERFACE on
 *        the audio streaming interface to activate alt-setting 1,
 *        which triggers the Zephyr UAC1 data_request_cb.
 */
#include "lingo_audio.h"
#include "compat.h"
#include <string.h>


/* ── Start: send GetAccSampleRateCaps ─────────────────────────────────────
 * Matches audio.Start() → ipod.Send(tr, &GetAccSampleRateCaps{})
 */
void lingo_audio_start(iap_send_fn send, void *send_ctx)
{
    /* GetAccSampleRateCaps has no payload */
    uint16_t trx = iap_trx_next();
    send(LINGO_DIGITAL_AUDIO, AUD_GetAccSampleRateCaps,
         &trx, NULL, 0, send_ctx);
}

/* ── HandleAudio ────────────────────────────────────────────────────────── */
void lingo_audio_handle(const iap_cmd_t *cmd,
                        iap_send_fn send, void *send_ctx)
{
    const uint16_t *trx = cmd->has_transaction ? &cmd->transaction : NULL;

    switch (cmd->cmd) {

    /* AccAck (0x00): car acknowledges our command — nothing to do */
    case AUD_AccAck:
        LOG_DBG("AccAck status=0x%02x cmd=0x%02x",
                cmd->payload_len > 0 ? cmd->payload[0] : 0xFF,
                cmd->payload_len > 1 ? cmd->payload[1] : 0xFF);
        break;

    /* RetAccSampleRateCaps (0x03):
     * → send TrackNewAudioAttributes{ SampleRate=44100, SoundCheck=0, Vol=0 }
     * Matches handler.go: case *RetAccSampleRateCaps:
     *   ipod.Respond(req, tr, &TrackNewAudioAttributes{SampleRate: 44100})
     */
    case AUD_RetAccSampleRateCaps: {
        LOG_INF("RetAccSampleRateCaps received, sending TrackNewAudioAttributes");
        uint8_t payload[12];
        /* SampleRate (4B BE) = 44100 = 0x0000AC44 */
        payload[0]  = 0x00; payload[1]  = 0x00;
        payload[2]  = 0xAC; payload[3]  = 0x44;
        /* SoundCheckValue (4B BE) = 0 */
        payload[4]  = 0x00; payload[5]  = 0x00;
        payload[6]  = 0x00; payload[7]  = 0x00;
        /* VolumeAdjustment (4B BE) = 0 */
        payload[8]  = 0x00; payload[9]  = 0x00;
        payload[10] = 0x00; payload[11] = 0x00;

        send(LINGO_DIGITAL_AUDIO, AUD_TrackNewAudioAttributes,
             trx, payload, sizeof(payload), send_ctx);
        break;
    }

    default:
        LOG_WRN("unhandled Audio cmd 0x%02x", cmd->cmd);
        break;
    }
}
