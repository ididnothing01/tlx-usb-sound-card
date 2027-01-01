#include "playback_state.h"
#include "compat.h"
#include "port_link.h"   /* was ../level_link.h on board B — see port_link.h */

/* PlayControlCmd values (extremote.go) that affect play/pause state. */
#define PLAYCTL_TOGGLE 0x01
#define PLAYCTL_STOP   0x02
#define PLAYCTL_PLAY   0x0A
#define PLAYCTL_PAUSE  0x0B

static playback_state_t g_state;

void playback_state_init(void)
{
    /* Start "playing" — matches the audio session that's already streaming
     * by the time iAP negotiation reaches GetPlayStatus. */
    g_state = PLAYBACK_PLAYING;
}

void playback_apply_control(uint8_t play_control_cmd)
{
    playback_state_t before = g_state;

    switch (play_control_cmd) {
    case PLAYCTL_TOGGLE:
        g_state = (g_state == PLAYBACK_PLAYING) ? PLAYBACK_PAUSED : PLAYBACK_PLAYING;
        break;
    case PLAYCTL_PLAY:
        g_state = PLAYBACK_PLAYING;
        break;
    case PLAYCTL_PAUSE:
        g_state = PLAYBACK_PAUSED;
        break;
    case PLAYCTL_STOP:
        g_state = PLAYBACK_STOPPED;
        break;
    default:
        /* Track navigation / FF / REW: no play-state change (single track). */
        break;
    }

    if (g_state != before) {
        LOG_INF("playback state: %d -> %d", before, g_state);
    }

    /* Forward the press to the phone, which is the source of truth for what is
     * actually playing. The raw iAP value goes on the wire untranslated; the
     * mapping to a HID usage happens on A (HID_UPDATE_PLAN.md §3.4).
     *
     * g_state above is now only what B REPORTS to the car over GetPlayStatus
     * (lingo_extremote.c) — it no longer mutes anything, and it can lag the
     * phone (e.g. the user pauses on the phone itself). The reverse state path
     * (HID_UPDATE_PLAN.md §6) is what would make it authoritative; it is
     * deliberately out of scope here. */
    level_link_send_command(play_control_cmd);
}

playback_state_t playback_get_state(void)
{
    return g_state;
}
