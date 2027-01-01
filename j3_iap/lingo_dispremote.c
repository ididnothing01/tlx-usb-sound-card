/*
 * Display Remote lingo — port of lingo-dispremote/handler.go.
 *
 * The Go HandleDispRemote passes a nil DeviceDispRemote to the handler,
 * so all device queries return zero/default values.  We do the same.
 */
#include "lingo_dispremote.h"
#include "compat.h"
#include "playback_state.h"
#include <string.h>

/* The single track we expose to the head-unit's "now playing" / library view. */
#define SONG_TITLE "HungryFish"


void lingo_dispremote_handle(const iap_cmd_t *cmd,
                             iap_send_fn send, void *send_ctx)
{
    const uint16_t *trx = cmd->has_transaction ? &cmd->transaction : NULL;

#define RESPOND(cmdid, buf, len) \
    send(LINGO_DISP_REMOTE, (cmdid), trx, (buf), (len), send_ctx)

    switch (cmd->cmd) {

    /* ── SetRemoteEventNotification (0x08) → ACK (own lingo, cmd 0x00) ──
     * [EventMask:4B]; car asks us to notify it of play/track-change events.
     * We don't push notifications, but must ACK or the car times out and
     * restarts StartIDPS (matches lingo-dispremote/handler.go: ackSuccess). */
    case DR_SetRemoteEventNotification: {
        uint8_t ack[2] = { 0x00, (uint8_t)cmd->cmd };  /* status=success */
        RESPOND(0x00, ack, sizeof(ack));
        break;
    }

    /* ── GetPlayStatus (0x0F) → RetPlayStatus ── */
    case DR_GetPlayStatus: {
        /*  [PlayStatus:1B][Length:4B][Position:4B][BatteryLevel:1B]
         *  PlayStatus: reflects real play/pause state (set by PlayControl,
         *  lingo 0x04/0x29, via playback_state.c) — numeric values match
         *  DispRemote's PlayStatusType (Stopped=0, Playing=1, Paused=2).
         *  Length:   3000ms = 3 seconds  (matches our HungryFish)
         *  Position: 0ms
         *  Battery:  100%
         */
        uint8_t r[10];
        r[0] = (uint8_t)playback_get_state();
        r[1] = 0x00; r[2] = 0x00;
        r[3] = 0x0B; r[4] = 0xB8;         /* 3000ms = 0x00000BB8 */
        r[5] = 0x00; r[6] = 0x00;
        r[7] = 0x00; r[8] = 0x00;         /* position = 0 */
        r[9] = 100;                        /* battery 100% */
        RESPOND(DR_RetPlayStatus, r, sizeof(r));
        break;
    }

    /* ── GetIndexedPlayingTrackInfo (0x12) → RetIndexedPlayingTrackInfo ──
     * Wire layout (matches lingo-dispremote/handler.go + dispremote.go):
     *   response = [InfoType:1B][InfoData…]
     *   InfoType: 0=Caps 1=ChapterTimeName 2=Artist 3=Album 4=Genre
     *             5=Track(title) 6=Composer 7=Lyrics 8=ArtworkCount
     * We expose exactly ONE track, "HungryFish", 3000 ms long — the single
     * entry the plan calls for (one track, HungryFish).
     */
    case DR_GetIndexedPlayingTrackInfo: {
        if (cmd->payload_len < 1) break;
        uint8_t info_type = cmd->payload[0];
        uint8_t r[64];
        size_t  n = 0;
        r[n++] = info_type;
        switch (info_type) {
        case 0x00:  /* TrackInfoTypeCaps: Caps(4B)+TrackTotalMs(4B)+ChapterCount(2B) */
            r[n++] = 0x00; r[n++] = 0x00; r[n++] = 0x00; r[n++] = 0x00; /* caps=0 */
            r[n++] = 0x00; r[n++] = 0x00; r[n++] = 0x0B; r[n++] = 0xB8; /* 3000ms */
            r[n++] = 0x00; r[n++] = 0x00;                               /* chapters=0 */
            break;
        case 0x05: { /* TrackInfoTypeTrack: Title (null-terminated string) */
            const char *title = SONG_TITLE;
            size_t tl = strlen(title) + 1;
            if (n + tl <= sizeof(r)) { memcpy(&r[n], title, tl); n += tl; }
            break;
        }
        case 0x08:  /* TrackInfoTypeArtworkCount: None=0x08 */
            r[n++] = 0x08;
            break;
        default:    /* Artist/Album/Genre/Composer/Lyrics → empty string */
            r[n++] = 0x00;
            break;
        }
        RESPOND(DR_RetIndexedPlayingTrackInfo, r, n);
        break;
    }

    /* ── GetPowerBatteryState (0x18) → RetPowerBatteryState ── */
    case DR_GetPowerBatteryState: {
        uint8_t r[2] = { 0x01, 100 }; /* charging=1, level=100% */
        RESPOND(DR_RetPowerBatteryState, r, sizeof(r));
        break;
    }

    /* ── GetShuffle (0x1C) → RetShuffle ── */
    case DR_GetShuffle: {
        uint8_t r[1] = { 0x00 }; /* shuffle off */
        RESPOND(DR_RetShuffle, r, sizeof(r));
        break;
    }

    /* ── SetShuffle (0x1E) → ACK via General lingo ── */
    case DR_SetShuffle:
        /* No-op: respond nothing (handler.go has no response here) */
        break;

    /* ── GetRepeat (0x1F) → RetRepeat ── */
    case DR_GetRepeat: {
        uint8_t r[1] = { 0x00 }; /* repeat off */
        RESPOND(DR_RetRepeat, r, sizeof(r));
        break;
    }

    /* ── SetRepeat (0x21) ── */
    case DR_SetRepeat:
        break;

    /* ── GetNumPlayingTracks (0x35) → RetNumPlayingTracks ── */
    case DR_GetNumPlayingTracks: {
        uint8_t r[4] = { 0x00, 0x00, 0x00, 0x01 }; /* 1 track */
        RESPOND(DR_RetNumPlayingTracks, r, sizeof(r));
        break;
    }

    /* ── SetPlayStatusChangeNotif (0x37) ── */
    case DR_SetPlayStatusChangeNotif:
        /* Acknowledge with nothing (handler.go passes nil dev) */
        break;

    default:
        LOG_WRN("unhandled DispRemote cmd 0x%02x", cmd->cmd);
        break;
    }

#undef RESPOND
}
