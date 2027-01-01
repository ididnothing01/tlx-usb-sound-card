/*
 * General lingo handler — faithful port of handler.go HandleGeneral().
 *
 * Key design decisions matching the Go source:
 *
 * 1. IdentifyDeviceLingoes: ACK success. If DeviceID != 0, send
 *    GetDevAuthenticationInfo (handler.go line 137-141).
 *
 * 2. RetDevAuthenticationInfo: For auth v1 (Major < 2) just ACK supported.
 *    For v2+, accumulate cert sections; when complete ACK + send challenge.
 *    Always respond AckDevAuthenticationStatus(PASSED) to the signature
 *    (handler.go line 169) — dummy auth, no real verification.
 *
 * 3. iPod auth side: echo back the challenge as the signature
 *    (handler.go line 181: RetiPodAuthenticationSignature{Signature: msg.Challenge}).
 *
 * 4. EndIDPS/StartIDPS: Reset trx counter, drive IDPS state machine.
 *    After EndIDPS(Continue) send GetDevAuthenticationInfo.
 *
 * 5. ReturniPodModelNum: iPhone 4, ModelID=0x00111349, model string "MC676".
 *
 * 6. LingoOptions for General: 0x000000063DEF73FF (handler.go line 60).
 */
#include "lingo_general.h"
#include "compat.h"
#include "iap_lingo.h"
#include <string.h>


/* ── Helper: build and send a response ──────────────────────────────────── */
static void respond(const iap_cmd_t *req,
                    uint8_t lingo, uint16_t cmd,
                    const uint8_t *payload, size_t len,
                    general_state_t *s,
                    iap_send_fn send, void *ctx)
{
    /* Copy transaction from request (Respond() in cmd.go) */
    const uint16_t *trx = req->has_transaction ? &req->transaction : NULL;
    send(lingo, cmd, trx, payload, len, ctx);
}

/* Convenience: ACK success for the incoming command */
static void ack_success(const iap_cmd_t *req,
                        general_state_t *s,
                        iap_send_fn send, void *ctx)
{
    uint8_t payload[2] = { ACK_SUCCESS, (uint8_t)req->cmd };
    respond(req, LINGO_GENERAL, GEN_ACK, payload, sizeof(payload), s, send, ctx);
}

static void ack_status(const iap_cmd_t *req, uint8_t status,
                       general_state_t *s,
                       iap_send_fn send, void *ctx)
{
    uint8_t payload[2] = { status, (uint8_t)req->cmd };
    respond(req, LINGO_GENERAL, GEN_ACK, payload, sizeof(payload), s, send, ctx);
}

static void ack_pending(const iap_cmd_t *req, uint32_t max_wait_ms,
                        general_state_t *s,
                        iap_send_fn send, void *ctx)
{
    uint8_t payload[7];
    payload[0] = ACK_PENDING;
    payload[1] = (uint8_t)req->cmd;
    payload[2] = (uint8_t)(max_wait_ms >> 24);
    payload[3] = (uint8_t)(max_wait_ms >> 16);
    payload[4] = (uint8_t)(max_wait_ms >> 8);
    payload[5] = (uint8_t)(max_wait_ms);
    respond(req, LINGO_GENERAL, GEN_ACK, payload, 6, s, send, ctx);
}

/* ── State init ─────────────────────────────────────────────────────────── */
void general_state_init(general_state_t *s)
{
    memset(s, 0, sizeof(*s));
    s->ui_mode    = UI_MODE_STANDARD;
    s->trx_enabled = false;
}

