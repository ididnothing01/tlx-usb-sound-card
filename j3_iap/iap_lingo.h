/*
 * iAP command/lingo IDs and wire-format structs.
 *
 * Ported from:
 *   ipod/lingo.go          – lingo IDs, LingoCmdID encoding
 *   ipod/lingo-general/general.go  – all General lingo structs
 *   ipod/lingo-audio/audio.go      – Digital Audio lingo structs
 *   ipod/lingo-dispremote/dispremote.go – Display Remote structs
 *   ipod/lingo-simpleremote/simpleremote.go
 *
 * All multi-byte integers on the wire are big-endian (network order).
 *
 * Payload layout in a packet (cmd.go MarshalCmd):
 *   [LINGO_ID : 1B]
 *   [CMD_ID   : 1B (most lingos) or 2B (ExtRemote lingo 0x04)]
 *   [TRANSACTION : 2B, only when trx_enabled]
 *   [PAYLOAD data]
 */
#ifndef IAP_LINGO_H
#define IAP_LINGO_H

#include <stdbool.h>

#include <stdint.h>
#include <stddef.h>

/* ── Lingo IDs ───────────────────────────────────────────────────────────── */
#define LINGO_GENERAL        0x00U
#define LINGO_SIMPLE_REMOTE  0x02U
#define LINGO_DISP_REMOTE    0x03U
#define LINGO_EXT_REMOTE     0x04U   /* 2-byte cmd ID */
#define LINGO_USB_HOST       0x06U
#define LINGO_RF_TUNER       0x07U
#define LINGO_EQ             0x08U
#define LINGO_SPORTS         0x09U
#define LINGO_DIGITAL_AUDIO  0x0AU
#define LINGO_STORAGE        0x0CU

/* ── General lingo command IDs (lingo-general/general.go) ─────────────────── */
#define GEN_RequestIdentify                 0x00U
#define GEN_ACK                             0x02U
#define GEN_RequestRemoteUIMode             0x03U
#define GEN_ReturnRemoteUIMode              0x04U
#define GEN_EnterRemoteUIMode               0x05U
#define GEN_ExitRemoteUIMode                0x06U
#define GEN_RequestiPodName                 0x07U
#define GEN_ReturniPodName                  0x08U
#define GEN_RequestiPodSoftwareVersion      0x09U
#define GEN_ReturniPodSoftwareVersion       0x0AU
#define GEN_RequestiPodSerialNum            0x0BU
#define GEN_ReturniPodSerialNum             0x0CU
#define GEN_RequestiPodModelNum             0x0DU
#define GEN_ReturniPodModelNum              0x0EU
#define GEN_RequestLingoProtocolVersion     0x0FU
#define GEN_ReturnLingoProtocolVersion      0x10U
#define GEN_RequestTransportMaxPayloadSize  0x11U
#define GEN_ReturnTransportMaxPayloadSize   0x12U
#define GEN_IdentifyDeviceLingoes           0x13U
#define GEN_GetDevAuthenticationInfo        0x14U
#define GEN_RetDevAuthenticationInfo        0x15U
#define GEN_AckDevAuthenticationInfo        0x16U
#define GEN_GetDevAuthenticationSignature   0x17U
#define GEN_RetDevAuthenticationSignature   0x18U
#define GEN_AckDevAuthenticationStatus     0x19U
#define GEN_GetiPodAuthenticationInfo       0x1AU
#define GEN_RetiPodAuthenticationInfo       0x1BU
#define GEN_AckiPodAuthenticationInfo       0x1CU
#define GEN_GetiPodAuthenticationSignature  0x1DU
#define GEN_RetiPodAuthenticationSignature  0x1EU
#define GEN_AckiPodAuthenticationStatus     0x1FU
#define GEN_NotifyiPodStateChange           0x23U
#define GEN_GetiPodOptions                  0x24U
#define GEN_RetiPodOptions                  0x25U
#define GEN_GetAccessoryInfo                0x27U
#define GEN_RetAccessoryInfo                0x28U
#define GEN_GetiPodPreferences              0x29U
#define GEN_RetiPodPreferences              0x2AU
#define GEN_SetiPodPreferences              0x2BU
#define GEN_GetUIMode                       0x35U
#define GEN_RetUIMode                       0x36U
#define GEN_SetUIMode                       0x37U
#define GEN_StartIDPS                       0x38U
#define GEN_SetFIDTokenValues               0x39U
#define GEN_RetFIDTokenValueACKs            0x3AU
#define GEN_EndIDPS                         0x3BU
#define GEN_IDPSStatus                      0x3CU
#define GEN_OpenDataSessionForProtocol      0x3FU
#define GEN_CloseDataSession                0x40U
#define GEN_DevACK                          0x41U
#define GEN_DevDataTransfer                 0x42U
#define GEN_iPodDataTransfer                0x43U
#define GEN_SetAccStatusNotification        0x46U
#define GEN_RetAccStatusNotification        0x47U
#define GEN_AccessoryStatusNotification     0x48U
#define GEN_SetEventNotification            0x49U
#define GEN_iPodNotification                0x4AU
#define GEN_GetiPodOptionsForLingo          0x4BU
#define GEN_RetiPodOptionsForLingo          0x4CU
#define GEN_GetEventNotification            0x4DU
#define GEN_RetEventNotification            0x4EU
#define GEN_GetSupportedEventNotification   0x4FU
#define GEN_CancelCommand                   0x50U
#define GEN_RetSupportedEventNotification   0x51U
#define GEN_SetAvailableCurrent             0x54U
#define GEN_RequestApplicationLaunch        0x64U
#define GEN_GetNowPlayingFocusApp           0x65U
#define GEN_RetNowPlayingFocusApp           0x66U

