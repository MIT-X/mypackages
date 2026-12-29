/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zmesh_rrm_wids.c — Enterprise AC v3.1 M4 Implementation:
 *  - Neighbor-Guarded Soft Load Balancing (FG-AC-09, 0 hard kicks)
 *  - 17x17 Conflict-Graph RRM Lite Static Channel Planner (FG-AC-11, wireless BH lock)
 *  - Triple-Interlocked Pluggable PoE Watchdog (FG-AC-12)
 *  - Strictly Passive WIDS Spoof-SSID Detector (FG-AC-13, 0 active deauth)
 */
#include "zmesh_rrm_wids.h"
#include "zmeshd_internal.h"

struct zmesh_lb_cd_slot {
	bool     used;
	uint8_t  sta_mac[6];
	uint64_t until_ms;
};

struct zmesh_rrm_vertex {
	uint8_t  slot;
	uint8_t  al_mac[6];
	uint8_t  band;
	uint8_t  subband;
	uint8_t  old_chan;
	uint8_t  cur_chan;
	uint64_t chans_mask;
	bool     locked_bh;
};

#define ZMESH_LB_CD_MAX 64U

static struct zmesh_lb_cd_slot g_lb_cd[ZMESH_LB_CD_MAX];
static struct zmesh_rrm_vertex g_rrm_v[ZMESH_RRM_MAX_PLAN_ITEMS];
static int16_t                 g_rrm_w[ZMESH_ROAM_ADJ_SLOTS][ZMESH_ROAM_ADJ_SLOTS];

void zmesh_rrm_wids_reset_runtime(void)
{
	memset(g_lb_cd, 0, sizeof(g_lb_cd));
}

/* ======================================================================
 * M4-T1: Neighbor-Guarded Soft Load Balancing (FG-AC-09 / FG-AC-11)
 * ====================================================================== */

static bool lb_sta_in_cooldown(const uint8_t mac[6], uint64_t now_ms)
{
	size_t i;

	for (i = 0U; i < ZMESH_LB_CD_MAX; ++i) {
		if (!g_lb_cd[i].used)
			continue;
		if (now_ms >= g_lb_cd[i].until_ms) {
			g_lb_cd[i].used = false;
			continue;
		}
		if (memcmp(g_lb_cd[i].sta_mac, mac, 6U) == 0)
			return true;
	}
	return false;
}

static void lb_arm_cooldown(const uint8_t mac[6], uint64_t until_ms)
{
	size_t i, oldest = 0U;
	uint64_t min_ts = UINT64_MAX;

	for (i = 0U; i < ZMESH_LB_CD_MAX; ++i) {
		if (g_lb_cd[i].used && memcmp(g_lb_cd[i].sta_mac, mac, 6U) == 0) {
			g_lb_cd[i].until_ms = until_ms;
			return;
		}
		if (!g_lb_cd[i].used) {
			oldest = i;
			min_ts = 0ULL;
			break;
		}
		if (g_lb_cd[i].until_ms < min_ts) {
			min_ts = g_lb_cd[i].until_ms;
			oldest = i;
		}
	}
	g_lb_cd[oldest].used = true;
	memcpy(g_lb_cd[oldest].sta_mac, mac, 6U);
	g_lb_cd[oldest].until_ms = until_ms;
}

static const struct zmesh_ap_group *group_for_slot(const struct zmesh_ac_store *ac,
						   const struct zmeshd_state *st,
						   uint8_t slot)
{
	const uint8_t *al;

	if (!ac || !st)
		return NULL;
	if (slot == 0U)
		al = st->net.local_mac;
	else if ((size_t)(slot - 1U) < st->node_count)
		al = st->nodes[slot - 1U].al_mac;
	else
		return NULL;
	return zmesh_mgmt_group_for_node(ac, al);
}

static bool get_slot_radio_metrics(const struct zmeshd_state *st,
				   uint8_t slot,
				   const uint8_t bssid[6],
				   uint8_t band,
				   char ssid_out[33],
				   uint16_t *sta_cnt_out,
				   uint8_t *util_out,
				   uint8_t *chan_out,
				   uint16_t *bw_out)
{
	size_t i;

	ssid_out[0] = '\0';
	*sta_cnt_out = 0U;
	*util_out = 0U;
	*chan_out = 0U;
	*bw_out = 20U;

	if (slot == 0U) {
		uint16_t sc = 0U;
		for (i = 0U; i < st->local_hapd.radio_count; ++i) {
			const struct zmesh_radio_ir *lv = &st->local_hapd.radios[i];
			if ((!zmesh_mac_is_zero(bssid) && memcmp(lv->bssid, bssid, 6U) == 0) ||
			    (zmesh_mac_is_zero(bssid) && lv->band == band)) {
				(void)snprintf(ssid_out, 33U, "%s", lv->ssid);
				*util_out = lv->chan_util_pct;
				*chan_out = lv->channel;
				*bw_out = lv->bw_mhz ? lv->bw_mhz : 80U;
				break;
			}
		}
		for (i = 0U; i < st->local_hapd.client_count; ++i) {
			if (!zmesh_mac_is_zero(bssid)) {
				if (memcmp(st->local_hapd.clients[i].bssid, bssid, 6U) == 0)
					sc++;
			} else {
				sc++;
			}
		}
		*sta_cnt_out = sc;
		return ssid_out[0] != '\0' || sc > 0U;
	}

	if ((size_t)(slot - 1U) >= st->node_count)
		return false;
	{
		const struct zmesh_node_ir *nd = &st->nodes[slot - 1U];
		if (!nd->online)
			return false;
		for (i = 0U; i < nd->radio_count && i < ZMESH_MAX_RADIOS; ++i) {
			const struct zmesh_radio_ir *r = &nd->radios[i];
			if (r->disabled)
				continue;
			if ((!zmesh_mac_is_zero(bssid) && memcmp(r->bssid, bssid, 6U) == 0) ||
			    (r->band == band)) {
				(void)snprintf(ssid_out, 33U, "%s",
					       r->ssid[0] ? r->ssid : st->intent.ssid);
				*sta_cnt_out = r->sta_count;
				*util_out = r->chan_util_pct;
				*chan_out = r->channel;
				*bw_out = r->bw_mhz ? r->bw_mhz : 80U;
				return true;
			}
		}
	}
	return false;
}

