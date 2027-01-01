/*
 * Digital Audio lingo (0x0A) handler — port of:
 *   ipod/lingo-audio/handler.go  HandleAudio() + Start()
 *
 * Start() sends GetAccSampleRateCaps when auth is complete.
 * HandleAudio() responds to RetAccSampleRateCaps with
 * TrackNewAudioAttributes{ SampleRate: 44100 }.
 */
#ifndef LINGO_AUDIO_H
#define LINGO_AUDIO_H

#include "iap_lingo.h"
#include "lingo_general.h"   /* for iap_send_fn */
#include <stdbool.h>

/* Send GetAccSampleRateCaps to kick off the audio negotiation.
 * Called from main loop when authentication is complete
 * (mirrors audio.Start() invoked from handlePacket() in main.go).
 */
void lingo_audio_start(iap_send_fn send, void *send_ctx);

/* Handle one Digital Audio lingo command. */
void lingo_audio_handle(const iap_cmd_t *cmd,
                        iap_send_fn send, void *send_ctx);

#endif /* LINGO_AUDIO_H */