/* ── Digital Audio lingo command IDs (lingo-audio/audio.go) ─────────────── */
#define AUD_AccAck                  0x00U
#define AUD_iPodAck                 0x01U
#define AUD_GetAccSampleRateCaps    0x02U
#define AUD_RetAccSampleRateCaps    0x03U
#define AUD_TrackNewAudioAttributes 0x04U
#define AUD_SetVideoDelay           0x05U

/* ── Display Remote lingo command IDs ───────────────────────────────────── */
#define DR_SetRemoteEventNotification    0x08U
#define DR_GetPlayStatus                 0x0FU
#define DR_RetPlayStatus                 0x10U
#define DR_SetCurrentPlayingTrack        0x11U
#define DR_GetIndexedPlayingTrackInfo    0x12U
#define DR_RetIndexedPlayingTrackInfo    0x13U
#define DR_GetArtworkFormats             0x14U
#define DR_RetArtworkFormats             0x15U
#define DR_GetArtworkData                0x16U
#define DR_RetArtworkData                0x17U
#define DR_GetPowerBatteryState          0x18U
#define DR_RetPowerBatteryState          0x19U
#define DR_GetShuffle                    0x1CU
#define DR_RetShuffle                    0x1DU
#define DR_SetShuffle                    0x1EU
#define DR_GetRepeat                     0x1FU
#define DR_RetRepeat                     0x20U
#define DR_SetRepeat                     0x21U
#define DR_SetDisplayImage               0x22U
#define DR_GetMonoDisplayImageLimits     0x23U
#define DR_RetMonoDisplayImageLimits     0x24U
#define DR_GetNumPlayingTracks           0x35U
#define DR_RetNumPlayingTracks           0x36U
#define DR_SetPlayStatusChangeNotif      0x37U
#define DR_PlayStatusChangeNotif         0x38U
#define DR_GetColorDisplayImageLimits    0x39U
#define DR_RetColorDisplayImageLimits    0x3AU

/* ── ACK status codes ────────────────────────────────────────────────────── */
#define ACK_SUCCESS    0x00U
#define ACK_FAILED     0x02U
#define ACK_UNKNOWN_ID 0x05U
#define ACK_PENDING    0x06U

/* ── Dev Auth status ─────────────────────────────────────────────────────── */
#define DEV_AUTH_SUPPORTED 0x00U
#define DEV_AUTH_PASSED    0x00U
#define DEV_AUTH_FAILED    0x01U

