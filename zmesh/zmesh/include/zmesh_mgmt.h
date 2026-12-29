/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zmesh_mgmt.h — Heap-resident Declarative Enterprise AC Store & 6-Domain
 *                Device-Shadow State Definitions (FG-AC-01 .. FG-AC-22).
 *
 * Strictly POSIX C11, zero external libraries, zero floating-point types,
 * heap double-buffered (`active` + `staging`) keeping stack frames <= 768 B.
 */
#ifndef ZMESH_MGMT_H
#define ZMESH_MGMT_H

#include "zmesh_ir.h"
#include "zmesh_json.h"
#include "zmesh_mod_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZMESH_AC_MAX_PROFILES      8U
#define ZMESH_AC_MAX_GROUPS        8U
#define ZMESH_AC_MAX_NODES         ZMESH_MAX_NODES
#define ZMESH_AC_MAX_PORT_VLANS    ZMESH_MAX_PORTS
#define ZMESH_AC_MAX_TRUNK_VIDS    4U
#define ZMESH_AC_MAX_WIDS_ALERTS   32U

/* Band bitmask for wlan_profile.band_mask */
#define ZMESH_BAND_MASK_2G         (1U << 0)
#define ZMESH_BAND_MASK_5G         (1U << 1)
#define ZMESH_BAND_MASK_5GH        (1U << 2)
#define ZMESH_BAND_MASK_6G         (1U << 3)
#define ZMESH_BAND_MASK_ALL        0x0FU

/* 802.11r mode in wlan_profile.roam_11r_mode (shared with zmeshd_main.c) */
#ifndef ZMESH_11R_MODE_T_DEFINED
#define ZMESH_11R_MODE_T_DEFINED
typedef enum {
	ZMESH_11R_OFF  = 0,
	ZMESH_11R_ON   = 1,
	ZMESH_11R_AUTO = 2
} zmesh_11r_mode_t;
#endif

struct zmesh_wlan_profile {
	char     id[24];
	bool     enabled;
	char     ssid[33];
	char     passphrase[65];
	uint8_t  akm_mask;            /* ZMESH_AKM_* */
	uint16_t vlan_id;             /* 0 = untagged mgmt LAN, 2..4094 = 802.1Q Tagged VID */
	uint8_t  band_mask;           /* ZMESH_BAND_MASK_* */
	bool     hidden;
	bool     l2_isolate;
	bool     roam_11k;
	bool     roam_11v;
	uint8_t  roam_11r_mode;       /* ZMESH_11R_* */
	uint16_t derived_mdid;        /* FG-AC-04: orthogonal per-(profile,vlan) MDID */
	uint32_t up_limit_kbps;
	uint32_t down_limit_kbps;
	bool     auto_subnet;
	char     subnet_cidr[24];     /* Optional e.g. "192.168.120.1/24" */
	bool     legacy_l2_ok;        /* Explicit opt-in for non-VLAN legacy OEM L2 isolate */
	uint8_t  bss_kind;            /* ZMESH_HOST_BSS_PRIMARY / GUEST / IOT */
};

struct zmesh_ap_group {
	char     id[24];
	char     name[48];
	uint8_t  profile_indices[ZMESH_AC_MAX_PROFILES];
	uint8_t  profile_count;
	bool     balance_enable;      /* FG-AC-11: neighbor-guarded soft BTM balance */
	uint16_t soft_max_sta;        /* Default 32 */
	uint8_t  chan_util_limit;     /* Default 75 (%) */
};

typedef enum {
	ZMESH_PVLAN_MODE_DEFAULT = 0, /* untouched / follow bridge default */
	ZMESH_PVLAN_MODE_ACCESS  = 1, /* single untagged PVID */
	ZMESH_PVLAN_MODE_TRUNK   = 2  /* untagged native PVID + tagged trunk_vids[] */
} zmesh_pvlan_mode_t;

