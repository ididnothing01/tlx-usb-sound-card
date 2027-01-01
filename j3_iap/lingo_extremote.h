/*
 * Extended Interface lingo (0x04) handler — port of lingo-extremote/handler.go.
 *
 * This head-unit, once it's told the iPod is in EXTENDED UI mode, drives the
 * Extended Interface lingo (database browsing + play status).  The vanilla
 * dispatcher no-op'd this whole lingo, so the car timed out waiting for a
 * reply to GetPlayStatus (0x001C) and restarted.  We answer the common
 * commands with a single-track ("HungryFish") view, mirroring the Go source.
 *
 * NOTE: Extended Interface command IDs are 2 bytes (big-endian); iap_cmd_parse
 * / iap_cmd_build already treat lingo 0x04 as wide.
 */
#ifndef LINGO_EXTREMOTE_H
#define LINGO_EXTREMOTE_H

#include "iap_lingo.h"
#include "lingo_general.h"   /* for iap_send_fn */

void lingo_extremote_handle(const iap_cmd_t *cmd,
                            iap_send_fn send, void *send_ctx);

#endif /* LINGO_EXTREMOTE_H */
