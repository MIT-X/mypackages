/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zmesh_rrm_wids.h — Enterprise AC v3.1 M4 Engine:
 *  1. Neighbor-Guarded Soft Load Balancing (FG-AC-09 / FG-AC-11, 0 hard kicks)
 *  2. 17x17 Conflict-Graph Static RRM Lite Channel Planner (FG-AC-11, wireless BH lock)
 *  3. Triple-Interlocked Pluggable PoE Watchdog (FG-AC-12)
 *  4. Strictly Passive WIDS Spoof-SSID Detector (FG-AC-13, 0 active deauth)
 *
 * Strictly POSIX C11, zero external libraries, zero floating-point math,
 * AArch64 GCC 14.3.0 -Os stack frames <= 1408 B.
 */
#ifndef ZMESH_RRM_WIDS_H
#define ZMESH_RRM_WIDS_H

#include "zmesh_1905.h"
#include "zmesh_mgmt.h"

#ifdef __cplusplus
extern "C" {
#endif

struct zmeshd_state;

#define ZMESH_RRM_MAX_PLAN_ITEMS     64U
#define ZMESH_LB_COOLDOWN_MS         300000ULL   /* 300s per-STA load-balance cooldown */
#define ZMESH_LB_MIN_NEIGHBOR_DBM    (-70)       /* FG-AC-09: neighbor must be >= -70 dBm */
#define ZMESH_POE_OFFLINE_TRIG_MS    180000ULL   /* 180s offline before PoE cycle */
#define ZMESH_POE_WINDOW_24H_MS      86400000ULL /* 24h rolling window */
#define ZMESH_WIDS_UNCONF_EXPIRE_MS  600000ULL   /* 10m expiry for 1-hit transient sighting */
#define ZMESH_WIDS_ACTIVE_EXPIRE_MS  86400000ULL /* 24h expiry for active alert */

struct zmesh_rrm_plan_item {
	uint8_t slot;            /* 0 = controller, 1..16 = nodes[0..15] */
	uint8_t al_mac[6];
	uint8_t band;            /* 0=2.4G, 1=5G, 2=6G */
	uint8_t subband;         /* 0=primary, 1=second 5G ("5gh") */
	uint8_t old_chan;
	uint8_t new_chan;
	bool    locked_backhaul;
	char    reason[24];
};

struct zmesh_rrm_plan {
	uint8_t                    count;
	uint8_t                    changed_count;
	struct zmesh_rrm_plan_item items[ZMESH_RRM_MAX_PLAN_ITEMS];
};

/* M4-T1: Neighbor-guarded Soft BTM load balancing (returns Soft BTMs dispatched) */
size_t zmesh_rrm_balance_tick(struct zmeshd_state *st, uint64_t now_ms);

/* M4-T2: 17x17 conflict-graph static channel planner & declarative store applier */
zmesh_err_t zmesh_rrm_compute_plan(const struct zmeshd_state *st,
				   bool allow_dfs,
				   struct zmesh_rrm_plan *out);
size_t zmesh_rrm_apply_plan(struct zmeshd_state *st,
			    const struct zmesh_rrm_plan *plan);

/* M4-T3: Pluggable PoE PSE port control & triple-interlocked dead-AP watchdog */
zmesh_err_t zmesh_poe_exec_port_action(struct zmeshd_state *st,
				       const char *pse_target,
				       uint8_t port_idx,
				       const char *action,
				       char *err_buf, size_t err_sz);
size_t zmesh_poe_watchdog_tick(struct zmeshd_state *st, uint64_t now_ms);

/* M4-T4: Passive WIDS spoof-SSID ingestion, cluster multi-VAP exemption & ack/sweep */
bool zmesh_wids_is_own_cluster_bssid(const struct zmeshd_state *st,
				     const uint8_t bssid[6]);
void zmesh_wids_ingest_report(struct zmeshd_state *st,
			      const uint8_t detector_al[6],
			      const struct zmesh_ext_ac_wids_report_msg *rpt,
			      uint64_t now_ms);
void zmesh_wids_on_report_cb(struct zmeshd_state *st,
			     const uint8_t node_al[6],
			     const struct zmesh_ext_ac_wids_report_msg *rpt);
bool zmesh_wids_ack(struct zmeshd_state *st, const uint8_t rogue_bssid[6]);
void zmesh_wids_sweep(struct zmeshd_state *st, uint64_t now_ms);

/* Combined periodic controller tick (runs LB, PoE watchdog & WIDS aging) */
void zmesh_rrm_wids_tick(struct zmeshd_state *st, uint64_t now_ms);

/* Test reset hook for deterministic unit-test state isolation */
void zmesh_rrm_wids_reset_runtime(void);

#ifdef __cplusplus
}
#endif

#endif /* ZMESH_RRM_WIDS_H */
