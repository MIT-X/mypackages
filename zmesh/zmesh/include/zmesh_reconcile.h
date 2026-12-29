/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zmesh_reconcile.h — Six-Domain Three-State Anti-Oscillation Device-Shadow
 *                     Reconciler for Enterprise AC v3.1 (FG-AC-01..10).
 *
 * Strictly POSIX C11, zero external libraries, zero floating-point types,
 * off-stack scratch buffers keeping AArch64 GCC 14.3.0 stack frames <= 640 B.
 */
#ifndef ZMESH_RECONCILE_H
#define ZMESH_RECONCILE_H

#include "zmesh_mgmt.h"

#ifdef __cplusplus
extern "C" {
#endif

struct zmeshd_state;

#define ZMESH_RECONCILE_BUDGET_PER_TICK 2U

struct zmesh_effective_vap {
	const struct zmesh_wlan_profile *prof;
	uint16_t                         vlan_id;
	uint16_t                         derived_mdid;
	bool                             l2_isolate;
	bool                             ft_11r_en;
	bool                             degraded;
};

struct zmesh_node_plan {
	const struct zmesh_ap_group      *group;
	const struct zmesh_node_desired  *desired;
	uint8_t                           vap_count;
	struct zmesh_effective_vap        vaps[ZMESH_AC_MAX_PROFILES];
	bool                              vap_degraded;
	char                              vap_degrade_reason[40];
	uint8_t                           rcfg_count;
	struct zmesh_radio_cfg_ir         rcfg[ZMESH_MAX_RADIO_CFG];
	uint8_t                           pvlan_count;
	struct zmesh_port_vlan_cfg        pvlans[ZMESH_AC_MAX_PORT_VLANS];
	bool                              pvlan_invalid;
	char                              pvlan_err[64];
	uint32_t                          node_up_kbps;
	uint32_t                          node_down_kbps;
	bool                              has_qos;
	uint8_t                           acl_mode;
	uint16_t                          acl_count;
	uint32_t                          hashes[ZMESH_DOM_COUNT];
};

/*
 * Check whether @nd + @ext_caps + active backhaul can carry 802.1Q Tagged VAPs
 * (`vlan_id >= 2`) transparently without leaking onto an untagged bridge
 * (FG-AC-01, FG-AC-02, FG-AC-03, FG-AC-06).
 */
bool zmesh_node_supports_tagged_vlan(const struct zmesh_node_ir *nd,
				     uint32_t ext_caps,
				     char *reason_out,
				     size_t reason_sz);

/*
 * Expand the 4-layer AC store (`wlan_profile` -> `ap_group` -> `ap_node` ->
 * `ac_guard`) against @nd's capabilities & backhaul into a deterministic
 * 6-domain Effective Node Plan and per-domain CRC32 `desired_hash` array.
 */
void zmesh_reconcile_build_node_plan(const struct zmeshd_state *st,
				     const struct zmesh_node_ir *nd,
				     uint32_t ext_caps,
				     struct zmesh_node_plan *plan);

/*
 * Emit `/var/run/zmesh/local_effective_plan.json` (in `st->run_dir`) for the
 * local controller's radios, bridge-vlans, and optional L3 isolated VLAN
 * subnets when local desired hashes change.
 */
bool zmesh_reconcile_write_local_plan(struct zmeshd_state *st,
				      char *path_out,
				      size_t path_sz);

/*
 * Periodic 500ms reconciliation tick:
 *  1. Reconciles local controller Effective Plan (`apply-local-ac` non-blocking).
 *  2. Matches newly online pre-provisioned `ap_node` entries (alias, group,
 *     radios, port VLANs, QoS) and converges up to 2 nodes/tick across the
 *     6 independent domains (`VAP_PLAN`, `RADIO_CFG`, `PORT_VLAN`, `QOS_LIMIT`,
 *     `MAC_ACL`, `FT_11R`).
 *  3. Detects hardware TxPower/DFS clamping (`ZMESH_SYNC_CLAMPED`) with
 *     strictly ZERO re-push oscillation (FG-AC-10).
 */
void zmesh_reconcile_tick(struct zmeshd_state *st, uint64_t now_ms);

/*
 * Force immediate re-push across all domains (or a single node when
 * @opt_al_mac is non-NULL), clearing `pushed_hash` & `REJECTED` latches.
 */
void zmesh_reconcile_force(struct zmeshd_state *st,
			   const uint8_t *opt_al_mac,
			   uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* ZMESH_RECONCILE_H */
