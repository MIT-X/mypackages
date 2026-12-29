/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zmesh_wire_defs.h — Single Source of Truth for IEEE 1905.1a, WFA EasyMesh R2,
 *                     ZMesh-Ext v1.2 Takeover & ZMesh-AC v3.1 Enterprise Wire Payloads.
 *
 * Enforced byte-for-byte identical (SHA-256 gated by verify_ac_v3_gate.py) across
 * package/fxfall/zmesh and package/fxfall/zmesh-agent so wire opcodes, capability
 * bitfields, and TLV identifiers can NEVER drift (FG-ZMA-01/02/25/26, FG-AC-02/20/21).
 */
#ifndef ZMESH_WIRE_DEFS_H
#define ZMESH_WIRE_DEFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* IEEE 1905.1a CMDU header (8 bytes) */
#define ZMESH_1905_HDR_LEN                 8U
#define ZMESH_1905_FLAG_LAST_FRAG          0x80U
#define ZMESH_1905_FLAG_RELAY              0x40U

/* IEEE 1905.1-2013 & WFA Multi-AP R1/R2/R3 Standard CMDU Message Types */
#define ZMESH_CMDU_TOPO_DISCOVERY          0x0000U
#define ZMESH_CMDU_TOPO_NOTIFICATION       0x0001U
#define ZMESH_CMDU_TOPO_QUERY              0x0002U
#define ZMESH_CMDU_TOPO_RESPONSE           0x0003U
#define ZMESH_CMDU_VENDOR_SPECIFIC         0x0004U
#define ZMESH_CMDU_LINK_METRIC_QUERY       0x0005U
#define ZMESH_CMDU_LINK_METRIC_RESP        0x0006U
#define ZMESH_CMDU_AP_AUTOCFG_SEARCH       0x0007U
#define ZMESH_CMDU_AP_AUTOCFG_RESP         0x0008U
#define ZMESH_CMDU_AP_AUTOCFG_WSC          0x0009U
#define ZMESH_CMDU_AP_AUTOCFG_RENEW        0x000AU

#define ZMESH_CMDU_1905_ACK                0x8000U
#define ZMESH_CMDU_AP_CAP_QUERY            0x8001U /* FG-ZMA-01: WFA Table 4 = 0x8001 */
#define ZMESH_CMDU_AP_CAP_REPORT           0x8002U /* FG-ZMA-01: WFA Table 4 = 0x8002 */
#define ZMESH_CMDU_MAP_POLICY_CFG_REQ      0x8003U /* FG-ZMA-01: WFA Table 4 = 0x8003 */
#define ZMESH_CMDU_CHAN_PREF_QUERY         0x8004U
#define ZMESH_CMDU_CHAN_PREF_REPORT        0x8005U
#define ZMESH_CMDU_CHAN_SEL_REQ            0x8006U
#define ZMESH_CMDU_CHANNEL_SEL_REQ         ZMESH_CMDU_CHAN_SEL_REQ
#define ZMESH_CMDU_CHAN_SEL_RESP           0x8007U
#define ZMESH_CMDU_CHANNEL_SEL_RESP        ZMESH_CMDU_CHAN_SEL_RESP
#define ZMESH_CMDU_OPER_CHAN_REPORT        0x8008U
#define ZMESH_CMDU_CLIENT_CAP_QUERY        0x8009U
#define ZMESH_CMDU_CLIENT_CAP_REPORT       0x800AU
#define ZMESH_CMDU_AP_METRICS_QUERY        0x800BU
#define ZMESH_CMDU_AP_METRICS_RESP         0x800CU
#define ZMESH_CMDU_ASSOC_STA_METRICS_Q     0x800DU
#define ZMESH_CMDU_ASSOC_STA_METRICS_R     0x800EU
#define ZMESH_CMDU_UNASSOC_STA_METRICS_Q   0x800FU
#define ZMESH_CMDU_UNASSOC_STA_METRICS_R   0x8010U
#define ZMESH_CMDU_BEACON_METRICS_QUERY    0x8011U
#define ZMESH_CMDU_BEACON_METRICS_RESP     0x8012U
#define ZMESH_CMDU_COMBINED_INFRA_METRICS  0x8013U
#define ZMESH_CMDU_CLIENT_STEER_REQ        0x8014U
#define ZMESH_CMDU_CLIENT_STEER_BTM        0x8015U
#define ZMESH_CMDU_CLIENT_ASSOC_CTRL       0x8016U
#define ZMESH_CMDU_STEERING_COMPLETED      0x8017U
#define ZMESH_CMDU_HIGHER_LAYER_DATA       0x8018U
#define ZMESH_CMDU_BH_STEERING_REQ         0x8019U
#define ZMESH_CMDU_BH_STEERING_RESP        0x801AU
#define ZMESH_CMDU_CLIENT_DISASSOC_STATS   0x8022U
#define ZMESH_CMDU_CHANNEL_SCAN_REQ        0x8025U
#define ZMESH_CMDU_CHANNEL_SCAN_RPT        0x8026U
#define ZMESH_CMDU_FAILED_CONNECTION       0x8033U