static int8_t estimate_sta_cand_rssi(const struct zmesh_sta_track_entry *tr,
				     uint8_t src_slot,
				     uint8_t dst_slot,
				     const uint8_t cand_bssid[6],
				     uint8_t cand_band,
				     int8_t adj_w,
				     uint64_t now_ms)
{
	size_t m;
	int8_t cur_dbm;

	/* 1. Direct 802.11k Beacon Report from the STA itself (highest fidelity) */
	for (m = 0U; m < ZMESH_ROAM_MEAS_SLOTS; ++m) {
		if (tr->meas[m].ms == 0ULL)
			continue;
		if (now_ms > tr->meas[m].ms && now_ms - tr->meas[m].ms > ZMESH_ROAM_MEAS_VALID_MS)
			continue;
		if (memcmp(tr->meas[m].bssid, cand_bssid, 6U) == 0)
			return tr->meas[m].dbm;
	}

	cur_dbm = zmeshd_roam_smoothed_dbm(tr);
	if (cur_dbm == ZMESH_RSSI_INVALID)
		return ZMESH_RSSI_INVALID;

	/* 2. Same physical AP dual-band 2.4G -> 5G balance */
	if (src_slot == dst_slot && tr->band == 0U && cand_band == 1U &&
	    (tr->cap_flags & ZMESH_STA_CAP_DUAL_BAND) != 0U) {
		return (int8_t)((int)cur_dbm - 6);
	}

	/* 3. Proven neighbor adjacency with strong current signal */
	if (src_slot != dst_slot && adj_w >= 4) {
		return (int8_t)((int)cur_dbm - 4);
	}

	return ZMESH_RSSI_INVALID;
}

