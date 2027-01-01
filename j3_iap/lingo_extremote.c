/*
 * Extended Interface lingo (0x04) — port of lingo-extremote/handler.go.
 * Single-track ("HungryFish") database view + play status, enough to get past
 * the head-unit's extended-interface probing after it enters extended UI mode.
 */
#include "lingo_extremote.h"
#include "compat.h"
#include "playback_state.h"
#include <string.h>

#define SONG_TITLE  "HungryFish"
#define SONG_ARTIST "iPod"
#define SONG_ALBUM  "iPod"

/* ── Extended Interface command IDs (extremote.go) ───────────────────────── */
#define EXT_ACK                          0x0001
#define EXT_GetCurrentPlayingTrackChapterInfo 0x0002
#define EXT_ReturnCurrentPlayingTrackChapterInfo 0x0003
#define EXT_GetIndexedPlayingTrackInfo   0x000C
#define EXT_ReturnIndexedPlayingTrackInfo 0x000D
#define EXT_ResetDBSelection             0x0016
#define EXT_SelectDBRecord               0x0017
#define EXT_GetNumberCategorizedDBRecords 0x0018
#define EXT_ReturnNumberCategorizedDBRecords 0x0019
#define EXT_RetrieveCategorizedDatabaseRecords 0x001A
#define EXT_ReturnCategorizedDatabaseRecord   0x001B
#define EXT_GetPlayStatus                0x001C
#define EXT_ReturnPlayStatus             0x001D
#define EXT_GetCurrentPlayingTrackIndex  0x001E
#define EXT_ReturnCurrentPlayingTrackIndex 0x001F
#define EXT_GetIndexedPlayingTrackTitle  0x0020
#define EXT_ReturnIndexedPlayingTrackTitle 0x0021
#define EXT_GetIndexedPlayingTrackArtistName 0x0022
#define EXT_ReturnIndexedPlayingTrackArtistName 0x0023
#define EXT_GetIndexedPlayingTrackAlbumName 0x0024
#define EXT_ReturnIndexedPlayingTrackAlbumName 0x0025
#define EXT_SetPlayStatusChangeNotification 0x0026
#define EXT_PlayStatusChangeNotification 0x0027
#define EXT_PlayCurrentSelection         0x0028
#define EXT_PlayControl                  0x0029
#define EXT_GetShuffle                   0x002C
#define EXT_ReturnShuffle                0x002D
#define EXT_SetShuffle                   0x002E
#define EXT_GetRepeat                    0x002F
#define EXT_ReturnRepeat                 0x0030
#define EXT_SetRepeat                    0x0031
#define EXT_SetDisplayImage              0x0032
#define EXT_GetMonoDisplayImageLimits    0x0033
#define EXT_ReturnMonoDisplayImageLimits 0x0034
#define EXT_GetNumPlayingTracks          0x0035
#define EXT_ReturnNumPlayingTracks       0x0036
#define EXT_SetCurrentPlayingTrack       0x0037
#define EXT_GetColorDisplayImageLimits   0x0039
#define EXT_ReturnColorDisplayImageLimits 0x003A
#define EXT_ResetDBSelectionHierarchy    0x003B

#define EXT_ACK_SUCCESS 0x00
#define EXT_ACK_FAILED  0x02

/* PlayControlCmd (extremote.go) — what the car's transport buttons send. */
#define PLAYCTL_TOGGLE       0x01
#define PLAYCTL_STOP         0x02
#define PLAYCTL_NEXT_TRACK   0x03
#define PLAYCTL_PREV_TRACK   0x04
#define PLAYCTL_START_FF     0x05
#define PLAYCTL_START_REW    0x06
#define PLAYCTL_END_FF_REW   0x07
#define PLAYCTL_NEXT         0x08
#define PLAYCTL_PREV         0x09
#define PLAYCTL_PLAY         0x0A
#define PLAYCTL_PAUSE        0x0B
#define PLAYCTL_NEXT_CHAPTER 0x0C
#define PLAYCTL_PREV_CHAPTER 0x0D