/* IEEE 1905.1 & WFA Multi-AP R1/R2/R3 Standard TLV Types */
#define ZMESH_TLV_EOM                      0x00U
#define ZMESH_TLV_AL_MAC                   0x01U
#define ZMESH_TLV_MAC_ADDR                 0x02U
#define ZMESH_TLV_DEVICE_INFO              0x03U
#define ZMESH_TLV_DEVICE_BRIDGING_CAP      0x04U
#define ZMESH_TLV_1905_NEIGHBOR            0x07U
#define ZMESH_TLV_LINK_METRIC_QUERY        0x08U
#define ZMESH_TLV_TX_LINK_METRIC           0x09U
#define ZMESH_TLV_RX_LINK_METRIC           0x0AU
#define ZMESH_TLV_VENDOR_SPECIFIC          0x0BU
#define ZMESH_TLV_LINK_METRIC_RESULT       0x0CU
#define ZMESH_TLV_SEARCHED_ROLE            0x0DU
#define ZMESH_TLV_AUTOCFG_FREQ_BAND        0x0EU
#define ZMESH_TLV_SUPPORTED_ROLE           0x0FU
#define ZMESH_TLV_SUPPORTED_FREQ_BAND      0x10U
#define ZMESH_TLV_WSC                      0x11U
#define ZMESH_TLV_DEVICE_ID                0x15U

#define ZMESH_TLV_SUPPORTED_SERVICE        0x80U
#define ZMESH_TLV_SEARCHED_SERVICE         0x81U
#define ZMESH_TLV_AP_RADIO_ID              0x82U
#define ZMESH_TLV_AP_OPER_BSS              0x83U
#define ZMESH_TLV_ASSOC_CLIENTS            0x84U
#define ZMESH_TLV_AP_RADIO_BASIC_CAPS      0x85U
#define ZMESH_TLV_STEERING_POLICY          0x89U
#define ZMESH_TLV_METRIC_RPT_POLICY        0x8AU
#define ZMESH_TLV_CHAN_PREF                0x8BU
#define ZMESH_TLV_CHANNEL_PREFERENCE       ZMESH_TLV_CHAN_PREF
#define ZMESH_TLV_RADIO_OP_RESTRICTION     0x8CU
#define ZMESH_TLV_TX_POWER_LIMIT           0x8DU
#define ZMESH_TLV_TRANSMIT_POWER_LIMIT     ZMESH_TLV_TX_POWER_LIMIT
#define ZMESH_TLV_CHAN_SEL_RESP            0x8EU
#define ZMESH_TLV_CHANNEL_SEL_RESP         ZMESH_TLV_CHAN_SEL_RESP
#define ZMESH_TLV_OPER_CHAN_REPORT         0x8FU
#define ZMESH_TLV_CLIENT_INFO              0x90U
#define ZMESH_TLV_CLIENT_CAP_REPORT        0x91U
#define ZMESH_TLV_CLIENT_ASSOC_EVENT       0x92U
#define ZMESH_TLV_AP_METRIC_QUERY          0x93U
#define ZMESH_TLV_AP_METRICS               0x94U
#define ZMESH_TLV_STA_MAC_ADDR             0x95U
#define ZMESH_TLV_ASSOC_STA_LINK_METRIC    0x96U
#define ZMESH_TLV_UNASSOC_STA_METRIC_Q     0x97U
#define ZMESH_TLV_UNASSOC_STA_METRIC_R     0x98U
#define ZMESH_TLV_BEACON_METRICS_QUERY     0x99U
#define ZMESH_TLV_BEACON_METRICS_RESP      0x9AU
#define ZMESH_TLV_STEERING_REQ             0x9BU
#define ZMESH_TLV_STEERING_BTM_RPT         0x9CU /* FG-ZMA-02: WFA Table 5 = 0x9C */
#define ZMESH_TLV_STEERING_BTM_RPT_CANON   0x9CU
#define ZMESH_TLV_CLIENT_ASSOC_CTRL        0x9DU
#define ZMESH_TLV_BH_STEERING_REQ          0x9EU /* FG-ZMA-02: WFA Table 5 = 0x9E */
#define ZMESH_TLV_LEGACY_BTM_RPT           0x9EU /* Backward-compat RX fallback for pre-v2 agents */
#define ZMESH_TLV_BH_STEERING_RESP         0x9FU
#define ZMESH_TLV_AP_CAP                   0xA1U
#define ZMESH_TLV_ASSOC_STA_TRAFFIC_STATS  0xA2U
#define ZMESH_TLV_ERROR_CODE               0xA3U
#define ZMESH_TLV_MULTIAP_PROFILE          0xB3U
#define ZMESH_TLV_PROFILE2_AP_CAP          0xB4U
#define ZMESH_TLV_DEFAULT_8021Q_SETTINGS   0xB5U /* FG-AC-02: Mandatory pair with 0xB6 */
#define ZMESH_TLV_TRAFFIC_SEP_POLICY       0xB6U /* FG-AC-02: SSID -> 802.1Q VID */
#define ZMESH_TLV_PROFILE2_ERR_CODE        0xBCU
#define ZMESH_TLV_PROFILE2_RADIO_METRIC    0xC6U
#define ZMESH_TLV_EXT_ASSOC_STA_METRIC     0xC8U