struct zmesh_port_vlan_cfg {
	char               port_name[16];
	zmesh_pvlan_mode_t mode;
	uint16_t           pvid;      /* 1..4094 */
	uint8_t            tagged_count;
	uint16_t           tagged_vids[ZMESH_AC_MAX_TRUNK_VIDS];
};

struct zmesh_node_desired {
	bool                       configured;
	uint8_t                    al_mac[6];
	char                       alias[48];
	char                       group_id[24];
	uint32_t                   up_limit_kbps;
	uint32_t                   down_limit_kbps;
	uint8_t                    rcfg_count;
	struct zmesh_radio_cfg_ir  rcfg[ZMESH_MAX_RADIO_CFG];
	uint8_t                    pvlan_count;
	struct zmesh_port_vlan_cfg pvlans[ZMESH_AC_MAX_PORT_VLANS];
	char                       poe_pse_target[24]; /* "" = none, "local" or PSE MAC */
	uint8_t                    poe_port_idx;       /* 1..24, 0 = unbound */
	bool                       poe_watchdog_en;
};

struct zmesh_ac_guard {
	uint8_t  acl_mode;            /* ZMESH_HOST_ACL_OFF / ALLOW / DENY */
	uint16_t acl_count;
	uint8_t  acl_macs[ZMESH_HOST_ACL_MAX][6];
	bool     wids_passive_enable; /* FG-AC-13: strictly passive, 0 active deauth */
	uint8_t  poe_watchdog_max_resets_24h;
};

/* Six independent reconciliation domains per node (FG-AC-10 anti-oscillation) */
typedef enum {
	ZMESH_DOM_VAP_PLAN  = 0,
	ZMESH_DOM_RADIO_CFG = 1,
	ZMESH_DOM_PORT_VLAN = 2,
	ZMESH_DOM_QOS_LIMIT = 3,
	ZMESH_DOM_MAC_ACL   = 4,
	ZMESH_DOM_FT_11R    = 5,
	ZMESH_DOM_COUNT     = 6
} zmesh_reconcile_dom_t;

typedef enum {
	ZMESH_SYNC_IDLE     = 0,
	ZMESH_SYNC_PENDING  = 1,
	ZMESH_SYNC_INFLIGHT = 2,
	ZMESH_SYNC_APPLIED  = 3,
	ZMESH_SYNC_CLAMPED  = 4, /* Applied, physical value clamped by DFS/EEPROM */
	ZMESH_SYNC_DEGRADED = 5, /* Partially skipped due to node/backhaul caps_mask */
	ZMESH_SYNC_REJECTED = 6  /* Terminal config error until desired_hash changes */
} zmesh_sync_state_t;

struct zmesh_dom_shadow {
	uint32_t           desired_hash;
	uint32_t           pushed_hash;
	zmesh_sync_state_t state;
	uint8_t            retry_count;
	uint64_t           next_retry_ms;
	char               detail[40];
};

struct zmesh_node_shadow {
	uint8_t                 al_mac[6];
	bool                    used;
	bool                    was_online;
	uint64_t                offline_since_ms;
	struct zmesh_dom_shadow dom[ZMESH_DOM_COUNT];
	uint8_t                 poe_resets_24h;
	uint64_t                poe_window_start_ms;
	uint64_t                poe_last_reset_ms;
};

struct zmesh_wids_alert {
	bool     active;
	bool     acknowledged;
	uint8_t  rogue_bssid[6];
	uint8_t  detector_al[6];
	char     spoofed_ssid[33];
	uint8_t  channel;
	int8_t   rssi_dbm;
	uint8_t  consecutive_hits; /* >= 2 cycles required before active=true (FG-AC-13) */
	uint64_t first_seen_ms;
	uint64_t last_seen_ms;
};