ZMESH_NOINLINE
size_t zmesh_rrm_balance_tick(struct zmeshd_state *st, uint64_t now_ms)
{
	const struct zmesh_ac_store *ac;
	size_t s_idx;

	if (!st || st->mgmt_only || st->role != ZMESH_ROLE_CONTROLLER ||
	    !st->mgmt || !st->mgmt->active)
		return 0U;

	ac = st->mgmt->active;

	for (s_idx = 0U; s_idx < ZMESH_STA_CACHE_SLOTS; ++s_idx) {
		struct zmesh_sta_track_entry *tr = &st->roam.sta_cache[s_idx];
		uint8_t src_slot = 0xFFU, ni;
		const struct zmesh_ap_group *sgrp;
		uint16_t soft_max, src_stas = 0U, src_bw = 20U;
		uint8_t util_lim, src_util = 0U, src_chan = 0U;
		char src_ssid[33];
		int8_t best_rssi = -127;
		uint8_t best_slot = 0xFFU, best_band = 0U, best_chan = 0U;
		uint16_t best_bw = 80U;
		uint8_t best_bssid[6];
		uint8_t best_al[6];

		if (!tr->used || tr->is_wired || tr->is_mlo_active || tr->btm_inflight)
			continue;
		if (now_ms < tr->cooldown_until_ms || now_ms < tr->bounce_until_ms)
			continue;
		if (tr->assoc_since_ms > 0ULL &&
		    now_ms - tr->assoc_since_ms < ZMESH_ROAM_ASSOC_GRACE_MS)
			continue;
		if (lb_sta_in_cooldown(tr->mac, now_ms))
			continue;

		if (!zmesh_mac_is_zero(st->net.local_mac) &&
		    memcmp(tr->owner_al, st->net.local_mac, 6U) == 0) {
			src_slot = 0U;
		} else {
			for (ni = 0U; ni < st->node_count && ni < ZMESH_MAX_NODES; ++ni) {
				if (st->nodes[ni].online &&
				    memcmp(st->nodes[ni].al_mac, tr->owner_al, 6U) == 0) {
					src_slot = (uint8_t)(ni + 1U);
					break;
				}
			}
		}
		if (src_slot == 0xFFU || src_slot >= ZMESH_ROAM_ADJ_SLOTS)
			continue;

		sgrp = group_for_slot(ac, st, src_slot);
		if (!sgrp || !sgrp->balance_enable)
			continue;
		soft_max = sgrp->soft_max_sta ? sgrp->soft_max_sta : 32U;
		util_lim = sgrp->chan_util_limit ? sgrp->chan_util_limit : 80U;

		if (!get_slot_radio_metrics(st, src_slot, tr->bssid, tr->band,
					    src_ssid, &src_stas, &src_util,
					    &src_chan, &src_bw))
			continue;
		if (src_stas < soft_max && src_util < util_lim)
			continue;

		/* Source radio is overloaded; scan online neighbor radios for same-SSID unloaded target >= -70 dBm */
		memset(best_bssid, 0, sizeof(best_bssid));
		memset(best_al, 0, sizeof(best_al));

		for (ni = 0U; ni < st->node_count && ni < ZMESH_MAX_NODES; ++ni) {
			const struct zmesh_node_ir *nd = &st->nodes[ni];
			uint8_t dslot = (uint8_t)(ni + 1U);
			const struct zmesh_ap_group *dgrp;
			uint16_t dmax;
			uint8_t dlim, ri;

			if (!nd->online || dslot >= ZMESH_ROAM_ADJ_SLOTS)
				continue;
			dgrp = group_for_slot(ac, st, dslot);
			dmax = (dgrp && dgrp->soft_max_sta) ? dgrp->soft_max_sta : 32U;
			dlim = (dgrp && dgrp->chan_util_limit) ? dgrp->chan_util_limit : 80U;

			for (ri = 0U; ri < nd->radio_count && ri < ZMESH_MAX_RADIOS; ++ri) {
				const struct zmesh_radio_ir *r = &nd->radios[ri];
				const char *rssid = r->ssid[0] ? r->ssid : st->intent.ssid;
				int8_t est;

				if (r->disabled || zmesh_mac_is_zero(r->bssid))
					continue;
				if (memcmp(r->bssid, tr->bssid, 6U) == 0)
					continue;
				if (src_ssid[0] && rssid[0] && strcmp(src_ssid, rssid) != 0)
					continue;
				if (r->band > 0U && (tr->cap_flags & ZMESH_STA_CAP_DUAL_BAND) == 0U &&
				    tr->band == 0U) {
					/* Allow 5G target if 802.11k beacon report explicitly heard it */
					bool heard_5g = false;
					size_t mi;
					for (mi = 0U; mi < ZMESH_ROAM_MEAS_SLOTS; ++mi) {
						if (tr->meas[mi].ms != 0ULL &&
						    memcmp(tr->meas[mi].bssid, r->bssid, 6U) == 0)
							heard_5g = true;
					}
					if (!heard_5g)
						continue;
				}
				/* Target must NOT be overloaded */
				if ((uint16_t)(r->sta_count + 1U) >= dmax ||
				    (uint8_t)(r->chan_util_pct + 10U) >= dlim)
					continue;

				est = estimate_sta_cand_rssi(
					tr, src_slot, dslot, r->bssid, r->band,
					st->roam.adj_roam_weight[src_slot][dslot], now_ms);
				if (est == ZMESH_RSSI_INVALID || est < ZMESH_LB_MIN_NEIGHBOR_DBM)
					continue;
				if (est > best_rssi) {
					best_rssi = est;
					best_slot = dslot;
					best_band = r->band;
					best_chan = r->channel;
					best_bw   = r->bw_mhz ? r->bw_mhz : 80U;
					memcpy(best_bssid, r->bssid, 6U);
					memcpy(best_al, nd->al_mac, 6U);
				}
			}
		}

		/* FG-AC-09: 0 qualified neighbors >= -70 dBm -> strictly 0 kicks / 100% pass-through! */
		if (best_slot == 0xFFU)
			continue;

		{
			struct zmesh_roam_req_ir req;
			uint8_t nr_raw[16];
			zmesh_err_t rc = ZMESH_ERR_UNSUPPORTED;

			memset(&req, 0, sizeof(req));
			memcpy(req.sta_mac, tr->mac, 6U);
			memcpy(req.src_bssid, tr->bssid, 6U);
			memcpy(req.dst_bssid, best_bssid, 6U);
			req.dst_channel    = best_chan;
			req.dst_op_class   = zmesh_calc_global_opclass(best_band, best_chan, best_bw);
			req.disassoc_timer = 0U;
			req.steer_flags    = ZMESH_STEER_F_SOFT; /* disassoc_imminent = 0 */
			if (zmesh_build_11k_nr_body(best_bssid, best_band, best_chan, best_bw,
						    true, st->effective_11r, true, 255U,
						    nr_raw, sizeof(nr_raw),
						    req.cand_nr_hex[0],
						    sizeof(req.cand_nr_hex[0])) > 0U) {
				req.cand_count = 1U;
			}

			if (st->steer_sta_fn) {
				rc = st->steer_sta_fn(st, src_slot, tr->band, best_al, &req, now_ms);
			} else if (src_slot == 0U) {
				rc = zmeshd_local_hapd_send_btm(&st->local_hapd, &req);
			} else {
				struct zmesh_node_ir *snd = &st->nodes[src_slot - 1U];
				struct zmesh_action_ir *act = &st->ac_act_scratch;
				if (st->build_host_api_fn)
					st->build_host_api_fn(st, &st->poll_host_api);
				memset(act, 0, sizeof(*act));
				act->kind           = ZMESH_ACT_STEER;
				act->band           = tr->band;
				act->channel        = req.dst_channel;
				memcpy(act->sta_mac, req.sta_mac, 6U);
				memcpy(act->src_bssid, req.src_bssid, 6U);
				memcpy(act->target_bssid, req.dst_bssid, 6U);
				act->disassoc_timer = 0U;
				act->steer_flags    = ZMESH_STEER_F_SOFT;
				act->cand_count     = req.cand_count;
				if (req.cand_count > 0U)
					(void)snprintf(act->cand_nr_hex[0],
						       sizeof(act->cand_nr_hex[0]),
						       "%s", req.cand_nr_hex[0]);
				rc = zmeshd_ir_exec_action(&st->ir, &st->poll_host_api, snd, act);
				if (rc == ZMESH_ERR_UNSUPPORTED &&
				    zmeshd_ir_lower_roam(&st->ir, snd, &req, &st->rpc_tx) == ZMESH_OK &&
				    st->send_l2_fn) {
					rc = st->send_l2_fn(&st->net, st->rpc_tx.dst_mac,
							    st->rpc_tx.ethertype,
							    st->rpc_tx.buf, st->rpc_tx.len);
				}
			}

			if (rc == ZMESH_OK) {
				lb_arm_cooldown(tr->mac, now_ms + ZMESH_LB_COOLDOWN_MS);
				tr->cooldown_until_ms = now_ms + ZMESH_LB_COOLDOWN_MS;
				return 1U; /* Max 1 load-balance Soft BTM per tick */
			}
		}
	}
	return 0U;
}