/* IEEE 1905.1 Roles & Multi-AP Services */
#define ZMESH_1905_ROLE_REGISTRAR          0x00U
#define ZMESH_1905_BAND_24G                0x00U
#define ZMESH_1905_BAND_5G                 0x01U
#define ZMESH_1905_BAND_6G                 0x04U
#define ZMESH_MAP_SVC_CONTROLLER           0x00U
#define ZMESH_MAP_SVC_AGENT                0x01U
#define ZMESH_MAP_PROFILE_R2               0x02U

/* ZMesh-Ext v1 / v1.2 / v3.1 (IEEE 802 LAA OUI 02:5A:4D) */
#define ZMESH_EXT_OUI_0                    0x02U
#define ZMESH_EXT_OUI_1                    0x5AU
#define ZMESH_EXT_OUI_2                    0x4DU
#define ZMESH_EXT_MAGIC                    0x5AU
#define ZMESH_EXT_VERSION                  0x01U
#define ZMESH_EXT_HDR_LEN                  7U  /* OUI(3) + Magic(1) + Ver(1) + SubType(1) + Flags(1) */

#define ZMESH_EXT_FLAG_ACK_REQ             0x01U
#define ZMESH_EXT_FLAG_SIGNED              0x02U
#define ZMESH_EXT_FLAG_UDP_ENCAP           0x04U

/* Collision-free unified ZMesh-Ext Subtype Ordinals (0x01..0x1F):
 *   0x01..0x13: published open-source ZMesh-Ext v1 subtypes (wire-frozen)
 *   0x14..0x17: v3.1 Enterprise AC subtypes
 *   0x18..0x1F: PR #543 radio state & v2.0 takeover subtypes
 */