/* ── Main handler ────────────────────────────────────────────────────────── */
bool lingo_general_handle(const iap_cmd_t *cmd,
                          general_state_t *s,
                          iap_send_fn send, void *send_ctx)
{
    bool trigger_audio_start = false;
    const uint8_t *p = cmd->payload;
    size_t plen = cmd->payload_len;

#define RESPOND(lingo, cmdid, buf, len) \
    respond(cmd, (lingo), (cmdid), (buf), (len), s, send, send_ctx)
#define ACK_OK()   ack_success(cmd, s, send, send_ctx)
#define ACK_PEND(ms) ack_pending(cmd, (ms), s, send, send_ctx)

    switch (cmd->cmd) {

    /* ── RequestRemoteUIMode (0x03) → ReturnRemoteUIMode ── */
    case GEN_RequestRemoteUIMode: {
        uint8_t r = (s->ui_mode == UI_MODE_EXTENDED) ? 1 : 0;
        RESPOND(LINGO_GENERAL, GEN_ReturnRemoteUIMode, &r, 1);
        break;
    }

    /* ── EnterRemoteUIMode (0x05) ── */
    case GEN_EnterRemoteUIMode:
        if (s->ui_mode == UI_MODE_EXTENDED) {
            ACK_OK();
        } else {
            ACK_PEND(300);
            s->ui_mode = UI_MODE_EXTENDED;
            ACK_OK();
        }
        break;

    /* ── ExitRemoteUIMode (0x06) ── */
    case GEN_ExitRemoteUIMode:
        if (s->ui_mode != UI_MODE_EXTENDED) {
            ACK_OK();
        } else {
            ACK_PEND(300);
            s->ui_mode = UI_MODE_STANDARD;
            ACK_OK();
        }
        break;

    /* ── RequestiPodName (0x07) → ReturniPodName ── */
    case GEN_RequestiPodName: {
        const char *name = DEV_NAME;
        RESPOND(LINGO_GENERAL, GEN_ReturniPodName,
                (const uint8_t *)name, strlen(name) + 1);
        break;
    }

    /* ── RequestiPodSoftwareVersion (0x09) → ReturniPodSoftwareVersion ── */
    case GEN_RequestiPodSoftwareVersion: {
        uint8_t r[3] = {
            DEV_SW_VERSION_MAJ, DEV_SW_VERSION_MIN, DEV_SW_VERSION_REV
        };
        RESPOND(LINGO_GENERAL, GEN_ReturniPodSoftwareVersion, r, 3);
        break;
    }

    /* ── RequestiPodSerialNum (0x0B) → ReturniPodSerialNum ── */
    case GEN_RequestiPodSerialNum: {
        const char *sn = DEV_SERIAL_NUM;
        RESPOND(LINGO_GENERAL, GEN_ReturniPodSerialNum,
                (const uint8_t *)sn, strlen(sn) + 1);
        break;
    }

    /* ── RequestiPodModelNum (0x0D) → ReturniPodModelNum ── */
    case GEN_RequestiPodModelNum: {
        /* ModelID (4B BE) + model string (null-terminated) */
        const char *model = DEV_MODEL_STR;
        size_t slen = strlen(model) + 1;
        uint8_t r[4 + 16];
        r[0] = (uint8_t)(DEV_MODEL_ID >> 24);
        r[1] = (uint8_t)(DEV_MODEL_ID >> 16);
        r[2] = (uint8_t)(DEV_MODEL_ID >> 8);
        r[3] = (uint8_t)(DEV_MODEL_ID);
        memcpy(&r[4], model, slen);
        RESPOND(LINGO_GENERAL, GEN_ReturniPodModelNum, r, 4 + slen);
        break;
    }

    /* ── RequestLingoProtocolVersion (0x0F) → ReturnLingoProtocolVersion ── */
    case GEN_RequestLingoProtocolVersion: {
        if (plen < 1) break;
        uint8_t lingo_id = p[0];
        uint8_t maj = LINGO_VER_DEFAULT_MAJ;
        uint8_t min = LINGO_VER_DEFAULT_MIN;
        switch (lingo_id) {
        case LINGO_GENERAL:       maj = LINGO_VER_GENERAL_MAJ;       min = LINGO_VER_GENERAL_MIN;       break;
        case LINGO_DISP_REMOTE:   maj = LINGO_VER_DISP_REMOTE_MAJ;   min = LINGO_VER_DISP_REMOTE_MIN;   break;
        case LINGO_EXT_REMOTE:    maj = LINGO_VER_EXT_REMOTE_MAJ;    min = LINGO_VER_EXT_REMOTE_MIN;    break;
        case LINGO_DIGITAL_AUDIO: maj = LINGO_VER_DIGITAL_AUDIO_MAJ; min = LINGO_VER_DIGITAL_AUDIO_MIN; break;
        }
        uint8_t r[3] = { lingo_id, maj, min };
        RESPOND(LINGO_GENERAL, GEN_ReturnLingoProtocolVersion, r, 3);
        break;
    }

    /* ── RequestTransportMaxPayloadSize (0x11) → ReturnTransportMaxPayloadSize ── */
    case GEN_RequestTransportMaxPayloadSize: {
        uint8_t r[2] = {
            (uint8_t)(DEV_MAX_PAYLOAD >> 8),
            (uint8_t)(DEV_MAX_PAYLOAD & 0xFF)
        };
        RESPOND(LINGO_GENERAL, GEN_ReturnTransportMaxPayloadSize, r, 2);
        break;
    }

    /* ── IdentifyDeviceLingoes (0x13) → ACK; conditionally GetDevAuthInfo ── */
    case GEN_IdentifyDeviceLingoes: {
        /* payload: [Lingos:4B][Options:4B][DeviceID:4B] all big-endian */
        ACK_OK();
        if (plen >= 12) {
            uint32_t device_id = ((uint32_t)p[8]  << 24) | ((uint32_t)p[9]  << 16)
                               | ((uint32_t)p[10] <<  8) | (uint32_t)p[11];
            if (device_id != 0) {
                RESPOND(LINGO_GENERAL, GEN_GetDevAuthenticationInfo, NULL, 0);
            }
        }
        break;
    }

    /* ── RetDevAuthenticationInfo (0x15) ── */
    case GEN_RetDevAuthenticationInfo: {
        if (plen < 2) break;
        uint8_t major = p[0];
        uint8_t minor = p[1];
        (void)minor;

        if (major >= 2) {
            if (plen < 4) break;
            uint8_t cur_sec = p[2];
            uint8_t max_sec = p[3];
            const uint8_t *cert_data = p + 4;
            size_t cert_len = plen - 4;

            if (cur_sec == 0) {
                s->cert_len = 0;
            }
            if (s->cert_len + cert_len <= sizeof(s->cert_buf)) {
                memcpy(s->cert_buf + s->cert_len, cert_data, cert_len);
                s->cert_len += cert_len;
            }

            if (cur_sec < max_sec) {
                /* More sections coming — just ACK success */
                ACK_OK();
            } else {
                /* Last section: ACK with DevAuthInfoStatusSupported, then challenge */
                uint8_t ack_pay[1] = { DEV_AUTH_SUPPORTED };
                RESPOND(LINGO_GENERAL, GEN_AckDevAuthenticationInfo,
                        ack_pay, sizeof(ack_pay));
                /* Send GetDevAuthenticationSignatureV2 (20-byte challenge + counter) */
                uint8_t challenge[21];
                memset(challenge, 0, sizeof(challenge));
                challenge[20] = 0; /* counter = 0 */
                RESPOND(LINGO_GENERAL, GEN_GetDevAuthenticationSignature,
                        challenge, sizeof(challenge));
                /* Signal main loop: auth complete → start audio */
                trigger_audio_start = true;
            }
        } else {
            /* Auth v1: just ACK supported */
            uint8_t ack_pay[1] = { DEV_AUTH_SUPPORTED };
            RESPOND(LINGO_GENERAL, GEN_AckDevAuthenticationInfo,
                    ack_pay, sizeof(ack_pay));
            trigger_audio_start = true;
        }
        break;
    }

    /* ── RetDevAuthenticationSignature (0x18) → AckDevAuthenticationStatus ──
     * Dummy: always pass (no real crypto check).
     * Matches handler.go line 169.
     */
    case GEN_RetDevAuthenticationSignature: {
        uint8_t r[1] = { DEV_AUTH_PASSED };
        RESPOND(LINGO_GENERAL, GEN_AckDevAuthenticationStatus, r, 1);
        break;
    }

    /* ── GetiPodAuthenticationInfo (0x1A) → RetiPodAuthenticationInfo ── */
    case GEN_GetiPodAuthenticationInfo: {
        /* Major=1, Minor=1, CertCurrent=0, CertMax=0, no cert data */
        uint8_t r[4] = { 1, 1, 0, 0 };
        RESPOND(LINGO_GENERAL, GEN_RetiPodAuthenticationInfo, r, sizeof(r));
        break;
    }

    /* ── GetiPodAuthenticationSignature (0x1D) → RetiPodAuthenticationSignature ──
     * Echo challenge as signature (handler.go line 181).
     */
    case GEN_GetiPodAuthenticationSignature: {
        /* Payload: [Challenge:20B][Counter:1B]; echo challenge back */
        if (plen < 20) break;
        RESPOND(LINGO_GENERAL, GEN_RetiPodAuthenticationSignature, p, 20);
        break;
    }

    /* ── GetiPodOptions (0x24) → RetiPodOptions ── */
    case GEN_GetiPodOptions: {
        uint8_t r[8] = { 0 }; /* Options = 0 */
        RESPOND(LINGO_GENERAL, GEN_RetiPodOptions, r, sizeof(r));
        break;
    }

    /* ── GetiPodPreferences (0x29) → RetiPodPreferences ── */
    case GEN_GetiPodPreferences: {
        if (plen < 1) break;
        uint8_t r[2] = { p[0], 0x00 }; /* PrefClassID, SettingID=0 */
        RESPOND(LINGO_GENERAL, GEN_RetiPodPreferences, r, sizeof(r));
        break;
    }

    /* ── SetiPodPreferences (0x2B) ── */
    case GEN_SetiPodPreferences:
        ACK_OK();
        break;

    /* ── GetUIMode (0x35) → RetUIMode ── */
    case GEN_GetUIMode: {
        uint8_t r[1] = { s->ui_mode };
        RESPOND(LINGO_GENERAL, GEN_RetUIMode, r, 1);
        break;
    }

    /* ── SetUIMode (0x37) ──
     * Store the mode the car requests, so RequestRemoteUIMode/GetUIMode report
     * back consistently.  This Acura sends SetUIMode(EXTENDED) then immediately
     * RequestRemoteUIMode; if we ACK but keep reporting STANDARD it restarts
     * the whole handshake.  (The Go reference just ACKs without storing — fine
     * for its test docks, not for this head-unit.) */
    case GEN_SetUIMode:
        if (plen >= 1) {
            s->ui_mode = p[0];
            LOG_INF("SetUIMode → 0x%02x (car-requested)", p[0]);
        }
        ACK_OK();
        break;

    /* ── StartIDPS (0x38) ── */
    case GEN_StartIDPS:
        iap_trx_reset();
        s->trx_enabled = true;
        ACK_OK();
        break;

    /* ── SetFIDTokenValues (0x39) → RetFIDTokenValueACKs ──
     * Build ACKs for each token: [count][len][FIDType][FIDSubtype][0x00...]
     * Matches ackFIDTokenValues() in handler.go.
     */
    case GEN_SetFIDTokenValues: {
        if (plen < 1) break;
        uint8_t count = p[0];
        /* Build ack payload: [count][len_i][FIDType_i][FIDSub_i][0x00...] */
        uint8_t ack_buf[256];
        size_t  ack_pos = 0;
        ack_buf[ack_pos++] = count;
        size_t src = 1;
        for (uint8_t i = 0; i < count && src + 1 <= plen; i++) {
            uint8_t token_len = p[src++];
            if (src + token_len > plen) break;
            uint8_t fid_type = (token_len >= 1) ? p[src]     : 0;
            uint8_t fid_sub  = (token_len >= 2) ? p[src + 1] : 0;
            /* ack entry: [len=2][FIDType][FIDSub][0x00] */
            uint8_t ack_entry[4];
            uint8_t ack_data_len = 2;
            ack_entry[0] = fid_type;
            ack_entry[1] = fid_sub;
            /* Most tokens ACK with 0x00 status after the ID */
            ack_entry[2] = 0x00;
            /* AccInfoToken (subtype 0x02) also includes the info type */
            if (fid_type == 0x00 && fid_sub == 0x02 && token_len >= 3) {
                ack_data_len = 3;
                ack_entry[3] = p[src + 2]; /* AccInfoType */
            }
            if (ack_pos + 1 + ack_data_len < sizeof(ack_buf)) {
                ack_buf[ack_pos++] = ack_data_len;
                memcpy(&ack_buf[ack_pos], ack_entry, ack_data_len);
                ack_pos += ack_data_len;
            }
            src += token_len;
        }
        RESPOND(LINGO_GENERAL, GEN_RetFIDTokenValueACKs, ack_buf, ack_pos);
        break;
    }

    /* ── EndIDPS (0x3B) ── */
    case GEN_EndIDPS: {
        if (plen < 1) break;
        uint8_t status = p[0];
        switch (status) {
        case ACC_END_IDPS_CONTINUE: {
            uint8_t idps_ok[1] = { IDPS_STATUS_OK };
            RESPOND(LINGO_GENERAL, GEN_IDPSStatus, idps_ok, 1);
            /* Device-initiated: use a fresh trx, NOT the EndIDPS trx.
             * RESPOND copies cmd->transaction (0x0012 here); the car rejects
             * an auth challenge stamped with its own accessory counter. Matches
             * ipod.Send(tr, &GetDevAuthenticationInfo{}) at handler.go:224. */
            uint16_t t = iap_trx_next();
            send(LINGO_GENERAL, GEN_GetDevAuthenticationInfo, &t, NULL, 0, send_ctx);
            break;
        }
        case ACC_END_IDPS_RESET: {
            uint8_t idps_r[1] = { IDPS_STATUS_TIME_LIMIT_NOT_EXCEED };
            RESPOND(LINGO_GENERAL, GEN_IDPSStatus, idps_r, 1);
            break;
        }
        case ACC_END_IDPS_ABANDON: {
            uint8_t idps_a[1] = { IDPS_STATUS_WILL_NOT_ACCEPT };
            RESPOND(LINGO_GENERAL, GEN_IDPSStatus, idps_a, 1);
            break;
        }
        case ACC_END_IDPS_NEW_LINK:
        default:
            break;
        }
        break;
    }

    /* ── SetEventNotification (0x49) ── */
    case GEN_SetEventNotification:
        ACK_OK();
        break;

    /* ── GetiPodOptionsForLingo (0x4B) → RetiPodOptionsForLingo ── */
    case GEN_GetiPodOptionsForLingo: {
        if (plen < 1) break;
        uint8_t lingo_id = p[0];
        uint64_t opts = 0;
        if (lingo_id == LINGO_GENERAL) {
            opts = LINGO_OPTIONS_GENERAL;
        }
        uint8_t r[9];
        r[0] = lingo_id;
        r[1] = (uint8_t)(opts >> 56); r[2] = (uint8_t)(opts >> 48);
        r[3] = (uint8_t)(opts >> 40); r[4] = (uint8_t)(opts >> 32);
        r[5] = (uint8_t)(opts >> 24); r[6] = (uint8_t)(opts >> 16);
        r[7] = (uint8_t)(opts >>  8); r[8] = (uint8_t)(opts);
        RESPOND(LINGO_GENERAL, GEN_RetiPodOptionsForLingo, r, sizeof(r));
        break;
    }

    /* ── GetEventNotification (0x4D) → RetEventNotification ── */
    case GEN_GetEventNotification: {
        uint8_t r[8] = { 0 }; /* EventMask = 0 */
        RESPOND(LINGO_GENERAL, GEN_RetEventNotification, r, sizeof(r));
        break;
    }

    /* ── GetSupportedEventNotification (0x4F) → RetSupportedEventNotification ── */
    case GEN_GetSupportedEventNotification: {
        uint8_t r[8] = { 0 }; /* SupportedEventMask = 0 */
        RESPOND(LINGO_GENERAL, GEN_RetSupportedEventNotification, r, sizeof(r));
        break;
    }

    /* ── CancelCommand (0x50) ── */
    case GEN_CancelCommand:
        ACK_OK();
        break;

    /* ── RequestApplicationLaunch (0x64) → ACK Failed ── */
    case GEN_RequestApplicationLaunch:
        ack_status(cmd, ACK_FAILED, s, send, send_ctx);
        break;

    /* ── GetNowPlayingFocusApp (0x65) → RetNowPlayingFocusApp ── */
    case GEN_GetNowPlayingFocusApp: {
        uint8_t r[1] = { 0x00 }; /* empty AppID string (null terminator) */
        RESPOND(LINGO_GENERAL, GEN_RetNowPlayingFocusApp, r, 1);
        break;
    }

    /* ── Unknown / unhandled → ACK UnknownID ── */
    default:
        LOG_WRN("unhandled General cmd 0x%02x", cmd->cmd);
        ack_status(cmd, ACK_UNKNOWN_ID, s, send, send_ctx);
        break;
    }

#undef RESPOND
#undef ACK_OK
#undef ACK_PEND

    return trigger_audio_start;
}