/* ======================================================================
 * M4-T2: 17x17 Conflict-Graph Static RRM Lite Channel Planner (FG-AC-11)
 * ====================================================================== */

static bool radio_supports_chan(uint8_t band, uint64_t chans_mask, uint8_t ch)
{
	int bit;

	if (chans_mask == 0ULL)
		return true;
	bit = zmesh_chan_bit(band, ch);
	if (bit < 0 || bit >= 64)
		return false;
	return ((chans_mask >> (unsigned int)bit) & 1ULL) != 0ULL;
}

static bool node_radio_is_wireless_bh(const struct zmeshd_state *st,
				      uint8_t slot,
				      uint8_t band)
{
	size_t i;

	if (slot == 0U) {
		/* Lock controller band if an active child AP uses wireless backhaul on this band */
		uint8_t bh_band = (st->bh.present && st->bh.channel >= 1U && st->bh.channel <= 14U) ? 0U : 1U;
		if (band != bh_band)
			return false;
		for (i = 0U; i < st->node_count && i < ZMESH_MAX_NODES; ++i) {
			if (st->nodes[i].online && st->nodes[i].backhaul != ZMESH_LINK_WIRED)
				return true;
		}
		return false;
	}

	if ((size_t)(slot - 1U) >= st->node_count)
		return false;
	{
		const struct zmesh_node_ir *nd = &st->nodes[slot - 1U];
		uint8_t bh_band = (st->bh.present && st->bh.channel >= 1U && st->bh.channel <= 14U) ? 0U : 1U;
		bool has_5g = false;

		if (nd->backhaul == ZMESH_LINK_WIRED)
			return false;
		for (i = 0U; i < nd->radio_count && i < ZMESH_MAX_RADIOS; ++i) {
			if (!nd->radios[i].disabled && nd->radios[i].band == 1U)
				has_5g = true;
		}
		if (!st->bh.present && !has_5g)
			bh_band = 0U;
		return band == bh_band;
	}
}

static void build_conflict_weights(const struct zmeshd_state *st)
{
	size_t u, v;

	memset(g_rrm_w, 0, sizeof(g_rrm_w));
	for (u = 0U; u < ZMESH_ROAM_ADJ_SLOTS; ++u) {
		for (v = 0U; v < ZMESH_ROAM_ADJ_SLOTS; ++v) {
			int16_t w;
			if (u == v)
				continue;
			w = 2; /* Baseline cluster co-channel avoidance */
			if (u == 0U || v == 0U)
				w += 4;
			if (st->roam.adj_roam_weight[u][v] > 0)
				w += (int16_t)(st->roam.adj_roam_weight[u][v] * 2);
			if (st->roam.adj_roam_weight[v][u] > 0)
				w += (int16_t)(st->roam.adj_roam_weight[v][u] * 2);
			g_rrm_w[u][v] = w;
		}
	}

	/* Boost direct parent <-> child links in topology tree */
	for (u = 0U; u < st->node_count && (u + 1U) < ZMESH_ROAM_ADJ_SLOTS; ++u) {
		const struct zmesh_node_ir *nd = &st->nodes[u];
		if (!nd->online || zmesh_mac_is_zero(nd->parent_mac))
			continue;
		if (!zmesh_mac_is_zero(st->net.local_mac) &&
		    memcmp(nd->parent_mac, st->net.local_mac, 6U) == 0) {
			g_rrm_w[0][u + 1U] += 8;
			g_rrm_w[u + 1U][0] += 8;
		}
		for (v = 0U; v < st->node_count && (v + 1U) < ZMESH_ROAM_ADJ_SLOTS; ++v) {
			if (u != v && memcmp(nd->parent_mac, st->nodes[v].al_mac, 6U) == 0) {
				g_rrm_w[v + 1U][u + 1U] += 8;
				g_rrm_w[u + 1U][v + 1U] += 8;
			}
		}
	}
}

ZMESH_NOINLINE
zmesh_err_t zmesh_rrm_compute_plan(const struct zmeshd_state *st,
				   bool allow_dfs,
				   struct zmesh_rrm_plan *out)
{
	static const uint8_t pal_2g[]     = { 1U, 6U, 11U };
	static const uint8_t pal_5g[]     = { 36U, 44U, 149U, 157U };
	static const uint8_t pal_5g_dfs[] = { 36U, 44U, 52U, 60U, 149U, 157U };
	size_t n_v = 0U, i, j, p;

	if (!st || !out)
		return ZMESH_ERR_INVAL;
	memset(out, 0, sizeof(*out));
	build_conflict_weights(st);

	/* 1. Gather controller local radios (one vertex per active band) */
	{
		bool seen_b[3] = { false, false, false };
		for (i = 0U; i < st->local_hapd.radio_count && n_v < ZMESH_RRM_MAX_PLAN_ITEMS; ++i) {
			const struct zmesh_radio_ir *lv = &st->local_hapd.radios[i];
			struct zmesh_rrm_vertex *vx;
			if (lv->band > 1U || seen_b[lv->band] || lv->channel == 0U)
				continue;
			seen_b[lv->band] = true;
			vx = &g_rrm_v[n_v++];
			memset(vx, 0, sizeof(*vx));
			vx->slot = 0U;
			memcpy(vx->al_mac, st->net.local_mac, 6U);
			vx->band = lv->band;
			vx->subband = 0U;
			vx->old_chan = lv->channel;
			vx->cur_chan = lv->channel;
			vx->locked_bh = true; /* Anchor controller channel; color satellites around it */
		}
	}