typedef enum {
	ZMESH_EXT_SUB_CAPS            = 0x01,
	ZMESH_EXT_SUB_INTENT_DELTA    = 0x02,
	ZMESH_EXT_SUB_2PC_CTRL        = 0x03,
	ZMESH_EXT_SUB_ROAM_STEER      = 0x04,
	ZMESH_EXT_SUB_TELEMETRY       = 0x05,
	ZMESH_EXT_SUB_AUTH_MAC        = 0x06,
	ZMESH_EXT_SUB_PORT_STATE      = 0x07,
	ZMESH_EXT_SUB_SERIAL          = 0x08,
	ZMESH_EXT_SUB_ROAM_FLUSH      = 0x09,
	ZMESH_EXT_SUB_NEIGHBOR_LIST   = 0x0A,
	ZMESH_EXT_SUB_FT_CONFIG       = 0x0B,
	ZMESH_EXT_SUB_RADIO_CFG       = 0x0C, /* OS v1.1: direct radio cfg TLV */
	ZMESH_EXT_SUB_WSC_REJECT      = 0x0D, /* OS v1.1: WSC M2 reject observability */
	ZMESH_EXT_SUB_LED_CTRL        = 0x0E, /* OS v1.1: LED on/off/locate (0=off,1=on,2=locate) */
	ZMESH_EXT_SUB_NODE_REBOOT     = 0x0F, /* OS v1.1: remote node reboot */
	ZMESH_EXT_SUB_FW_UPGRADE      = 0x10, /* OS v1.1: remote HTTP firmware upgrade */
	ZMESH_EXT_SUB_FW_STATUS       = 0x11, /* OS v1.1: remote firmware upgrade status */
	ZMESH_EXT_SUB_BEACON_REQ      = 0x12, /* OS v1.1: 802.11k Beacon Request */
	ZMESH_EXT_SUB_BEACON_REP      = 0x13, /* OS v1.1: 802.11k Beacon Report */
	ZMESH_EXT_SUB_AC_VAP_PLAN     = 0x14, /* v3.1 Enterprise AC: multi-SSID 802.1Q VAP plan */
	ZMESH_EXT_SUB_AC_PORT_VLAN    = 0x15, /* v3.1 Enterprise AC: uplink-guarded port VLAN */
	ZMESH_EXT_SUB_AC_QOS_LIMIT    = 0x16, /* v3.1 Enterprise AC: per-node/per-VAP rate limit */
	ZMESH_EXT_SUB_AC_WIDS_RPT     = 0x17, /* v3.1 Enterprise AC: passive WIDS rogue report */
	ZMESH_EXT_SUB_RADIO_STATE     = 0x18, /* PR #543: live radio state & capabilities */
	ZMESH_EXT_SUB_NODE_CTRL       = 0x19, /* v2.0 takeover: LED/locate/reboot/sys/adopt/unbind */
	ZMESH_EXT_SUB_RADIO_CTRL      = 0x1A, /* v2.0 takeover: tx_id radio ctrl */
	ZMESH_EXT_SUB_STA_CTRL        = 0x1B, /* v2.0 takeover: kick/block/unblock */
	ZMESH_EXT_SUB_BSTA_CFG        = 0x1C, /* v2.0 takeover: bSTA 4-addr/MWDS setup */
	ZMESH_EXT_SUB_NODE_TELEM      = 0x1D, /* v2.0 takeover: CPU permille / RAM / temp mC */
	ZMESH_EXT_SUB_PAIR_TOKEN      = 0x1E, /* v2.0 takeover: pairing handshake token */
	ZMESH_EXT_SUB_LED_CTRL_V2     = 0x1F  /* v2.0 takeover: structured LED ctrl (1=on,2=off,3=loc) */
} zmesh_ext_subtype_t;

#define ZMESH_EXT_SUB_AC_WIDS_REPORT  ZMESH_EXT_SUB_AC_WIDS_RPT

/* Collision-free unified ZMesh-Ext Capability Bitmap (bits 0..25):
 *   bits  0..15: published open-source ZMesh-Ext v1 caps (wire-frozen)
 *   bits 16..25: PR #523/#543/#571, v2.0 takeover & v3.1 Enterprise AC caps
 */
