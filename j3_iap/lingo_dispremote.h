/*
 * Display Remote lingo (0x03) handler — port of:
 *   ipod/lingo-dispremote/handler.go  HandleDispRemote()
 *
 * The car sends display-remote commands to query play status, track info,
 * battery level, shuffle/repeat state, etc.  We respond with sensible
 * static values (one silent track always playing).
 */
#ifndef LINGO_DISPREMOTE_H
#define LINGO_DISPREMOTE_H

#include "iap_lingo.h"
#include "lingo_general.h"   /* for iap_send_fn */

void lingo_dispremote_handle(const iap_cmd_t *cmd,
                             iap_send_fn send, void *send_ctx);

#endif /* LINGO_DISPREMOTE_H */