	/* 2. Gather online controlled node radios */
	for (i = 0U; i < st->node_count && (i + 1U) < ZMESH_ROAM_ADJ_SLOTS; ++i) {
		const struct zmesh_node_ir *nd = &st->nodes[i];
		if (!nd->online)
			continue;
		for (j = 0U; j < nd->radio_count && j < ZMESH_MAX_RADIOS &&
			     n_v < ZMESH_RRM_MAX_PLAN_ITEMS; ++j) {
			const struct zmesh_radio_ir *r = &nd->radios[j];
			struct zmesh_rrm_vertex *vx;
			if (r->disabled || r->band > 1U)
				continue;
			vx = &g_rrm_v[n_v++];
			memset(vx, 0, sizeof(*vx));
			vx->slot = (uint8_t)(i + 1U);
			memcpy(vx->al_mac, nd->al_mac, 6U);
			vx->band = r->band;
			vx->subband = r->subband;
			vx->old_chan = r->channel;
			vx->locked_bh = node_radio_is_wireless_bh(st, vx->slot, r->band);
			vx->cur_chan = vx->locked_bh ? r->channel : 0U;
			vx->chans_mask = r->chans;
		}
	}

	/* 3. Greedy minimum-conflict graph coloring for all unlocked radios */
	for (i = 0U; i < n_v; ++i) {
		struct zmesh_rrm_vertex *vx = &g_rrm_v[i];
		const uint8_t *pal;
		size_t pal_n;
		uint8_t best_ch = vx->old_chan;
		int32_t best_cost = INT32_MAX;

		if (vx->locked_bh)
			continue;

		if (vx->band == 0U) {
			pal = pal_2g;
			pal_n = sizeof(pal_2g);
		} else if (allow_dfs) {
			pal = pal_5g_dfs;
			pal_n = sizeof(pal_5g_dfs);
		} else {
			pal = pal_5g;
			pal_n = sizeof(pal_5g);
		}

		for (p = 0U; p < pal_n; ++p) {
			uint8_t cand = pal[p];
			int32_t cost = 0;

			if (!radio_supports_chan(vx->band, vx->chans_mask, cand))
				continue;
			if (vx->band == 1U && vx->subband == 1U && cand < 100U)
				continue;

			for (j = 0U; j < n_v; ++j) {
				const struct zmesh_rrm_vertex *vy = &g_rrm_v[j];
				if (j == i || vy->band != vx->band || vy->cur_chan == 0U)
					continue;
				if (vy->slot == vx->slot) {
					if (vy->cur_chan == cand)
						cost += 1000;
					continue;
				}
				if (vy->cur_chan == cand) {
					cost += (int32_t)g_rrm_w[vx->slot][vy->slot] * 10;
				} else if (vx->band == 1U &&
					   abs((int)vy->cur_chan - (int)cand) <= 4) {
					/* 80 MHz primary/secondary sibling penalty (e.g. 36 vs 40) */
					cost += (int32_t)g_rrm_w[vx->slot][vy->slot] * 2;
				}
			}
			/* Mild stability bonus (-1) to keep current channel on exact 0-conflict tie */
			if (cand == vx->old_chan)
				cost -= 1;

			if (cost < best_cost) {
				best_cost = cost;
				best_ch = cand;
			}
		}

		if (best_ch == 0U)
			best_ch = pal[0];
		vx->cur_chan = best_ch;
	}

	/* 4. Emit RRM plan output */
	for (i = 0U; i < n_v && out->count < ZMESH_RRM_MAX_PLAN_ITEMS; ++i) {
		const struct zmesh_rrm_vertex *vx = &g_rrm_v[i];
		struct zmesh_rrm_plan_item *it = &out->items[out->count++];

		memset(it, 0, sizeof(*it));
		it->slot = vx->slot;
		memcpy(it->al_mac, vx->al_mac, 6U);
		it->band = vx->band;
		it->subband = vx->subband;
		it->old_chan = vx->old_chan;
		it->new_chan = vx->cur_chan;
		it->locked_backhaul = vx->locked_bh;
		if (vx->locked_bh) {
			(void)snprintf(it->reason, sizeof(it->reason), "%s",
				       (vx->slot == 0U) ? "controller_anchor" : "wireless_bh_locked");
		} else if (vx->cur_chan != vx->old_chan) {
			(void)snprintf(it->reason, sizeof(it->reason), "conflict_graph");
			out->changed_count++;
		} else {
			(void)snprintf(it->reason, sizeof(it->reason), "optimal_keep");
		}
	}
	return ZMESH_OK;
}

ZMESH_NOINLINE
size_t zmesh_rrm_apply_plan(struct zmeshd_state *st,
			    const struct zmesh_rrm_plan *plan)
{
	struct zmesh_ac_store *ac;
	size_t applied = 0U, i;

	if (!st || !plan || !st->mgmt || !st->mgmt->active)
		return 0U;
	ac = st->mgmt->active;

	for (i = 0U; i < plan->count; ++i) {
		const struct zmesh_rrm_plan_item *it = &plan->items[i];
		struct zmesh_node_desired *des = NULL;
		struct zmesh_radio_cfg_ir *rc = NULL;
		uint8_t k;

		if (it->slot == 0U || it->locked_backhaul ||
		    it->new_chan == 0U || it->new_chan == it->old_chan)
			continue;

		for (k = 0U; k < ac->node_cfg_count; ++k) {
			if (memcmp(ac->node_cfgs[k].al_mac, it->al_mac, 6U) == 0) {
				des = &ac->node_cfgs[k];
				break;
			}
		}
		if (!des) {
			if (ac->node_cfg_count >= ZMESH_AC_MAX_NODES)
				continue;
			des = &ac->node_cfgs[ac->node_cfg_count++];
			memset(des, 0, sizeof(*des));
			des->configured = true;
			memcpy(des->al_mac, it->al_mac, 6U);
		}

		for (k = 0U; k < des->rcfg_count && k < ZMESH_MAX_RADIO_CFG; ++k) {
			if (des->rcfg[k].band == it->band &&
			    des->rcfg[k].subband == it->subband) {
				rc = &des->rcfg[k];
				break;
			}
		}
		if (!rc) {
			if (des->rcfg_count >= ZMESH_MAX_RADIO_CFG)
				continue;
			rc = &des->rcfg[des->rcfg_count++];
			memset(rc, 0, sizeof(*rc));
			rc->band = it->band;
			rc->subband = it->subband;
		}
		rc->channel = it->new_chan;
		rc->set |= ZMESH_SET_CHANNEL;
		applied++;
	}

	if (applied > 0U)
		ac->generation++;
	return applied;
}