struct zmesh_ac_store {
	char                       bridge[32];
	uint16_t                   mgmt_vlan;
	uint16_t                   base_mdid;
	char                       default_group[24];
	bool                       wifi5_compat;
	uint16_t                   beacon_int_ms;
	uint8_t                    global_bands_off; /* ZMESH_BAND_MASK_* */
	uint8_t                    profile_count;
	struct zmesh_wlan_profile  profiles[ZMESH_AC_MAX_PROFILES];
	uint8_t                    group_count;
	struct zmesh_ap_group      groups[ZMESH_AC_MAX_GROUPS];
	uint8_t                    node_cfg_count;
	struct zmesh_node_desired  node_cfgs[ZMESH_AC_MAX_NODES];
	struct zmesh_ac_guard      guard;
	uint32_t                   generation;
	uint64_t                   loaded_ms;
};

struct zmesh_mgmt_ctx {
	struct zmesh_ac_store     *active;
	struct zmesh_node_shadow   shadows[ZMESH_AC_MAX_NODES];
	struct zmesh_dom_shadow    local_dom[ZMESH_DOM_COUNT];
	struct zmesh_wids_alert    wids_alerts[ZMESH_AC_MAX_WIDS_ALERTS];
	uint32_t                   reload_count;
	char                       ac_json_path[160];
	char                       last_error[128];
};

/* Lifecycle & atomic double-buffered reload */
struct zmesh_mgmt_ctx *zmesh_mgmt_create(void);
void zmesh_mgmt_destroy(struct zmesh_mgmt_ctx *ctx);
zmesh_err_t zmesh_mgmt_reload_json(struct zmesh_mgmt_ctx *ctx,
				   const char *json_txt, size_t json_len);
zmesh_err_t zmesh_mgmt_reload_file(struct zmesh_mgmt_ctx *ctx, const char *path);

/* Orthogonal per-(profile_id, vlan_id) MDID & FT-SAE KH derivation (FG-AC-04) */
uint16_t zmesh_ac_derive_profile_mdid(uint16_t base_mdid, const char *profile_id,
				      uint16_t vlan_id, bool is_primary);
bool zmesh_ac_derive_profile_kh_key(const struct zmesh_wlan_profile *prof,
				    char out_hex33[33]);

/* Switch port VLAN spec parser ("lan2:untagged:20", "lan3:trunk:1,20") & uplink guard (FG-AC-05) */
zmesh_err_t zmesh_ac_parse_port_vlan_spec(const char *spec,
					  struct zmesh_port_vlan_cfg *out);
zmesh_err_t zmesh_ac_validate_node_port_vlans(const struct zmesh_node_ir *nd,
					      uint16_t mgmt_vid,
					      const struct zmesh_port_vlan_cfg *cfgs,
					      uint8_t cfg_cnt,
					      char *err_buf, size_t err_sz);

/* Store & shadow queries */
const struct zmesh_wlan_profile *zmesh_mgmt_find_profile(
	const struct zmesh_ac_store *ac, const char *id);
const struct zmesh_ap_group *zmesh_mgmt_find_group(
	const struct zmesh_ac_store *ac, const char *id);
const struct zmesh_ap_group *zmesh_mgmt_group_for_node(
	const struct zmesh_ac_store *ac, const uint8_t al_mac[6]);
const struct zmesh_node_desired *zmesh_mgmt_find_desired(
	const struct zmesh_ac_store *ac, const uint8_t al_mac[6]);
struct zmesh_node_shadow *zmesh_mgmt_get_shadow(
	struct zmesh_mgmt_ctx *ctx, const uint8_t al_mac[6], bool create);
void zmesh_mgmt_mark_node_reconnected(struct zmesh_mgmt_ctx *ctx,
				      const uint8_t al_mac[6]);

const char *zmesh_sync_state_name(zmesh_sync_state_t st);
const char *zmesh_dom_name(zmesh_reconcile_dom_t dom);
uint8_t zmesh_ac_parse_akm_str(const char *enc);
uint8_t zmesh_ac_parse_bands_str(const char *bands);

#ifdef __cplusplus
}
#endif

#endif /* ZMESH_MGMT_H */
