/*
 * playback_state — tracks play/pause state so GetPlayStatus (DispRemote and
 * Extended Interface lingos) reflects what the car's transport buttons
 * (PlayControl, lingo 0x04/0x29) actually did, instead of a hardcoded value.
 *
 * The daemon is single-threaded (one blocking read loop over /dev/iap0), so a
 * plain static is race-free — same reasoning as iap_lingo.c's trx_counter.
 */
#ifndef PLAYBACK_STATE_H
#define PLAYBACK_STATE_H

#include <stdint.h>

/* Numeric values matter: they match both DispRemote's PlayStatusType
 * (Stopped=0, Playing=1, Paused=2) and Extended Interface's PlayerState
 * (Stopped=0x00, Playing=0x01, Paused=0x02), so callers can cast directly. */
typedef enum {
    PLAYBACK_STOPPED = 0,
    PLAYBACK_PLAYING = 1,
    PLAYBACK_PAUSED  = 2,
} playback_state_t;

void playback_state_init(void);

/* Apply a PlayControlCmd byte (extremote.go PlayControlCmd) from the car's
 * transport buttons. Track navigation (next/prev/chapter/FF/REW) does not
 * change the play/pause state — we only expose a single track. */
void playback_apply_control(uint8_t play_control_cmd);

playback_state_t playback_get_state(void);

#endif /* PLAYBACK_STATE_H */