#define ZMESH_EXT_CAP_EASYMESH_R2          (1U << 0)
#define ZMESH_EXT_CAP_WSC_M1M2             (1U << 1)
#define ZMESH_EXT_CAP_IR_DELTA             (1U << 2)
#define ZMESH_EXT_CAP_2PC_ROLLBACK         (1U << 3)
#define ZMESH_EXT_CAP_ROAM_STEER           (1U << 4)
#define ZMESH_EXT_CAP_MULTI_SSID_VLAN      (1U << 5)
#define ZMESH_EXT_CAP_UDP_FALLBACK         (1U << 6)
#define ZMESH_EXT_CAP_CONTROLLER_READY     (1U << 7)
#define ZMESH_EXT_CAP_WSC_PER_BAND         (1U << 8)
#define ZMESH_EXT_CAP_LED                  (1U << 9)  /* OS v1.1: LED on/off */
#define ZMESH_EXT_CAP_LOCATE               (1U << 10) /* OS v1.1: LED locate blink */
#define ZMESH_EXT_CAP_REBOOT               (1U << 11) /* OS v1.1: remote reboot */
#define ZMESH_EXT_CAP_FW_UPGRADE           (1U << 12) /* OS v1.1: remote firmware upgrade */
#define ZMESH_EXT_CAP_LED_STATE_VALID      (1U << 13) /* OS v1.1: LED state valid in CAPS */
#define ZMESH_EXT_CAP_LED_STATE_ON         (1U << 14) /* OS v1.1: panel LEDs currently ON */
#define ZMESH_EXT_CAP_BEACON_REPORT        (1U << 15) /* OS v1.1: 802.11k Beacon Report */
#define ZMESH_EXT_CAP_BACKHAUL             (1U << 16) /* PR #523: wireless backhaul */
#define ZMESH_EXT_CAP_RADIO_CFG            (1U << 17) /* PR #543: WSC M2 radio settings */
#define ZMESH_EXT_CAP_ACL                  (1U << 18) /* PR #571: WSC M2 MAC ACL */
#define ZMESH_EXT_CAP_NODE_TAKEOVER        (1U << 19) /* v2.0 takeover (WAN adopt/LED/node ctrl) */
#define ZMESH_EXT_CAP_MIWIFI_BACKEND       (1U << 20) /* v2.0 Xiaomi MiWiFi QCA+MTK */
#define ZMESH_EXT_CAP_BSTA_4ADDR           (1U << 21) /* v2.0 4-Addr WDS bSTA */
#define ZMESH_EXT_CAP_AC_VAP_VLAN          (1U << 22) /* v3.1 802.1Q multi-VAP Trunk */
#define ZMESH_EXT_CAP_AC_PORT_VLAN         (1U << 23) /* v3.1 switch port VLAN */
#define ZMESH_EXT_CAP_AC_RATELIMIT         (1U << 24) /* v3.1 L2 VAP/node rate limit */
#define ZMESH_EXT_CAP_AC_WIDS              (1U << 25) /* v3.1 passive WIDS scan report */

/* Symbolic capability aliases for backend feature wiring */
#define ZMESH_EXT_CAP_WAN_ADOPT            ZMESH_EXT_CAP_NODE_TAKEOVER
#define ZMESH_EXT_CAP_LED_CTRL             ZMESH_EXT_CAP_NODE_TAKEOVER
#define ZMESH_EXT_CAP_NODE_CTRL            ZMESH_EXT_CAP_NODE_TAKEOVER
#define ZMESH_EXT_CAP_BSTA_CFG             ZMESH_EXT_CAP_BSTA_4ADDR
#define ZMESH_EXT_CAP_8021Q_VAP            ZMESH_EXT_CAP_AC_VAP_VLAN
#define ZMESH_EXT_CAP_PORT_VLAN            ZMESH_EXT_CAP_AC_PORT_VLAN
#define ZMESH_EXT_CAP_QOS_RATELIMIT        ZMESH_EXT_CAP_AC_RATELIMIT
#define ZMESH_EXT_CAP_WIDS_SCAN            ZMESH_EXT_CAP_AC_WIDS

typedef enum {
	ZMESH_2PC_PREPARE  = 1,
	ZMESH_2PC_ACK      = 2,
	ZMESH_2PC_COMMIT   = 3,
	ZMESH_2PC_ROLLBACK = 4,
	ZMESH_2PC_NACK     = 5
} zmesh_2pc_phase_t;

typedef enum {
	ZMESH_PROTO_MODE_EASYMESH_STD = 0,
	ZMESH_PROTO_MODE_ZMESH_EXT    = 1
} zmesh_proto_mode_t;

/* UDP Fallback encapsulation header ("ZM19" + ver + flags + len + al_mac = 14 bytes) */
#define ZMESH_UDP_ENCAP_HDR_LEN            14U