/* ── IDPS status codes ───────────────────────────────────────────────────── */
#define IDPS_STATUS_OK                    0x00U
#define IDPS_STATUS_TIME_LIMIT_NOT_EXCEED 0x04U
#define IDPS_STATUS_WILL_NOT_ACCEPT       0x06U

/* ── EndIDPS accessory status ────────────────────────────────────────────── */
#define ACC_END_IDPS_CONTINUE  0x00U
#define ACC_END_IDPS_RESET     0x01U
#define ACC_END_IDPS_ABANDON   0x02U
#define ACC_END_IDPS_NEW_LINK  0x03U

/* ── UIMode ──────────────────────────────────────────────────────────────── */
#define UI_MODE_STANDARD  0x00U
#define UI_MODE_EXTENDED  0x01U
#define UI_MODE_IPOD_OUT  0x02U

/* ── Lingo bitmask used in IdentifyDeviceLingoes (general.go DevGeneral) ─── */
#define LINGO_OPTIONS_GENERAL  0x000000063DEF73FFULL

/* ── Device identity strings (general.go DevGeneral) ────────────────────── */
#define DEV_NAME            "ipod-gadget"
#define DEV_SW_VERSION_MAJ  7U
#define DEV_SW_VERSION_MIN  1U
#define DEV_SW_VERSION_REV  2U
#define DEV_SERIAL_NUM      "abcd1234"
/* Model: iPhone 4 (MC676), ModelID 0x00111349 */
#define DEV_MODEL_ID        0x00111349UL
#define DEV_MODEL_STR       "MC676"

/* ── MaxPayload reported to accessory (general.go) ───────────────────────── */
#define DEV_MAX_PAYLOAD  65535U

/* ── Lingo protocol versions (general.go LingoProtocolVersion) ───────────── */
#define LINGO_VER_GENERAL_MAJ        1U
#define LINGO_VER_GENERAL_MIN        9U
#define LINGO_VER_DISP_REMOTE_MAJ    1U
#define LINGO_VER_DISP_REMOTE_MIN    5U
#define LINGO_VER_EXT_REMOTE_MAJ     1U
#define LINGO_VER_EXT_REMOTE_MIN    12U
#define LINGO_VER_DIGITAL_AUDIO_MAJ  1U
#define LINGO_VER_DIGITAL_AUDIO_MIN  2U
#define LINGO_VER_DEFAULT_MAJ        1U
#define LINGO_VER_DEFAULT_MIN        1U

/* ── Parsed iAP command ──────────────────────────────────────────────────── */
typedef struct {
    uint8_t  lingo;
    uint16_t cmd;           /* 1-byte for most lingos, 2-byte for ExtRemote */
    uint16_t transaction;   /* valid only when has_transaction == true */
    bool     has_transaction;
    const uint8_t *payload;
    size_t   payload_len;
} iap_cmd_t;

/* Parse the payload portion of an iAP packet (after CRC verification).
 * buf points to [lingo_id][cmd_id…][optional_trx][data…].
 * trx_enabled mirrors CommandSerde.TrxEnabled in cmd.go.
 * Returns 0 on success.
 */
int iap_cmd_parse(const uint8_t *buf, size_t len,
                  bool trx_enabled, iap_cmd_t *out);

/* ── Transaction tracking (cmd.go TrxReset / TrxNext) ───────────────────── */
void     iap_trx_reset(void);
uint16_t iap_trx_next(void);

/* ── Serialise a response into out_buf ───────────────────────────────────
 * Writes [lingo][cmd][optional trx][payload] into out_buf.
 * Returns number of bytes written, or negative on error.
 */
int iap_cmd_build(uint8_t lingo, uint16_t cmd,
                  const uint16_t *transaction,   /* NULL → omit */
                  const uint8_t *payload, size_t payload_len,
                  bool trx_enabled,
                  uint8_t *out_buf, size_t out_buf_size);

#endif /* IAP_LINGO_H */