/* ======================================================================
 * M4-T3: Pluggable PoE PSE Control & Triple-Interlocked Watchdog (FG-AC-12)
 * ====================================================================== */

static bool pse_port_is_uplink(const struct zmeshd_state *st,
			       const char *pse_target,
			       uint8_t port_idx)
{
	uint8_t pse_mac[6];
	size_t i, p;

	if (!pse_target || !pse_target[0] || port_idx == 0U)
		return true; /* Fail-closed */

	if (strcasecmp(pse_target, "local") == 0) {
		/* Never allow PoE cycle on port 1 if trusted_ports[0] or wan is port1, unless non-uplink */
		const char *up_env = getenv("ZMESH_LOCAL_UPLINK_PORT");
		if (up_env && up_env[0] && (unsigned int)atoi(up_env) == (unsigned int)port_idx)
			return true;
		return false;
	}

	if (!zmesh_parse_mac(pse_target, pse_mac))
		return true; /* Unknown PSE target -> fail-closed */

	for (i = 0U; i < st->node_count; ++i) {
		const struct zmesh_node_ir *nd = &st->nodes[i];
		if (memcmp(nd->al_mac, pse_mac, 6U) != 0)
			continue;
		for (p = 0U; p < nd->port_count && p < ZMESH_MAX_PORTS; ++p) {
			uint8_t sl = nd->ports[p].slot ? nd->ports[p].slot : (uint8_t)(p + 1U);
			if (sl == port_idx) {
				if (nd->ports[p].is_uplink ||
				    strcasecmp(nd->ports[p].role, "uplink") == 0 ||
				    strcasecmp(nd->ports[p].role, "wan") == 0)
					return true;
				return false;
			}
		}
	}
	return false;
}

ZMESH_NOINLINE
zmesh_err_t zmesh_poe_exec_port_action(struct zmeshd_state *st,
				       const char *pse_target,
				       uint8_t port_idx,
				       const char *action,
				       char *err_buf, size_t err_sz)
{
	const char *hook;
	char hook_path[192], port_s[12];
	pid_t pid;
	int status = 0;

	if (err_buf && err_sz > 0U)
		err_buf[0] = '\0';
	if (!st || !pse_target || !pse_target[0] || !action ||
	    port_idx == 0U || port_idx > 48U) {
		if (err_buf && err_sz > 0U)
			(void)snprintf(err_buf, err_sz, "invalid PoE parameters");
		return ZMESH_ERR_INVAL;
	}
	if (strcmp(action, "on") != 0 && strcmp(action, "off") != 0 &&
	    strcmp(action, "cycle") != 0 && strcmp(action, "status") != 0) {
		if (err_buf && err_sz > 0U)
			(void)snprintf(err_buf, err_sz, "unsupported PoE action");
		return ZMESH_ERR_INVAL;
	}

	/* FG-AC-12 Interlock #2: NEVER cut or cycle PoE on an uplink / WAN port! */
	if (strcmp(action, "status") != 0 && pse_port_is_uplink(st, pse_target, port_idx)) {
		if (err_buf && err_sz > 0U)
			(void)snprintf(err_buf, err_sz,
				       "FG-AC-12 refused PoE %s on uplink port %u",
				       action, (unsigned)port_idx);
		return ZMESH_ERR_INVAL;
	}

	hook = getenv("ZMESH_POE_HOOK");
	if (hook && hook[0]) {
		(void)snprintf(hook_path, sizeof(hook_path), "%s", hook);
	} else {
		(void)snprintf(hook_path, sizeof(hook_path),
			       "/usr/libexec/zmesh/hooks.d/poe.d/poe-ctl");
		if (access(hook_path, X_OK) != 0 && access("./files/poe-ctl.sh", X_OK) == 0)
			(void)snprintf(hook_path, sizeof(hook_path), "./files/poe-ctl.sh");
	}
	if (access(hook_path, X_OK) != 0) {
		if (err_buf && err_sz > 0U)
			(void)snprintf(err_buf, err_sz, "poe-ctl hook not executable");
		return ZMESH_ERR_NOENT;
	}

	(void)snprintf(port_s, sizeof(port_s), "%u", (unsigned)port_idx);
	pid = fork();
	if (pid < 0)
		return ZMESH_ERR_IO;
	if (pid == 0) {
		char *av[5];
		av[0] = hook_path;
		av[1] = (char *)action;
		av[2] = port_s;
		av[3] = (char *)pse_target;
		av[4] = NULL;
		execv(hook_path, av);
		_exit(127);
	}
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR)
			return ZMESH_ERR_IO;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		if (err_buf && err_sz > 0U)
			(void)snprintf(err_buf, err_sz, "poe-ctl exited %d",
				       WIFEXITED(status) ? WEXITSTATUS(status) : -1);
		return ZMESH_ERR_IO;
	}
	return ZMESH_OK;
}