static const char *playcontrol_name(uint8_t v)
{
    switch (v) {
    case PLAYCTL_TOGGLE:       return "TOGGLE (play/pause)";
    case PLAYCTL_STOP:         return "STOP";
    case PLAYCTL_NEXT_TRACK:   return "NEXT_TRACK";
    case PLAYCTL_PREV_TRACK:   return "PREV_TRACK";
    case PLAYCTL_START_FF:     return "START_FF";
    case PLAYCTL_START_REW:    return "START_REW";
    case PLAYCTL_END_FF_REW:   return "END_FF_REW";
    case PLAYCTL_NEXT:         return "NEXT";
    case PLAYCTL_PREV:         return "PREV";
    case PLAYCTL_PLAY:         return "PLAY";
    case PLAYCTL_PAUSE:        return "PAUSE";
    case PLAYCTL_NEXT_CHAPTER: return "NEXT_CHAPTER";
    case PLAYCTL_PREV_CHAPTER: return "PREV_CHAPTER";
    default:                   return "?";
    }
}

#define PLAYER_STATE_STOPPED 0x00
#define PLAYER_STATE_PLAYING 0x01
#define PLAYER_STATE_PAUSED  0x02

static void put_be32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24); b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);  b[3] = (uint8_t)v;
}

void lingo_extremote_handle(const iap_cmd_t *cmd,
                            iap_send_fn send, void *send_ctx)
{
    const uint16_t *trx = cmd->has_transaction ? &cmd->transaction : NULL;

#define RESPOND(cmdid, buf, len) \
    send(LINGO_EXT_REMOTE, (cmdid), trx, (buf), (len), send_ctx)

    /* Extended-lingo ACK: [status:1][acked cmd ID:2 BE] */
#define ACK(status) do {                                        \
        uint8_t a[3] = { (status),                              \
                         (uint8_t)(cmd->cmd >> 8),              \
                         (uint8_t)(cmd->cmd & 0xFF) };          \
        RESPOND(EXT_ACK, a, sizeof(a));                         \
    } while (0)

    switch (cmd->cmd) {

    case EXT_GetCurrentPlayingTrackChapterInfo: {
        /* [CurrentChapterIndex:4 BE][ChapterCount:4 BE] */
        uint8_t r[8];
        put_be32(&r[0], 0);   /* chapter 0 */
        put_be32(&r[4], 1);   /* 1 chapter */
        RESPOND(EXT_ReturnCurrentPlayingTrackChapterInfo, r, sizeof(r));
        break;
    }

    case EXT_GetIndexedPlayingTrackInfo: {
        /* payload: [InfoType:1][TrackIndex:4 BE][ChapterIndex:2 BE] */
        if (cmd->payload_len < 1) break;
        uint8_t info_type = cmd->payload[0];
        uint8_t r[16];
        size_t  n = 0;
        r[n++] = info_type;
        switch (info_type) {
        case 0x00:  /* TrackInfoCaps: Caps(4)+TrackLength(4)+ChapterCount(2) */
            put_be32(&r[n], 0); n += 4;
            put_be32(&r[n], 3000); n += 4;   /* HungryFish = 3s */
            r[n++] = 0x00; r[n++] = 0x01;    /* 1 chapter */
            break;
        case 0x03:  /* TrackInfoDescription */
        case 0x04:  /* TrackInfoLyrics: TrackLongText{Flags,PacketIndex:2,Text} */
            r[n++] = 0x00;             /* Flags */
            r[n++] = 0x00; r[n++] = 0x00;  /* PacketIndex */
            r[n++] = 0x00;             /* empty text */
            break;
        case 0x07:  /* TrackInfoArtworkCount: no payload */
            break;
        default:    /* matches Go's default: []byte{0x00} */
            r[n++] = 0x00;
            break;
        }
        RESPOND(EXT_ReturnIndexedPlayingTrackInfo, r, n);
        break;
    }

    case EXT_GetPlayStatus: {
        /* [TrackLength:4 BE ms][TrackPosition:4 BE ms][State:1] */
        uint8_t r[9];
        put_be32(&r[0], 3000);   /* HungryFish = 3 s */
        put_be32(&r[4], 0);      /* position 0 */
        r[8] = (uint8_t)playback_get_state();
        RESPOND(EXT_ReturnPlayStatus, r, sizeof(r));
        break;
    }

    case EXT_GetCurrentPlayingTrackIndex: {
        uint8_t r[4]; put_be32(&r[0], 0);   /* track 0 */
        RESPOND(EXT_ReturnCurrentPlayingTrackIndex, r, sizeof(r));
        break;
    }

    case EXT_GetIndexedPlayingTrackTitle:
        RESPOND(EXT_ReturnIndexedPlayingTrackTitle,
                (const uint8_t *)SONG_TITLE, strlen(SONG_TITLE) + 1);
        break;

    case EXT_GetIndexedPlayingTrackArtistName:
        RESPOND(EXT_ReturnIndexedPlayingTrackArtistName,
                (const uint8_t *)SONG_ARTIST, strlen(SONG_ARTIST) + 1);
        break;

    case EXT_GetIndexedPlayingTrackAlbumName:
        RESPOND(EXT_ReturnIndexedPlayingTrackAlbumName,
                (const uint8_t *)SONG_ALBUM, strlen(SONG_ALBUM) + 1);
        break;

    case EXT_GetNumberCategorizedDBRecords: {
        uint8_t r[4]; put_be32(&r[0], 1);   /* one record */
        RESPOND(EXT_ReturnNumberCategorizedDBRecords, r, sizeof(r));
        break;
    }

    case EXT_GetNumPlayingTracks: {
        uint8_t r[4]; put_be32(&r[0], 1);   /* one track */
        RESPOND(EXT_ReturnNumPlayingTracks, r, sizeof(r));
        break;
    }

    case EXT_RetrieveCategorizedDatabaseRecords:
        /* ReturnCategorizedDatabaseRecord — index(4) + name string.  Return a
         * single record named HungryFish (index 0). */
        {
            uint8_t r[4 + 16];
            put_be32(&r[0], 0);
            size_t sl = strlen(SONG_TITLE) + 1;
            memcpy(&r[4], SONG_TITLE, sl);
            RESPOND(EXT_ReturnCategorizedDatabaseRecord, r, 4 + sl);
        }
        break;

    case EXT_GetShuffle: {
        uint8_t r[1] = { 0x00 };   /* shuffle off */
        RESPOND(EXT_ReturnShuffle, r, 1);
        break;
    }

    case EXT_GetRepeat: {
        uint8_t r[1] = { 0x00 };   /* repeat off */
        RESPOND(EXT_ReturnRepeat, r, 1);
        break;
    }

    case EXT_GetMonoDisplayImageLimits:
    case EXT_GetColorDisplayImageLimits: {
        /* [MaxWidth:2 BE][MaxHeight:2 BE][PixelFormat:1] */
        uint8_t r[5] = { 0x02, 0x80, 0x03, 0xC0, 0x01 };  /* 640x960, fmt 1 */
        RESPOND(cmd->cmd == EXT_GetMonoDisplayImageLimits
                ? EXT_ReturnMonoDisplayImageLimits
                : EXT_ReturnColorDisplayImageLimits, r, sizeof(r));
        break;
    }

    case EXT_PlayControl: {
        uint8_t v = (cmd->payload_len >= 1) ? cmd->payload[0] : 0xFF;
        LOG_INF("PlayControl: car pressed %s (0x%02x)", playcontrol_name(v), v);
        playback_apply_control(v);
        ACK(EXT_ACK_SUCCESS);
        break;
    }

    /* Commands that just need an ACK */
    case EXT_ResetDBSelection:
    case EXT_SelectDBRecord:
    case EXT_SetPlayStatusChangeNotification:
    case EXT_PlayCurrentSelection:
    case EXT_SetShuffle:
    case EXT_SetRepeat:
    case EXT_SetDisplayImage:
    case EXT_SetCurrentPlayingTrack:
        ACK(EXT_ACK_SUCCESS);
        break;

    case EXT_ResetDBSelectionHierarchy:
        ACK(EXT_ACK_FAILED);
        break;

    default:
        LOG_WRN("unhandled ExtRemote cmd 0x%04x — ACK failed", cmd->cmd);
        ACK(EXT_ACK_FAILED);
        break;
    }

#undef RESPOND
#undef ACK
}