/* Node-level control sub-commands for ZMESH_EXT_SUB_NODE_CTRL (0x0D) */
typedef enum {
	ZMESH_NODE_CMD_LED_ON         = 1,
	ZMESH_NODE_CMD_LED_OFF        = 2,
	ZMESH_NODE_CMD_LOCATE         = 3,
	ZMESH_NODE_CMD_REBOOT         = 4,
	ZMESH_NODE_CMD_SYS_SYNC       = 5,
	ZMESH_NODE_CMD_UNBIND_RESTORE = 6,
	ZMESH_NODE_CMD_ADOPT_WAN      = 7
} zmesh_node_cmd_t;

/* STA control sub-commands for ZMESH_EXT_SUB_STA_CTRL (0x0F) */
typedef enum {
	ZMESH_STA_CMD_KICK            = 1,
	ZMESH_STA_CMD_BLOCK           = 2,
	ZMESH_STA_CMD_UNBLOCK         = 3
} zmesh_sta_cmd_t;

/* Direct radio cfg mask bits for ZMESH_EXT_SUB_RADIO_CFG (0x0C, OS v1.1) */
#define ZMESH_EXT_RCFG_HAS_CHANNEL         0x01U
#define ZMESH_EXT_RCFG_HAS_HTMODE          0x02U
#define ZMESH_EXT_RCFG_HAS_POWER           0x04U
#define ZMESH_EXT_RCFG_HAS_DISABLED        0x08U
#define ZMESH_RCFG_HAS_CHANNEL             ZMESH_EXT_RCFG_HAS_CHANNEL
#define ZMESH_RCFG_HAS_HTMODE              ZMESH_EXT_RCFG_HAS_HTMODE
#define ZMESH_RCFG_HAS_POWER               ZMESH_EXT_RCFG_HAS_POWER
#define ZMESH_RCFG_HAS_DISABLED            ZMESH_EXT_RCFG_HAS_DISABLED

struct zmesh_ext_radio_cfg_msg {
	uint8_t  band_bit;    /* 0=2.4G, 1=5G, 2=6G */
	uint8_t  mask;        /* ZMESH_RCFG_HAS_* */
	uint8_t  channel;     /* 0=auto -> agent removes the channel option */
	uint8_t  htmode_len;  /* 0..15; 0 with HAS_HTMODE, or "auto" -> remove */
	char     htmode[16];
	uint8_t  power_dbm;   /* valid when mask & HAS_POWER: 1..30 dBm, 0=auto */
	uint8_t  disabled;    /* valid when mask & HAS_DISABLED: 1=radio off, 0=on */
};

/* v2.0 takeover radio ctrl for ZMESH_EXT_SUB_RADIO_CTRL (0x1A) */
struct zmesh_ext_radio_ctrl_msg {
	uint32_t tx_id;
	uint8_t  band;          /* 0=2.4G, 1=5G, 2=6G */
	uint8_t  subband;       /* 0=low/default, 1=5GH */
	uint8_t  set_mask;      /* ZMESH_SET_* */
	uint8_t  channel;       /* 0=auto */
	int8_t   txpower_dbm;   /* 0=auto or 1..30 */
	bool     disabled;
	char     htmode[16];    /* "auto", "HE20", "HE40", "HE80", "HE160", "EHT160" */
};

struct zmesh_ext_bsta_cfg_msg {
	uint32_t tx_id;
	bool     enable;
	uint8_t  band;
	uint8_t  channel;
	uint8_t  akm_mask;
	uint8_t  target_bssid[6];
	char     ssid[33];
	char     passphrase[65];
};

struct zmesh_ext_led_ctrl_msg {
	uint8_t  mode;          /* ZMESH_NODE_CMD_LED_ON / LED_OFF / LOCATE */
	uint16_t duration_sec;
};

struct zmesh_ext_node_ctrl_msg {
	uint32_t tx_id;
	uint8_t  cmd;           /* zmesh_node_cmd_t */
	uint16_t deadman_sec;   /* 2PC rollback timeout or LOCATE blink duration */
	char     arg1[96];      /* hostname or WAN ifname */
	char     arg2[65];      /* timezone or secondary argument */
};

struct zmesh_ext_sta_ctrl_msg {
	uint8_t  cmd;           /* zmesh_sta_cmd_t */
	uint8_t  sta_mac[6];
	uint16_t ban_sec;
	uint16_t reason_code;
};