ZMESH_NOINLINE
size_t zmesh_poe_watchdog_tick(struct zmeshd_state *st, uint64_t now_ms)
{
	static const uint64_t k_poe_backoff_ms[3] = {
		300000ULL,  /* 5 min after 1st reset */
		900000ULL,  /* 15 min after 2nd reset */
		3600000ULL  /* 60 min after 3rd reset */
	};
	const struct zmesh_ac_store *ac;
	size_t resets = 0U, i;
	uint8_t max_24h;

	if (!st || st->mgmt_only || st->role != ZMESH_ROLE_CONTROLLER ||
	    !st->mgmt || !st->mgmt->active)
		return 0U;

	ac = st->mgmt->active;
	max_24h = ac->guard.poe_watchdog_max_resets_24h;
	if (max_24h == 0U || max_24h > 3U)
		max_24h = 3U;

	for (i = 0U; i < ac->node_cfg_count; ++i) {
		const struct zmesh_node_desired *des = &ac->node_cfgs[i];
		struct zmesh_node_shadow *sh;
		bool is_online = false;
		size_t ni;
		uint64_t wait_cd;

		/* FG-AC-12 Interlock #1: Explicit binding + watchdog opt-in required */
		if (!des->configured || !des->poe_watchdog_en ||
		    !des->poe_pse_target[0] || des->poe_port_idx == 0U)
			continue;

		for (ni = 0U; ni < st->node_count; ++ni) {
			if (memcmp(st->nodes[ni].al_mac, des->al_mac, 6U) == 0 &&
			    st->nodes[ni].online) {
				is_online = true;
				break;
			}
		}

		sh = zmesh_mgmt_get_shadow(st->mgmt, des->al_mac, true);
		if (!sh)
			continue;

		if (is_online) {
			sh->was_online = true;
			sh->offline_since_ms = 0ULL;
			continue;
		}
		if (sh->offline_since_ms == 0ULL) {
			sh->offline_since_ms = now_ms;
			continue;
		}

		/* FG-AC-12 Interlock #3a: Must be continuously offline >= 180s */
		if (now_ms < sh->offline_since_ms ||
		    now_ms - sh->offline_since_ms < ZMESH_POE_OFFLINE_TRIG_MS)
			continue;

		/* Rolling 24h reset counter window */
		if (sh->poe_window_start_ms == 0ULL ||
		    (now_ms > sh->poe_window_start_ms &&
		     now_ms - sh->poe_window_start_ms >= ZMESH_POE_WINDOW_24H_MS)) {
			sh->poe_window_start_ms = now_ms;
			sh->poe_resets_24h = 0U;
		}
		if (sh->poe_resets_24h >= max_24h)
			continue;

		if (sh->poe_resets_24h > 0U && sh->poe_last_reset_ms > 0ULL) {
			uint8_t idx = (uint8_t)(sh->poe_resets_24h - 1U);
			if (idx > 2U)
				idx = 2U;
			wait_cd = k_poe_backoff_ms[idx];
			if (now_ms < sh->poe_last_reset_ms ||
			    now_ms - sh->poe_last_reset_ms < wait_cd)
				continue;
		}

		if (zmesh_poe_exec_port_action(st, des->poe_pse_target,
					       des->poe_port_idx, "cycle",
					       NULL, 0U) == ZMESH_OK) {
			sh->poe_resets_24h++;
			sh->poe_last_reset_ms = now_ms;
			resets++;
		}
	}
	return resets;
}

/* ======================================================================
 * M4-T4: Strictly Passive WIDS Spoof-SSID Detector (FG-AC-13)
 * ====================================================================== */

static bool mac_is_multivap_sibling(const uint8_t bssid[6], const uint8_t base[6])
{
	int diff5;

	if (zmesh_mac_is_zero(base))
		return false;
	if (memcmp(bssid, base, 6U) == 0)
		return true;
	/* Middle 4 bytes [1..4] match identically across MT76 / QCA / Broadcom multi-BSSID VAPs */
	if (memcmp(&bssid[1], &base[1], 4U) != 0)
		return false;
	/* Byte 0 may toggle LA bit (0x02) and up to 4-bit VAP BSSID mask (0x3E), keeping bit 7,6 & unicast bit 0 */
	if (((bssid[0] ^ base[0]) & 0xC1U) != 0U)
		return false;
	diff5 = (int)bssid[5] - (int)base[5];
	if (diff5 < 0)
		diff5 = -diff5;
	return diff5 <= 16;
}

ZMESH_NOINLINE
bool zmesh_wids_is_own_cluster_bssid(const struct zmeshd_state *st,
				     const uint8_t bssid[6])
{
	size_t i, r;

	if (!st || !bssid || zmesh_mac_is_zero(bssid))
		return true;

	if (mac_is_multivap_sibling(bssid, st->net.local_mac))
		return true;
	for (i = 0U; i < st->local_hapd.radio_count; ++i) {
		if (mac_is_multivap_sibling(bssid, st->local_hapd.radios[i].bssid))
			return true;
	}
	for (i = 0U; i < st->node_count; ++i) {
		const struct zmesh_node_ir *nd = &st->nodes[i];
		if (mac_is_multivap_sibling(bssid, nd->al_mac))
			return true;
		for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
			if (mac_is_multivap_sibling(bssid, nd->radios[r].ruid) ||
			    mac_is_multivap_sibling(bssid, nd->radios[r].bssid))
				return true;
		}
	}
	for (i = 0U; i < st->enrolled_count && i < ZMESH_MAX_NODES; ++i) {
		if (mac_is_multivap_sibling(bssid, st->enrolled[i]))
			return true;
	}
	if (st->mgmt && st->mgmt->active) {
		const struct zmesh_ac_store *ac = st->mgmt->active;
		for (i = 0U; i < ac->node_cfg_count; ++i) {
			if (mac_is_multivap_sibling(bssid, ac->node_cfgs[i].al_mac))
				return true;
		}
	}
	return false;
}