struct zmesh_ext_node_telem_msg {
	uint16_t cpu_load_permille; /* 0..1000 (0.0%..100.0%, zero float!) */
	uint32_t mem_total_kb;
	uint32_t mem_avail_kb;
	int32_t  temp_mc;           /* milli-Celsius, e.g. 52000 = 52.0C, -1 = N/A */
	uint32_t uptime_sec;
	int8_t   led_state;         /* -1=unknown, 0=off, 1=on, 2=locate */
	bool     wan_bridged;
	bool     bsta_connected;
	int8_t   bsta_rssi_dbm;
	uint8_t  backhaul_tier;     /* zmesh_backhaul_tier_t */
	uint16_t backhaul_mbps;
	uint16_t caps_mask;         /* ZMESH_CAP_* */
	char     fw_ver[32];
	char     hw_ver[24];
	char     mgmt_ipv4[16];
	char     platform[24];      /* "openwrt", "zwrt", "qwrt", "miwifi-qca", "miwifi-mtk" */
};

/* ZMesh-AC v3.1 Wire Payloads (0x14 .. 0x17) */
#define ZMESH_WIRE_MAX_AC_VAPS             8U
#define ZMESH_WIRE_MAX_AC_PORTS            12U
#define ZMESH_WIRE_MAX_WIDS_ITEMS          8U

/* VAP wire flags in zmesh_wire_ac_vap.vap_flags */
#define ZMESH_VAP_F_HIDDEN                 (1U << 0)
#define ZMESH_VAP_F_L2_ISOLATE             (1U << 1)
#define ZMESH_VAP_F_11K                    (1U << 2)
#define ZMESH_VAP_F_11V                    (1U << 3)
#define ZMESH_VAP_F_11R                    (1U << 4)

struct zmesh_wire_ac_vap {
	uint8_t  slot_idx;
	uint8_t  band_mask;     /* bit0=2G, bit1=5G, bit2=5GH, bit3=6G */
	uint8_t  akm_mask;      /* ZMESH_AKM_* */
	uint8_t  vap_flags;     /* ZMESH_VAP_F_* */
	uint16_t vlan_id;       /* 0 = untagged mgmt LAN, 2..4094 = 802.1Q Tagged VID */
	uint16_t mdid;          /* FG-AC-04: per-(profile,vlan) orthogonal MDID */
	uint8_t  max_sta;
	uint32_t rate_ul_kbps;
	uint32_t rate_dl_kbps;
	char     ssid[33];
	char     passphrase[65];
};

struct zmesh_ext_ac_vap_plan_msg {
	uint32_t                 tx_id;
	uint32_t                 cfg_rev;
	uint16_t                 primary_vid;
	uint8_t                  vap_count;
	struct zmesh_wire_ac_vap vaps[ZMESH_WIRE_MAX_AC_VAPS];
};

struct zmesh_wire_ac_port_vlan {
	uint8_t  port_slot;
	uint8_t  mode;          /* 0=default, 1=access(untagged), 2=trunk(pvid+tagged) */
	uint16_t pvid;
	uint8_t  poe_admin;     /* 0=unchanged, 1=enable, 2=disable */
	uint8_t  tagged_count;
	uint16_t tagged_vids[8];
	char     ifname[16];
};

struct zmesh_ext_ac_port_vlan_msg {
	uint32_t                       tx_id;
	uint16_t                       mgmt_vid;
	uint8_t                        port_count;
	struct zmesh_wire_ac_port_vlan ports[ZMESH_WIRE_MAX_AC_PORTS];
};

/* QoS scope: 0 = whole node, 1 = per VAP slot, 2 = per STA MAC */
struct zmesh_ext_ac_qos_limit_msg {
	uint32_t tx_id;
	uint8_t  scope;
	uint8_t  vap_slot;
	uint8_t  sta_mac[6];
	uint32_t ul_kbps;
	uint32_t dl_kbps;
};

struct zmesh_wire_wids_item {
	uint8_t bssid[6];
	uint8_t channel;
	int8_t  rssi_dbm;
	uint8_t kind;           /* 0=observation, 1=spoof_ssid */
	char    ssid[33];
};

struct zmesh_ext_ac_wids_report_msg {
	uint8_t                     item_count;
	struct zmesh_wire_wids_item items[ZMESH_WIRE_MAX_WIDS_ITEMS];
};

/* WFA Multi-AP R2 §17.2.49-50 Traffic Separation Policy item (TLV 0xB5 + 0xB6) */
#define ZMESH_WIRE_MAX_TSEP_SSIDS          8U

struct zmesh_1905_tsep_ssid {
	char     ssid[33];
	uint16_t vlan_id; /* 0 = primary_vid, 2..4094 = 802.1Q VID */
};

/* Compile-time WFA, ZMesh-Ext v1.2 & ZMesh-AC v3.1 Wire Invariant Locks */
_Static_assert(ZMESH_CMDU_AP_CAP_QUERY == 0x8001U,
	       "FG-ZMA-01: WFA AP Capability Query must be 0x8001");
_Static_assert(ZMESH_CMDU_AP_CAP_REPORT == 0x8002U,
	       "FG-ZMA-01: WFA AP Capability Report must be 0x8002");
_Static_assert(ZMESH_CMDU_MAP_POLICY_CFG_REQ == 0x8003U,
	       "FG-ZMA-01: WFA Multi-AP Policy Config Request must be 0x8003");
_Static_assert(ZMESH_TLV_STEERING_BTM_RPT == 0x9CU,
	       "FG-ZMA-02: WFA Steering BTM Report TLV must be 0x9C");
_Static_assert(ZMESH_TLV_BH_STEERING_REQ == 0x9EU,
	       "FG-ZMA-02: WFA Backhaul Steering Request TLV must be 0x9E");
_Static_assert(ZMESH_TLV_DEFAULT_8021Q_SETTINGS == 0xB5U &&
	       ZMESH_TLV_TRAFFIC_SEP_POLICY == 0xB6U,
	       "FG-AC-02: WFA R2 Traffic Separation TLVs must be paired 0xB5 + 0xB6");
_Static_assert(ZMESH_EXT_OUI_0 == 0x02U && ZMESH_EXT_OUI_1 == 0x5AU && ZMESH_EXT_OUI_2 == 0x4DU,
	       "FG-ZMA-25: ZMesh-Ext OUI must remain 02:5A:4D");
_Static_assert(ZMESH_EXT_SUB_RADIO_CFG == 0x0C && ZMESH_EXT_SUB_BEACON_REP == 0x13,
	       "OS v1.1 published subtypes must remain 0x0C..0x13");
_Static_assert(ZMESH_EXT_SUB_AC_VAP_PLAN == 0x14 && ZMESH_EXT_SUB_AC_WIDS_RPT == 0x17,
	       "FG-AC-21: v3.1 Enterprise AC subtypes must occupy 0x14..0x17");
_Static_assert(ZMESH_EXT_SUB_RADIO_STATE == 0x18 && ZMESH_EXT_SUB_LED_CTRL_V2 == 0x1F,
	       "PR #543 & v2.0 takeover subtypes must occupy 0x18..0x1F");
_Static_assert(ZMESH_EXT_CAP_LED == (1U << 9) &&
	       ZMESH_EXT_CAP_BEACON_REPORT == (1U << 15),
	       "OS v1.1 published caps must remain bits 9..15");
_Static_assert(ZMESH_EXT_CAP_BACKHAUL == (1U << 16) &&
	       ZMESH_EXT_CAP_RADIO_CFG == (1U << 17) &&
	       ZMESH_EXT_CAP_ACL == (1U << 18),
	       "PR #523/#543/#571 caps must occupy bits 16..18");
_Static_assert(ZMESH_EXT_CAP_NODE_TAKEOVER == (1U << 19) &&
	       ZMESH_EXT_CAP_MIWIFI_BACKEND == (1U << 20) &&
	       ZMESH_EXT_CAP_BSTA_4ADDR == (1U << 21),
	       "v2.0 takeover caps must occupy bits 19..21");
_Static_assert(ZMESH_EXT_CAP_AC_VAP_VLAN == (1U << 22) &&
	       ZMESH_EXT_CAP_AC_WIDS == (1U << 25),
	       "v3.1 Enterprise AC caps must occupy bits 22..25");

#ifdef __cplusplus
}
#endif

#endif /* ZMESH_WIRE_DEFS_H */