static bool ssid_is_managed_by_ac(const struct zmesh_ac_store *ac,
				  const struct zmeshd_state *st,
				  const char *ssid)
{
	uint8_t i;

	if (!ssid || !ssid[0])
		return false;
	if (ac) {
		for (i = 0U; i < ac->profile_count; ++i) {
			if (ac->profiles[i].enabled &&
			    strcmp(ac->profiles[i].ssid, ssid) == 0)
				return true;
		}
	}
	if (st->intent.ssid[0] && strcmp(st->intent.ssid, ssid) == 0)
		return true;
	return false;
}

ZMESH_NOINLINE
void zmesh_wids_ingest_report(struct zmeshd_state *st,
			      const uint8_t detector_al[6],
			      const struct zmesh_ext_ac_wids_report_msg *rpt,
			      uint64_t now_ms)
{
	const struct zmesh_ac_store *ac;
	uint8_t i;

	if (!st || !rpt || !st->mgmt || !st->mgmt->active)
		return;
	ac = st->mgmt->active;
	if (!ac->guard.wids_passive_enable)
		return;

	for (i = 0U; i < rpt->item_count && i < ZMESH_WIRE_MAX_WIDS_ITEMS; ++i) {
		const struct zmesh_wire_wids_item *it = &rpt->items[i];
		struct zmesh_wids_alert *slot = NULL, *free_slot = NULL;
		size_t k, oldest = 0U;
		uint64_t min_seen = UINT64_MAX;

		if (zmesh_mac_is_zero(it->bssid) || (it->bssid[0] & 0x01U) != 0U)
			continue;
		if (!ssid_is_managed_by_ac(ac, st, it->ssid))
			continue;
		/* FG-AC-13 / M4-A1: Exempt all own cluster & multi-VAP sibling BSSIDs */
		if (zmesh_wids_is_own_cluster_bssid(st, it->bssid))
			continue;

		for (k = 0U; k < ZMESH_AC_MAX_WIDS_ALERTS; ++k) {
			struct zmesh_wids_alert *a = &st->mgmt->wids_alerts[k];
			if (a->consecutive_hits > 0U &&
			    memcmp(a->rogue_bssid, it->bssid, 6U) == 0 &&
			    strcmp(a->spoofed_ssid, it->ssid) == 0) {
				slot = a;
				break;
			}
			if (a->consecutive_hits == 0U && !free_slot)
				free_slot = a;
			if (a->last_seen_ms < min_seen) {
				min_seen = a->last_seen_ms;
				oldest = k;
			}
		}

		if (!slot) {
			slot = free_slot ? free_slot : &st->mgmt->wids_alerts[oldest];
			memset(slot, 0, sizeof(*slot));
			memcpy(slot->rogue_bssid, it->bssid, 6U);
			if (detector_al)
				memcpy(slot->detector_al, detector_al, 6U);
			(void)snprintf(slot->spoofed_ssid, sizeof(slot->spoofed_ssid),
				       "%s", it->ssid);
			slot->channel = it->channel;
			slot->rssi_dbm = it->rssi_dbm;
			slot->consecutive_hits = 1U;
			slot->active = false; /* M4-A1: 1st cycle MUST NOT trigger alert yet! */
			slot->acknowledged = false;
			slot->first_seen_ms = now_ms;
			slot->last_seen_ms = now_ms;
			continue;
		}

		if (detector_al)
			memcpy(slot->detector_al, detector_al, 6U);
		slot->channel = it->channel;
		slot->rssi_dbm = it->rssi_dbm;
		slot->last_seen_ms = now_ms;
		if (slot->consecutive_hits < 255U)
			slot->consecutive_hits++;
		if (slot->consecutive_hits >= 2U)
			slot->active = true; /* M4-A1: Confirmed on >= 2nd consecutive cycle! */
	}
}

void zmesh_wids_on_report_cb(struct zmeshd_state *st,
			     const uint8_t node_al[6],
			     const struct zmesh_ext_ac_wids_report_msg *rpt)
{
	zmesh_wids_ingest_report(st, node_al, rpt, zmesh_mono_ms());
}

bool zmesh_wids_ack(struct zmeshd_state *st, const uint8_t rogue_bssid[6])
{
	size_t i;
	bool found = false;

	if (!st || !st->mgmt || !rogue_bssid)
		return false;
	for (i = 0U; i < ZMESH_AC_MAX_WIDS_ALERTS; ++i) {
		struct zmesh_wids_alert *a = &st->mgmt->wids_alerts[i];
		if (a->consecutive_hits > 0U &&
		    memcmp(a->rogue_bssid, rogue_bssid, 6U) == 0) {
			a->acknowledged = true;
			found = true;
		}
	}
	return found;
}

void zmesh_wids_sweep(struct zmeshd_state *st, uint64_t now_ms)
{
	size_t i;

	if (!st || !st->mgmt)
		return;
	for (i = 0U; i < ZMESH_AC_MAX_WIDS_ALERTS; ++i) {
		struct zmesh_wids_alert *a = &st->mgmt->wids_alerts[i];
		uint64_t ttl;
		if (a->consecutive_hits == 0U || now_ms <= a->last_seen_ms)
			continue;
		ttl = a->active ? ZMESH_WIDS_ACTIVE_EXPIRE_MS : ZMESH_WIDS_UNCONF_EXPIRE_MS;
		if (now_ms - a->last_seen_ms >= ttl)
			memset(a, 0, sizeof(*a));
	}
}

ZMESH_NOINLINE
void zmesh_rrm_wids_tick(struct zmeshd_state *st, uint64_t now_ms)
{
	if (!st || st->mgmt_only || st->role != ZMESH_ROLE_CONTROLLER)
		return;
	(void)zmesh_rrm_balance_tick(st, now_ms);
	(void)zmesh_poe_watchdog_tick(st, now_ms);
	zmesh_wids_sweep(st, now_ms);
}
