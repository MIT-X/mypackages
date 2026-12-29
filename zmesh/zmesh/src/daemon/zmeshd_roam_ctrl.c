/* SPDX-License-Identifier: GPL-2.0-only */
/* zmeshd_roam_ctrl.c — L0-L3 roaming, 802.11k NR & 802.11r FT controller */
#include "zmeshd_internal.h"

ZMESH_NOINLINE
static void handle_logical_sta_roam(struct zmeshd_state *st,
				    const uint8_t sta_mac[6],
				    const uint8_t old_owner_al[6],
				    const uint8_t old_bssid[6],
				    const uint8_t new_owner_al[6],
				    const uint8_t new_bssid[6],
				    uint64_t now_ms)
{
	uint32_t old_ifidx = 0U, new_ifidx = 0U;
	char old_ifn[16] = "", new_ifn[16] = "";
	char sta_s[18], bss_s[18] = "";
	int old_idx, hooks;

	(void)old_bssid;
	if (!st || !sta_mac)
		return;

	if (!zmeshd_datapath_get_sta_port(&st->dp, sta_mac, &old_ifidx,
					  old_ifn, sizeof(old_ifn)) &&
	    old_owner_al && !zmesh_mac_is_zero(old_owner_al)) {
		(void)zmeshd_datapath_lookup_fdb_port(&st->dp, &st->net, old_owner_al,
						      &old_ifidx, old_ifn, sizeof(old_ifn));
	}
	if (new_owner_al && !zmesh_mac_is_zero(new_owner_al)) {
		(void)zmeshd_datapath_lookup_fdb_port(&st->dp, &st->net, new_owner_al,
						      &new_ifidx, new_ifn, sizeof(new_ifn));
	}

	/* Execute L0 flush (respects 250ms idempotency even if old_ifidx == new_ifidx) */
	(void)zmeshd_datapath_exec_roam_flush(&st->dp, &st->net, sta_mac, new_bssid,
					      old_ifidx, old_ifn, new_ifidx, new_ifn, now_ms);

	/* Dispatch remote 0x09 ROAM_FLUSH or local DEAUTHENTICATE to evict ghost STA on old owner */
	if (old_owner_al && memcmp(old_owner_al, st->net.local_mac, 6U) == 0) {
		bool same_owner = (new_owner_al &&
				   memcmp(new_owner_al, st->net.local_mac, 6U) == 0);
		if (!same_owner ||
		    (old_bssid && new_bssid && !zmesh_mac_is_zero(old_bssid) &&
		     memcmp(old_bssid, new_bssid, 6U) != 0)) {
			(void)zmeshd_local_hapd_del_client(&st->local_hapd, NULL,
							   old_bssid, sta_mac);
		}
	}
	old_idx = old_owner_al ? find_node_idx(st, old_owner_al) : -1;
	if (old_idx >= 0 && st->nodes[old_idx].online) {
		struct zmesh_mod_host_api hapi;
		struct zmesh_action_ir ract;

		build_host_api(st, &hapi);
		memset(&ract, 0, sizeof(ract));
		ract.kind = ZMESH_ACT_ROAM_FLUSH;
		memcpy(ract.sta_mac, sta_mac, 6U);
		if (new_owner_al)
			memcpy(ract.new_owner_al, new_owner_al, 6U);
		if (new_bssid)
			memcpy(ract.target_bssid, new_bssid, 6U);
		(void)zmeshd_ir_exec_action(&st->ir, &hapi, &st->nodes[old_idx], &ract);
	}

	{
		int new_idx = new_owner_al ? find_node_idx(st, new_owner_al) : -1;
		int src_slot = (old_owner_al && memcmp(old_owner_al, st->net.local_mac, 6U) == 0) ?
			       0 : ((old_idx >= 0) ? (old_idx + 1) : -1);
		int dst_slot = (new_owner_al && memcmp(new_owner_al, st->net.local_mac, 6U) == 0) ?
			       0 : ((new_idx >= 0) ? (new_idx + 1) : -1);
		zmeshd_roam_record_transition(&st->roam, src_slot, dst_slot, sta_mac,
					      old_owner_al, old_bssid,
					      new_owner_al, new_bssid, now_ms);
	}

	zmesh_format_mac(sta_mac, sta_s);
	if (new_bssid && !zmesh_mac_is_zero(new_bssid))
		zmesh_format_mac(new_bssid, bss_s);
	st->roam_events++;
	(void)snprintf(st->last_roam_mac, sizeof(st->last_roam_mac), "%.17s", sta_s);
	st->last_roam_ms = now_ms;
	hooks = run_roam_hooks(st, sta_s, bss_s, old_ifn, new_ifn);
	if (hooks > 0)
		st->roam_hooks_ran += (uint64_t)hooks;
}

ZMESHD_FUNC bool node_has_verified_radio_bssids(const struct zmesh_node_ir *nd)
{
	uint8_t r;

	if (!nd)
		return false;
	for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
		const struct zmesh_radio_ir *rd = &nd->radios[r];
		if ((rd->bssid_verified && zmesh_is_verified_unicast_bssid(rd->bssid)) ||
		    zmesh_is_verified_unicast_bssid(rd->bssid) ||
		    zmesh_is_verified_unicast_bssid(rd->ruid))
			return true;
	}
	return false;
}

ZMESHD_FUNC bool node_matches_radio_bssid(const struct zmesh_node_ir *nd,
				     const uint8_t bssid[6])
{
	uint8_t r;

	if (!nd || !bssid || zmesh_mac_is_zero(bssid))
		return false;
	for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
		const struct zmesh_radio_ir *rd = &nd->radios[r];
		if ((!zmesh_mac_is_zero(rd->bssid) && memcmp(rd->bssid, bssid, 6U) == 0) ||
		    (!zmesh_mac_is_zero(rd->ruid) && memcmp(rd->ruid, bssid, 6U) == 0))
			return true;
	}
	return false;
}

/*
 * Copy a string field of a client record. The compiler knows the size of the
 * local copy in host_report_client() and rejects snprintf("%s") from it
 * (-Wformat-truncation).
 */
static void copy_field(char *dst, size_t cap, const char *src)
{
	size_t n = strnlen(src, cap - 1U);

	memcpy(dst, src, n);
	dst[n] = '\0';
}

/*
 * A client that left without a word stays in the station table of its old AP
 * for minutes. When this unit or another node has an association of it that is
 * younger than the one node idx reports, the reported one is a leftover: tell
 * the node to drop it, and leave the client where it is.
 */
ZMESH_NOINLINE
static bool assoc_is_leftover(struct zmeshd_state *st, int idx,
			      const struct zmesh_client_ir *cli, uint64_t now_ms)
{
	const int64_t since = (int64_t)now_ms - (int64_t)cli->online_sec * 1000 + 2000;
	const uint8_t *owner = NULL, *bssid = NULL;
	struct zmesh_mod_host_api hapi;
	struct zmesh_action_ir ract;
	size_t k;
	uint8_t c;

	/* online_sec 0 here: it has just connected, only authorized ones are in the list */
	for (c = 0U; c < st->local_hapd.client_count; ++c) {
		const struct zmesh_client_ir *lc = &st->local_hapd.clients[c];

		if (memcmp(lc->mac, cli->mac, 6U) == 0 &&
		    (int64_t)now_ms - (int64_t)lc->online_sec * 1000 > since) {
			owner = st->net.local_mac;
			bssid = lc->bssid;
		}
	}
	for (k = 0U; !owner && k < st->node_count; ++k) {
		if ((int)k == idx || !st->nodes[k].online)
			continue;
		for (c = 0U; c < st->node_client_cnt[k]; ++c) {
			const struct zmesh_remote_sta *rs = &st->node_clients[k][c];

			if (memcmp(rs->info.mac, cli->mac, 6U) == 0 &&
			    rs->assoc_ms != 0 && rs->assoc_ms > since) {
				owner = st->nodes[k].al_mac;
				bssid = rs->info.bssid;
			}
		}
	}
	if (!owner)
		return false;
	build_host_api(st, &hapi);
	memset(&ract, 0, sizeof(ract));
	ract.kind = ZMESH_ACT_ROAM_FLUSH;
	memcpy(ract.sta_mac, cli->mac, 6U);
	memcpy(ract.new_owner_al, owner, 6U);
	memcpy(ract.target_bssid, bssid, 6U);
	(void)zmeshd_ir_exec_action(&st->ir, &hapi, &st->nodes[idx], &ract);
	return true;
}

/*
 * When the client associated, as far as the report tells it; called before the
 * age goes into the slot. An age that does not grow (some agents always send
 * the same) must not make the association younger, only a smaller one does.
 */
static void note_assoc_ms(struct zmesh_remote_sta *slot, const struct zmesh_client_ir *cli,
			  uint64_t now_ms)
{
	const int64_t t = (int64_t)now_ms - (int64_t)cli->online_sec * 1000;

	if (slot->assoc_ms == 0) {
		if (cli->online_sec > 0U || cli->source_bit == ZMESH_CLI_SRC_1905_ASSOC)
			slot->assoc_ms = t;
	} else if (cli->online_sec > 0U &&
		   (cli->online_sec < slot->info.online_sec || t < slot->assoc_ms)) {
		slot->assoc_ms = t;
	}
}

ZMESH_NOINLINE
ZMESHD_FUNC void host_report_client(void *host_ctx, const uint8_t node_al[6],
			       const struct zmesh_client_ir *cli)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	struct zmesh_client_ir clean_cli;
	int idx;
	size_t k;
	uint8_t c, cnt;
	uint64_t now_ms;
	bool is_oem, is_wired;
	struct zmesh_remote_sta *slot = NULL;
	char prev_hostname[64] = "";
	char prev_ip[46] = "";
	uint16_t prev_roam_cnt = 0U;
	uint8_t prev_owner_al[6] = { 0, 0, 0, 0, 0, 0 };
	uint8_t prev_bssid[6] = { 0, 0, 0, 0, 0, 0 };
	bool roamed_cross_node = false;

	if (!st || !node_al || !cli || zmesh_mac_is_zero(cli->mac))
		return;
	idx = find_node_idx(st, node_al);
	if (idx < 0)
		return;

	clean_cli = *cli;
	cli = &clean_cli;
	now_ms = zmesh_mono_ms();
	is_oem = (cli->source_bit & (ZMESH_CLI_SRC_OEM_WIFI | ZMESH_CLI_SRC_OEM_WIRED)) != 0U;
	is_wired = ((cli->source_bit & ZMESH_CLI_SRC_OEM_WIRED) != 0U) ||
		   (strcmp(cli->conn_type, "wired") == 0);

	/* Drop bogus/unverified wireless BSSIDs before updating roam state or client table */
	if (!is_wired && !zmesh_mac_is_zero(clean_cli.bssid)) {
		if (!zmesh_is_verified_unicast_bssid(clean_cli.bssid)) {
			memset(clean_cli.bssid, 0, 6U);
			st->roam.unknown_bssid_dropped++;
		} else if (clean_cli.source_bit == ZMESH_CLI_SRC_1905_METRICS &&
			   node_has_verified_radio_bssids(&st->nodes[idx]) &&
			   !node_matches_radio_bssid(&st->nodes[idx], clean_cli.bssid)) {
			memset(clean_cli.bssid, 0, 6U);
			st->roam.unknown_bssid_dropped++;
		}
	}

	/* An association the node has not aged out yet, the client is elsewhere */
	if (cli->source_bit == ZMESH_CLI_SRC_1905_ASSOC && !is_wired && cli->signal_dbm == 0 &&
	    cli->online_sec > 0U && assoc_is_leftover(st, idx, cli, now_ms))
		return;

	/* Cross-node ghost STA preemption (FG-ZRM-02, M1-T5) */
	if (!is_wired) {
		for (k = 0U; k < st->node_count; ++k) {
			uint8_t j = 0U;
			if ((int)k == idx)
				continue;
			while (j < st->node_client_cnt[k]) {
				struct zmesh_remote_sta *old_s = &st->node_clients[k][j];
				if (memcmp(old_s->info.mac, cli->mac, 6U) == 0) {
					if (old_s->info.hostname[0] && !prev_hostname[0])
						(void)snprintf(prev_hostname, sizeof(prev_hostname),
							       "%s", old_s->info.hostname);
					if (old_s->info.ip[0] && !prev_ip[0])
						(void)snprintf(prev_ip, sizeof(prev_ip),
							       "%s", old_s->info.ip);
					if (old_s->info.roam_count > prev_roam_cnt)
						prev_roam_cnt = old_s->info.roam_count;
					memcpy(prev_owner_al, st->nodes[k].al_mac, 6U);
					memcpy(prev_bssid, old_s->info.bssid, 6U);
					roamed_cross_node = true;

					if (j + 1U < st->node_client_cnt[k]) {
						memmove(&st->node_clients[k][j],
							&st->node_clients[k][j + 1U],
							(size_t)(st->node_client_cnt[k] - j - 1U) *
							sizeof(st->node_clients[k][0]));
					}
					st->node_client_cnt[k]--;
				} else {
					j++;
				}
			}
		}
		{
			uint8_t lc = 0U;
			while (lc < st->local_hapd.client_count) {
				if (memcmp(st->local_hapd.clients[lc].mac, cli->mac, 6U) == 0) {
					int8_t loc_sig = st->local_hapd.clients[lc].signal_dbm;
					int8_t rem_sig = zmesh_sanitize_rssi_dbm(
						(int)cli->signal_dbm,
						(int)st->nodes[idx].rssi_offset_db);
					/* If local AP is healthy and remote report is a weak ghost, flush remote instead! */
					if (loc_sig != 0 && rem_sig != ZMESH_RSSI_INVALID &&
					    ((rem_sig <= -80 && (int)loc_sig >= (int)rem_sig + 10) ||
					     (rem_sig <= -70 && (int)loc_sig >= (int)rem_sig + 15))) {
						if (st->nodes[idx].online) {
							struct zmesh_mod_host_api hapi;
							struct zmesh_action_ir ract;
							build_host_api(st, &hapi);
							memset(&ract, 0, sizeof(ract));
							ract.kind = ZMESH_ACT_ROAM_FLUSH;
							memcpy(ract.sta_mac, cli->mac, 6U);
							memcpy(ract.new_owner_al, st->net.local_mac, 6U);
							memcpy(ract.target_bssid, st->local_hapd.clients[lc].bssid, 6U);
							(void)zmeshd_ir_exec_action(&st->ir, &hapi,
										    &st->nodes[idx], &ract);
						}
						return;
					}
					if (!roamed_cross_node) {
						memcpy(prev_owner_al, st->net.local_mac, 6U);
						memcpy(prev_bssid, st->local_hapd.clients[lc].bssid, 6U);
						roamed_cross_node = true;
					}
					if (lc + 1U < st->local_hapd.client_count) {
						memmove(&st->local_hapd.clients[lc],
							&st->local_hapd.clients[lc + 1U],
							(size_t)(st->local_hapd.client_count - lc - 1U) *
							sizeof(st->local_hapd.clients[0]));
					}
					st->local_hapd.client_count--;
				} else {
					lc++;
				}
			}
		}
	}

	cnt = st->node_client_cnt[idx];
	for (c = 0U; c < cnt && c < ZMESH_MAX_REMOTE_CLIENTS; ++c) {
		if (memcmp(st->node_clients[idx][c].info.mac, cli->mac, 6U) == 0) {
			slot = &st->node_clients[idx][c];
			break;
		}
	}

	if (slot) {
		struct zmesh_client_ir *dst = &slot->info;
		struct zmesh_sta_track_entry *tr =
			zmeshd_roam_observe_sta(&st->roam, node_al,
						st->nodes[idx].rssi_offset_db, cli,
						st->roam_cfg.roam_rssi_2g,
						st->roam_cfg.roam_rssi_5g, now_ms);
		bool has_valid_rssi = (cli->signal_dbm != 0 &&
				       zmesh_sanitize_rssi_dbm((int)cli->signal_dbm,
							       (int)st->nodes[idx].rssi_offset_db) !=
					       ZMESH_RSSI_INVALID);
		bool same_node_band_roam = (!is_wired &&
					    !(tr && tr->is_mlo_active) &&
					    zmesh_is_verified_unicast_bssid(dst->bssid) &&
					    zmesh_is_verified_unicast_bssid(cli->bssid) &&
					    memcmp(dst->bssid, cli->bssid, 6U) != 0 &&
					    (cli->source_bit != ZMESH_CLI_SRC_1905_METRICS ||
					     has_valid_rssi));
		uint8_t old_bss_local[6];

		if (same_node_band_roam)
			memcpy(old_bss_local, dst->bssid, 6U);

		slot->last_seen_ms = now_ms;
		if ((cli->source_bit & ZMESH_CLI_SRC_1905_METRICS) != 0U)
			slot->metrics_ms = now_ms;
		slot->source_mask |= cli->source_bit;
		dst->source_bit |= cli->source_bit;

		if (is_oem) {
			if (cli->conn_type[0])
				copy_field(dst->conn_type, sizeof(dst->conn_type), cli->conn_type);
			if (cli->band[0])
				copy_field(dst->band, sizeof(dst->band), cli->band);
			copy_field(dst->port_label, sizeof(dst->port_label), cli->port_label);
			if (cli->source_bit & ZMESH_CLI_SRC_OEM_WIRED) {
				memcpy(dst->bssid, cli->bssid, 6U);
				copy_field(dst->vap_role, sizeof(dst->vap_role), cli->vap_role);
			} else {
				if (!zmesh_mac_is_zero(cli->bssid))
					memcpy(dst->bssid, cli->bssid, 6U);
				if (cli->vap_role[0])
					copy_field(dst->vap_role, sizeof(dst->vap_role), cli->vap_role);
			}
		} else {
			if (!zmesh_mac_is_zero(cli->bssid))
				memcpy(dst->bssid, cli->bssid, 6U);
			if (cli->conn_type[0] && !dst->conn_type[0])
				copy_field(dst->conn_type, sizeof(dst->conn_type), cli->conn_type);
			if (cli->band[0] &&
			    (same_node_band_roam || !dst->band[0] ||
			     (slot->source_mask &
			      (ZMESH_CLI_SRC_OEM_WIFI | ZMESH_CLI_SRC_OEM_WIRED)) == 0U))
				copy_field(dst->band, sizeof(dst->band), cli->band);
			if (cli->vap_role[0] && !dst->vap_role[0])
				copy_field(dst->vap_role, sizeof(dst->vap_role), cli->vap_role);
			if (cli->port_label[0] && !dst->port_label[0])
				copy_field(dst->port_label, sizeof(dst->port_label), cli->port_label);
		}

		if (cli->ip[0])
			copy_field(dst->ip, sizeof(dst->ip), cli->ip);
		else if (prev_ip[0] && !dst->ip[0])
			copy_field(dst->ip, sizeof(dst->ip), prev_ip);
		if (cli->hostname[0])
			copy_field(dst->hostname, sizeof(dst->hostname), cli->hostname);
		else if (prev_hostname[0] && !dst->hostname[0])
			copy_field(dst->hostname, sizeof(dst->hostname), prev_hostname);
		if (cli->phy_mode[0])
			copy_field(dst->phy_mode, sizeof(dst->phy_mode), cli->phy_mode);
		{
			int8_t san = zmesh_sanitize_rssi_dbm((int)cli->signal_dbm,
							     (int)st->nodes[idx].rssi_offset_db);
			if (san != ZMESH_RSSI_INVALID) {
				dst->signal_dbm = san;
				slot->signal_ms = now_ms;
			} else if (same_node_band_roam) {
				/* Those were of the other radio */
				dst->signal_dbm = 0;
				dst->tx_mbps = 0U;
				dst->rx_mbps = 0U;
			}
		}
		if (cli->tx_mbps > 0U)
			dst->tx_mbps = cli->tx_mbps;
		if (cli->rx_mbps > 0U)
			dst->rx_mbps = cli->rx_mbps;
		note_assoc_ms(slot, cli, now_ms);
		if (cli->online_sec > 0U)
			dst->online_sec = cli->online_sec;

		if (roamed_cross_node) {
			dst->roam_count = (uint16_t)(prev_roam_cnt + 1U);
			handle_logical_sta_roam(st, cli->mac, prev_owner_al, prev_bssid,
						node_al, dst->bssid, now_ms);
		} else if (same_node_band_roam) {
			dst->roam_count++;
			handle_logical_sta_roam(st, cli->mac, node_al, old_bss_local,
						node_al, dst->bssid, now_ms);
		}
		return;
	}

	if (cnt < ZMESH_MAX_REMOTE_CLIENTS) {
		slot = &st->node_clients[idx][cnt];
		st->node_client_cnt[idx] = (uint8_t)(cnt + 1U);
	} else {
		uint8_t oldest = 0U;
		for (c = 1U; c < ZMESH_MAX_REMOTE_CLIENTS; ++c) {
			if (st->node_clients[idx][c].last_seen_ms <
			    st->node_clients[idx][oldest].last_seen_ms)
				oldest = c;
		}
		slot = &st->node_clients[idx][oldest];
	}

	memset(slot, 0, sizeof(*slot));
	slot->info = *cli;
	{
		int8_t san = zmesh_sanitize_rssi_dbm((int)cli->signal_dbm,
						     (int)st->nodes[idx].rssi_offset_db);
		slot->info.signal_dbm = (san != ZMESH_RSSI_INVALID) ? san : 0;
	}
	if (!slot->info.conn_type[0])
		(void)snprintf(slot->info.conn_type, sizeof(slot->info.conn_type), "wifi");
	if (prev_hostname[0] && !slot->info.hostname[0])
		copy_field(slot->info.hostname, sizeof(slot->info.hostname), prev_hostname);
	if (prev_ip[0] && !slot->info.ip[0])
		copy_field(slot->info.ip, sizeof(slot->info.ip), prev_ip);
	slot->last_seen_ms = now_ms;
	slot->signal_ms = now_ms;
	if ((cli->source_bit & ZMESH_CLI_SRC_1905_METRICS) != 0U)
		slot->metrics_ms = now_ms;
	slot->source_mask = cli->source_bit;
	note_assoc_ms(slot, cli, now_ms);
	(void)zmeshd_roam_observe_sta(&st->roam, node_al,
				      st->nodes[idx].rssi_offset_db, cli,
				      st->roam_cfg.roam_rssi_2g,
				      st->roam_cfg.roam_rssi_5g, now_ms);

	if (roamed_cross_node) {
		slot->info.roam_count = (uint16_t)(prev_roam_cnt + 1U);
		handle_logical_sta_roam(st, cli->mac, prev_owner_al, prev_bssid,
					node_al, slot->info.bssid, now_ms);
	}
}

/*
 * Fresh signal, rates and band of a station. Not a roam: only refreshed on the
 * node that has it, or added there when nobody has it.
 */
ZMESH_NOINLINE
static void host_update_client(void *host_ctx, const uint8_t node_al[6],
			       const struct zmesh_client_ir *cli)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	struct zmesh_client_ir upd;
	size_t k;
	uint8_t c;
	int idx;

	if (!st || !node_al || !cli || zmesh_mac_is_zero(cli->mac))
		return;
	idx = find_node_idx(st, node_al);
	if (idx < 0)
		return;
	for (c = 0U; c < st->local_hapd.client_count; ++c)
		if (memcmp(st->local_hapd.clients[c].mac, cli->mac, 6U) == 0)
			return;
	for (k = 0U; k < st->node_count; ++k)
		for (c = 0U; (int)k != idx && c < st->node_client_cnt[k]; ++c)
			if (memcmp(st->node_clients[k][c].info.mac, cli->mac, 6U) == 0)
				return;
	upd = *cli;
	if (!zmesh_is_verified_unicast_bssid(upd.bssid))
		memset(upd.bssid, 0, sizeof(upd.bssid));
	for (c = 0U; c < st->node_client_cnt[idx]; ++c) {
		struct zmesh_client_ir *dst = &st->node_clients[idx][c].info;

		if (memcmp(dst->mac, upd.mac, 6U) != 0)
			continue;
		/* On another radio of the node now: signal and rates start again */
		if ((!zmesh_mac_is_zero(upd.bssid) && memcmp(dst->bssid, upd.bssid, 6U) != 0) ||
		    (upd.band[0] && dst->band[0] && strcmp(dst->band, upd.band) != 0)) {
			dst->signal_dbm = 0;
			dst->tx_mbps = 0U;
			dst->rx_mbps = 0U;
		}
		if (!zmesh_mac_is_zero(upd.bssid))
			memcpy(dst->bssid, upd.bssid, 6U);
		if (upd.band[0])
			copy_field(dst->band, sizeof(dst->band), upd.band);
		/* What the caller does not say stays */
		if (!upd.port_label[0])
			copy_field(upd.port_label, sizeof(upd.port_label), dst->port_label);
		break;
	}
	host_report_client(st, node_al, &upd);
}

static void host_prune_node_clients(void *host_ctx, const uint8_t node_al[6],
				    uint8_t source_mask, uint64_t min_seen_ms)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	int idx;
	uint8_t c = 0U;

	if (!st || !node_al)
		return;
	idx = find_node_idx(st, node_al);
	if (idx < 0)
		return;

	while (c < st->node_client_cnt[idx]) {
		struct zmesh_remote_sta *sta = &st->node_clients[idx][c];
		bool match = (source_mask == 0U) || ((sta->source_mask & source_mask) != 0U);

		if (match && sta->last_seen_ms < min_seen_ms) {
			uint8_t rem = (uint8_t)(st->node_client_cnt[idx] - c - 1U);
			if (rem > 0U) {
				memmove(&st->node_clients[idx][c],
					&st->node_clients[idx][c + 1U],
					(size_t)rem * sizeof(st->node_clients[idx][0]));
			}
			st->node_client_cnt[idx]--;
		} else {
			c++;
		}
	}
}

static void host_drop_client(void *host_ctx, const uint8_t node_al[6],
			     const uint8_t sta_mac[6], uint8_t source_mask)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	int idx;
	uint8_t c;

	if (!st || !node_al || !sta_mac)
		return;
	idx = find_node_idx(st, node_al);
	if (idx < 0)
		return;
	for (c = 0U; c < st->node_client_cnt[idx]; ++c) {
		struct zmesh_remote_sta *sta = &st->node_clients[idx][c];

		if (memcmp(sta->info.mac, sta_mac, 6U) != 0)
			continue;
		if ((sta->source_mask & source_mask) == 0U)
			return;
		sta->source_mask &= (uint8_t)~source_mask;
		if (sta->source_mask != 0U)
			return;
		st->node_client_cnt[idx]--;
		memmove(sta, sta + 1,
			(size_t)(st->node_client_cnt[idx] - c) * sizeof(*sta));
		return;
	}
}

ZMESHD_FUNC uint16_t host_next_mid(void *host_ctx)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;

	if (!st)
		return 1U;
	if (++st->mid_seq == 0U)
		st->mid_seq = 1U;
	return st->mid_seq;
}

ZMESHD_FUNC void build_host_api(struct zmeshd_state *st, struct zmesh_mod_host_api *host)
{
	uint64_t now_ms = zmesh_mono_ms();

	memset(host, 0, sizeof(*host));
	memcpy(host->local_al_mac, st->net.local_mac, 6U);
	(void)snprintf(host->ssid, sizeof(host->ssid), "%s", st->intent.ssid);
	(void)snprintf(host->passphrase, sizeof(host->passphrase), "%s", st->intent.passphrase);
	host->akm_mask = st->intent.akm_mask;

	if (!st->local_ip[0] || now_ms < st->last_ip_refresh_ms ||
	    now_ms - st->last_ip_refresh_ms >= 2000ULL) {
		get_bridge_ipv4(st->bridge, st->local_ip);
		st->last_ip_refresh_ms = now_ms;
	}
	(void)snprintf(host->local_ip, sizeof(host->local_ip), "%s", st->local_ip);

	host->now_ms = now_ms;
	host->pairing_open = (now_ms < st->pair_until_ms);
	host->host_ctx = st;

	host->send_l2 = host_send_l2;
	host->send_cmdu_frag = host_send_cmdu_frag;
	host->send_autocfg_resp = host_send_autocfg_resp;
	host->send_ctrl_topo_resp = host_send_ctrl_topo_resp;
	host->send_topo_query = host_send_topo_query;
	host->find_or_add_node = host_find_or_add_node;
	host->find_node = host_find_node;
	host->report_client = host_report_client;
	host->prune_node_clients = host_prune_node_clients;
	host->drop_client = host_drop_client;
	host->update_client = host_update_client;
	host->next_mid = host_next_mid;
	host->get_node_cred = host_get_node_cred;
	host->is_node_unbound = host_is_node_unbound;
	if (st->on_wids_report_fn)
		host->report_wids = (void (*)(void *, const uint8_t *, const void *))st->on_wids_report_fn;

	(void)snprintf(host->bridge_if, sizeof(host->bridge_if), "%.31s", st->bridge);
	host->is_agent_role = (st->role == ZMESH_ROLE_AGENT);
	host->split_band = st->intent.split_band;
	(void)snprintf(host->ssid_5g, sizeof(host->ssid_5g), "%s", st->intent.ssid_5g);
	(void)snprintf(host->passphrase_5g, sizeof(host->passphrase_5g), "%s", st->intent.passphrase_5g);
	host->akm_mask_5g = st->intent.akm_mask_5g;
	(void)snprintf(host->ssid_5gh, sizeof(host->ssid_5gh), "%s", st->intent.ssid_5gh);
	(void)snprintf(host->passphrase_5gh, sizeof(host->passphrase_5gh), "%s", st->intent.passphrase_5gh);
	host->akm_mask_5gh = st->intent.akm_mask_5gh;
	fronthaul_rebuild(st);
	host->is_controller = (st->role == ZMESH_ROLE_CONTROLLER);
	/* No table, no ACD answers: with zte_acd off the queries are ignored */
	host->fronthaul = st->fh_cfg.zte_acd ? &st->fh : NULL;
#ifndef ZMESH_NO_WSC
	host->peer_admitted = host_peer_admitted;
#endif
	host->run_dir = st->run_dir;
	host->conf_gen = st->conf_gen;
	host->fttr_master = st->fttr_master;
	host->mgmt_only = st->mgmt_only;
	host->mesh_enabled = !st->mgmt_only;
	if (st->mgmt_only) {
		host->is_controller = false;
		host->fronthaul = NULL;
	}
}

/* ---- L0 Datapath Callbacks ---- */

ZMESHD_FUNC bool dp_should_ignore_mac(const uint8_t mac[6], void *ctx)
{
	const struct zmeshd_state *st = (const struct zmeshd_state *)ctx;
	size_t i;
	uint8_t r;

	if (!st || !mac)
		return false;
	if (!zmesh_mac_is_zero(st->net.local_mac) &&
	    memcmp(mac, st->net.local_mac, 6U) == 0)
		return true;
	for (r = 0U; r < ZMESHD_LOCAL_MAX_VAPS; ++r) {
		if (st->local_hapd.radios[r].present &&
		    !zmesh_mac_is_zero(st->local_hapd.radios[r].bssid) &&
		    memcmp(mac, st->local_hapd.radios[r].bssid, 6U) == 0)
			return true;
	}
	for (i = 0U; i < st->node_count; ++i) {
		if (memcmp(mac, st->nodes[i].al_mac, 6U) == 0)
			return true;
		for (r = 0U; r < st->nodes[i].radio_count && r < ZMESH_MAX_RADIOS; ++r) {
			if ((!zmesh_mac_is_zero(st->nodes[i].radios[r].bssid) &&
			     memcmp(mac, st->nodes[i].radios[r].bssid, 6U) == 0) ||
			    (!zmesh_mac_is_zero(st->nodes[i].radios[r].ruid) &&
			     memcmp(mac, st->nodes[i].radios[r].ruid, 6U) == 0))
				return true;
		}
	}
	return false;
}

static void broadcast_remote_roam_flush(struct zmeshd_state *st,
					const uint8_t sta_mac[6],
					const uint8_t new_bssid[6])
{
	struct zmesh_mod_host_api hapi;
	struct zmesh_action_ir ract;
	size_t i;

	if (!st || !sta_mac || zmesh_mac_is_zero(sta_mac))
		return;
	build_host_api(st, &hapi);
	memset(&ract, 0, sizeof(ract));
	ract.kind = ZMESH_ACT_ROAM_FLUSH;
	memcpy(ract.sta_mac, sta_mac, 6U);
	memcpy(ract.new_owner_al, st->net.local_mac, 6U);
	if (new_bssid && !zmesh_mac_is_zero(new_bssid))
		memcpy(ract.target_bssid, new_bssid, 6U);
	for (i = 0U; i < st->node_count && i < ZMESH_MAX_NODES; ++i) {
		if (!st->nodes[i].online)
			continue;
		if (strcmp(st->nodes[i].proto_id, "zmesh_ext") != 0)
			continue;
		(void)zmeshd_ir_exec_action(&st->ir, &hapi, &st->nodes[i], &ract);
	}
}

ZMESHD_FUNC void dp_on_port_roam(const uint8_t sta_mac[6],
			    uint32_t old_ifindex, const char *old_ifname,
			    uint32_t new_ifindex, const char *new_ifname,
			    void *ctx)
{
	struct zmeshd_state *st = (struct zmeshd_state *)ctx;
	char sta_s[18];
	int hooks;

	(void)old_ifindex;
	(void)new_ifindex;
	if (!st || !sta_mac)
		return;
	zmesh_format_mac(sta_mac, sta_s);
	st->roam_events++;
	(void)snprintf(st->last_roam_mac, sizeof(st->last_roam_mac), "%.17s", sta_s);
	st->last_roam_ms = zmesh_mono_ms();
	if (old_ifname && new_ifname && old_ifname[0] && new_ifname[0] &&
	    strcmp(old_ifname, new_ifname) != 0)
		zmeshd_roam_on_datapath_roam(&st->roam, sta_mac, st->last_roam_ms);
	if (old_ifname && old_ifname[0] &&
	    (!new_ifname || strcmp(old_ifname, new_ifname) != 0)) {
		size_t vi;
		for (vi = 0U; vi < ZMESHD_LOCAL_MAX_VAPS; ++vi) {
			if (st->local_hapd.vaps[vi].active &&
			    strcmp(st->local_hapd.vaps[vi].ifname, old_ifname) == 0) {
				(void)zmeshd_local_hapd_del_client(&st->local_hapd,
								   old_ifname, NULL, sta_mac);
				break;
			}
		}
	}
	if (new_ifname && new_ifname[0] &&
	    (!old_ifname || strcmp(old_ifname, new_ifname) != 0)) {
		size_t vi;
		for (vi = 0U; vi < ZMESHD_LOCAL_MAX_VAPS; ++vi) {
			if (st->local_hapd.vaps[vi].active &&
			    strcmp(st->local_hapd.vaps[vi].ifname, new_ifname) == 0) {
				broadcast_remote_roam_flush(st, sta_mac, NULL);
				break;
			}
		}
	}
	hooks = run_roam_hooks(st, sta_s, "", old_ifname, new_ifname);
	if (hooks > 0)
		st->roam_hooks_ran += (uint64_t)hooks;
}

ZMESH_NOINLINE
ZMESHD_FUNC void on_local_hapd_sta_ev(const uint8_t sta_mac[6],
				 const uint8_t bssid[6],
				 const char *ifname,
				 bool connected,
				 void *ctx)
{
	struct zmeshd_state *st = (struct zmeshd_state *)ctx;
	size_t k;
	uint8_t c;

	if (!st || !sta_mac || zmesh_mac_is_zero(sta_mac))
		return;

	if (connected) {
		uint8_t prev_owner_al[6] = { 0, 0, 0, 0, 0, 0 };
		uint8_t prev_bssid[6]    = { 0, 0, 0, 0, 0, 0 };
		bool roamed = false;

		for (k = 0U; k < st->node_count; ++k) {
			uint8_t j = 0U;
			while (j < st->node_client_cnt[k]) {
				if (memcmp(st->node_clients[k][j].info.mac, sta_mac, 6U) == 0) {
					memcpy(prev_owner_al, st->nodes[k].al_mac, 6U);
					memcpy(prev_bssid, st->node_clients[k][j].info.bssid, 6U);
					roamed = true;
					if (j + 1U < st->node_client_cnt[k]) {
						memmove(&st->node_clients[k][j],
							&st->node_clients[k][j + 1U],
							(size_t)(st->node_client_cnt[k] - j - 1U) *
							sizeof(st->node_clients[k][0]));
					}
					st->node_client_cnt[k]--;
				} else {
					j++;
				}
			}
		}
		for (c = 0U; c < st->local_hapd.client_count; ++c) {
			if (memcmp(st->local_hapd.clients[c].mac, sta_mac, 6U) == 0) {
				if (!zmesh_mac_is_zero(st->local_hapd.clients[c].bssid) &&
				    memcmp(st->local_hapd.clients[c].bssid, bssid, 6U) != 0) {
					memcpy(prev_owner_al, st->net.local_mac, 6U);
					memcpy(prev_bssid, st->local_hapd.clients[c].bssid, 6U);
					roamed = true;
				}
				memcpy(st->local_hapd.clients[c].bssid, bssid, 6U);
				break;
			}
		}
		if (c == st->local_hapd.client_count &&
		    st->local_hapd.client_count < ZMESHD_LOCAL_MAX_STAS) {
			struct zmesh_client_ir *nc = &st->local_hapd.clients[st->local_hapd.client_count++];
			memset(nc, 0, sizeof(*nc));
			memcpy(nc->mac, sta_mac, 6U);
			memcpy(nc->bssid, bssid, 6U);
			(void)snprintf(nc->conn_type, sizeof(nc->conn_type), "wifi");
			nc->source_bit = ZMESH_CLI_SRC_LOCAL_HAPD;
		}
		if (roamed) {
			uint32_t new_idx = (ifname && ifname[0]) ? if_nametoindex(ifname) : 0U;
			if (new_idx > 0U)
				zmeshd_datapath_record_sta_port(&st->dp, sta_mac, new_idx, ifname,
								zmesh_mono_ms());
			handle_logical_sta_roam(st, sta_mac, prev_owner_al, prev_bssid,
						st->net.local_mac, bssid, zmesh_mono_ms());
		} else {
			/* Always evict remote ghost STA even if node_clients missed fast roam */
			broadcast_remote_roam_flush(st, sta_mac, bssid);
		}
	} else {
		c = 0U;
		while (c < st->local_hapd.client_count) {
			if (memcmp(st->local_hapd.clients[c].mac, sta_mac, 6U) == 0 &&
			    (zmesh_mac_is_zero(bssid) ||
			     memcmp(st->local_hapd.clients[c].bssid, bssid, 6U) == 0)) {
				if (c + 1U < st->local_hapd.client_count) {
					memmove(&st->local_hapd.clients[c],
						&st->local_hapd.clients[c + 1U],
						(size_t)(st->local_hapd.client_count - c - 1U) *
						sizeof(st->local_hapd.clients[0]));
				}
				st->local_hapd.client_count--;
			} else {
				c++;
			}
		}
	}
}

ZMESHD_FUNC void on_local_hapd_btm_resp(const uint8_t sta_mac[6],
				   const uint8_t src_bssid[6],
				   uint8_t status_code,
				   const uint8_t target_bssid[6],
				   void *ctx)
{
	struct zmeshd_state *st = (struct zmeshd_state *)ctx;

	(void)src_bssid;
	if (!st || !sta_mac)
		return;
	zmeshd_roam_on_btm_report(&st->roam, sta_mac, status_code,
				  target_bssid, zmesh_mono_ms());
}

ZMESHD_FUNC void on_local_hapd_beacon_resp(const uint8_t sta_mac[6], uint8_t token,
				      uint8_t mode, const uint8_t bssid[6],
				      uint8_t rcpi, void *ctx)
{
	struct zmeshd_state *st = (struct zmeshd_state *)ctx;

	zmeshd_roam_on_beacon_report(&st->roam, sta_mac, token, mode, bssid, rcpi,
				     zmesh_mono_ms());
}

static uint8_t roam_request_beacon(void *ctx, const uint8_t sta_mac[6],
				   const uint8_t bssid[6], uint8_t op_class,
				   uint8_t channel, const char *ssid)
{
	struct zmeshd_state *st = (struct zmeshd_state *)ctx;
	uint8_t token = 0U;

	if (zmeshd_local_hapd_req_beacon(&st->local_hapd, sta_mac, bssid,
					 op_class, channel, ssid, &token) != ZMESH_OK)
		return 0U;
	return token;
}

/* ---- M2: Global 802.11k Neighbor Report Synthesis & 3s Debounced Push ---- */

ZMESHD_FUNC uint32_t nr_crc32_step(uint32_t crc, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	size_t i;
	int b;

	for (i = 0U; i < len; ++i) {
		crc ^= (uint32_t)p[i];
		for (b = 0; b < 8; ++b)
			crc = (crc & 1U) ? ((crc >> 1) ^ 0xEDB88320U) : (crc >> 1);
	}
	return crc;
}

ZMESHD_FUNC const char *effective_radio_ssid(const struct zmeshd_state *st,
					const struct zmesh_radio_ir *r)
{
	if (r->ssid[0])
		return r->ssid;
	if (st->roam_cfg.smart_connect && st->intent.ssid[0])
		return st->intent.ssid;
	return "";
}

/*
 * This unit's APs for the topology response, which has room for
 * ZMESH_MAX_RADIOS: those of the main Wi-Fi first, then guest and others
 */
ZMESHD_FUNC size_t topo_local_radios(struct zmeshd_state *st)
{
	const struct zmesh_intent_ir *in = &st->intent;
	size_t n = 0U;
	uint8_t pass, r;

	for (pass = 0U; pass < 2U; ++pass)
		for (r = 0U; r < ZMESHD_LOCAL_MAX_VAPS && n < ZMESH_MAX_RADIOS; ++r) {
			const struct zmesh_radio_ir *rad = &st->local_hapd.radios[r];
			bool main_ap = strcmp(rad->ssid, in->ssid) == 0 ||
				       (in->split_band && rad->band != 0U && rad->ssid[0] &&
					(strcmp(rad->ssid, in->ssid_5g) == 0 ||
					 strcmp(rad->ssid, in->ssid_5gh) == 0));

			if (rad->present && !rad->disabled && main_ap == (pass == 0U))
				st->topo_radios[n++] = *rad;
		}
	return n;
}

static bool nr_cand_already_listed(const struct zmesh_nr_entry_ir *list,
				   size_t cnt, const uint8_t bssid[6])
{
	size_t i;
	for (i = 0U; i < cnt; ++i) {
		if (memcmp(list[i].bssid, bssid, 6U) == 0)
			return true;
	}
	return false;
}

static void nr_try_append_radio(const struct zmeshd_state *st,
				const struct zmesh_radio_ir *r,
				bool node_has_11r,
				const uint8_t *exclude_bssid,
				const char *require_ssid,
				uint8_t want_high_band,
				struct zmesh_nr_entry_ir *out,
				size_t max_out,
				size_t *cnt_io)
{
	const char *cssid;
	bool is_high, is_he, md_11r;
	struct zmesh_nr_entry_ir *dst;

	if (*cnt_io >= max_out || !r->present || r->disabled || r->channel == 0U)
		return;
	if (!r->bssid_verified || !zmesh_is_verified_unicast_bssid(r->bssid))
		return;
	if (exclude_bssid && memcmp(r->bssid, exclude_bssid, 6U) == 0)
		return;
	cssid = effective_radio_ssid(st, r);
	if (!cssid[0])
		return;
	if (require_ssid && strcmp(cssid, require_ssid) != 0)
		return;
	is_high = (r->band >= 1U);
	if ((want_high_band != 0U) != is_high)
		return;
	if (nr_cand_already_listed(out, *cnt_io, r->bssid))
		return;

	dst = &out[*cnt_io];
	memset(dst, 0, sizeof(*dst));
	memcpy(dst->bssid, r->bssid, 6U);
	(void)snprintf(dst->ssid, sizeof(dst->ssid), "%s", cssid);
	dst->band     = r->band;
	dst->channel  = r->channel;
	dst->bw_mhz   = r->bw_mhz;
	dst->op_class = zmesh_calc_global_opclass(r->band, r->channel, r->bw_mhz);
	is_he  = (!r->htmode[0] || strncmp(r->htmode, "HE", 2U) == 0 ||
		  strncmp(r->htmode, "EHT", 3U) == 0);
	md_11r = (st->effective_11r && node_has_11r);
	if (zmesh_build_11k_nr_body(r->bssid, r->band, r->channel, r->bw_mhz,
				    is_he, md_11r, false, 0U,
				    NULL, 0U, dst->nr_hex26, sizeof(dst->nr_hex26)) != 13U)
		return;
	(void)zmesh_build_11k_nr_body(r->bssid, r->band, r->channel, r->bw_mhz,
				      is_he, md_11r, true, 0xFFU,
				      NULL, 0U, dst->btm_hex32, sizeof(dst->btm_hex32));
	(*cnt_io)++;
}

ZMESH_NOINLINE
static size_t zmeshd_synthesize_nr_for_radio(const struct zmeshd_state *st,
					     const uint8_t self_bssid[6],
					     const char *self_ssid,
					     uint8_t self_band,
					     struct zmesh_nr_entry_ir *out,
					     size_t max_out,
					     uint32_t *hash_out)
{
	size_t cnt = 0U, i;
	uint8_t pass, r;
	uint32_t crc = 0xFFFFFFFFU;

	(void)self_band;
	if (!st || !out || max_out == 0U || !self_ssid || !self_ssid[0]) {
		if (hash_out)
			*hash_out = 1U;
		return 0U;
	}

	/* Pass 0: 5G/6G same-SSID candidates first (R-RM030); Pass 1: 2.4G fallback */
	for (pass = 0U; pass < 2U; ++pass) {
		uint8_t want_high = (pass == 0U) ? 1U : 0U;
		for (r = 0U; r < ZMESHD_LOCAL_MAX_VAPS; ++r) {
			nr_try_append_radio(st, &st->local_hapd.radios[r], true,
					    self_bssid, self_ssid, want_high,
					    out, max_out, &cnt);
		}
		for (i = 0U; i < st->node_count; ++i) {
			const struct zmesh_node_ir *nd = &st->nodes[i];
			bool nd_11r;
			if (!nd->online)
				continue;
			nd_11r = node_has_11r(st, nd);
			for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
				nr_try_append_radio(st, &nd->radios[r], nd_11r,
						    self_bssid, self_ssid, want_high,
						    out, max_out, &cnt);
			}
		}
	}

	for (i = 0U; i < cnt; ++i) {
		crc = nr_crc32_step(crc, out[i].nr_hex26, 26U);
		crc = nr_crc32_step(crc, out[i].ssid, strlen(out[i].ssid));
	}
	crc ^= 0xFFFFFFFFU;
	if (hash_out)
		*hash_out = crc ? crc : 1U;
	return cnt;
}

ZMESH_NOINLINE
static size_t zmeshd_synthesize_nr_for_node(const struct zmeshd_state *st,
					    const struct zmesh_node_ir *target_nd,
					    struct zmesh_nr_entry_ir *out,
					    size_t max_out,
					    uint32_t *hash_out)
{
	size_t cnt = 0U, i;
	uint8_t tr, pass, r;
	uint32_t crc = 0xFFFFFFFFU;

	for (pass = 0U; pass < 2U; ++pass) {
		uint8_t want_high = (pass == 0U) ? 1U : 0U;
		uint8_t nslots = target_nd->radio_count ? target_nd->radio_count : 1U;
		for (tr = 0U; tr < nslots && tr < ZMESH_MAX_RADIOS; ++tr) {
			const char *req_ssid = (tr < target_nd->radio_count) ?
				effective_radio_ssid(st, &target_nd->radios[tr]) : st->intent.ssid;
			if (!req_ssid[0])
				continue;
			for (r = 0U; r < ZMESHD_LOCAL_MAX_VAPS; ++r)
				nr_try_append_radio(st, &st->local_hapd.radios[r], true,
						    NULL, req_ssid, want_high, out, max_out, &cnt);
			for (i = 0U; i < st->node_count; ++i) {
				const struct zmesh_node_ir *nd = &st->nodes[i];
				bool nd_11r;
				if (!nd->online)
					continue;
				nd_11r = node_has_11r(st, nd);
				for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
					/* Same-node cross-band same-SSID candidates included; module excludes self VAP BSSID */
					nr_try_append_radio(st, &nd->radios[r], nd_11r,
							    NULL, req_ssid, want_high, out, max_out, &cnt);
				}
			}
		}
	}
	for (i = 0U; i < cnt; ++i) {
		crc = nr_crc32_step(crc, out[i].nr_hex26, 26U);
		crc = nr_crc32_step(crc, out[i].ssid, strlen(out[i].ssid));
	}
	crc ^= 0xFFFFFFFFU;
	if (hash_out)
		*hash_out = crc ? crc : 1U;
	return cnt;
}

static uint32_t compute_cluster_nr_topo_sig(const struct zmeshd_state *st)
{
	uint32_t crc = 0xFFFFFFFFU;
	size_t i;
	uint8_t r, flags;

	flags = (uint8_t)((st->roam_cfg.roam_11k ? 1U : 0U) |
			  (st->effective_11r ? 2U : 0U) |
			  (st->roam_cfg.smart_connect ? 4U : 0U));
	crc = nr_crc32_step(crc, &flags, 1U);
	crc = nr_crc32_step(crc, st->intent.ssid, strlen(st->intent.ssid));
	for (r = 0U; r < ZMESHD_LOCAL_MAX_VAPS; ++r) {
		const struct zmesh_radio_ir *rad = &st->local_hapd.radios[r];
		if (!rad->present || rad->disabled || !rad->bssid_verified)
			continue;
		crc = nr_crc32_step(crc, rad->bssid, 6U);
		crc = nr_crc32_step(crc, &rad->channel, 1U);
		crc = nr_crc32_step(crc, rad->ssid, strlen(rad->ssid));
	}
	for (i = 0U; i < st->node_count; ++i) {
		const struct zmesh_node_ir *nd = &st->nodes[i];
		uint8_t on = nd->online ? 1U : 0U;
		crc = nr_crc32_step(crc, nd->al_mac, 6U);
		crc = nr_crc32_step(crc, &on, 1U);
		if (!nd->online)
			continue;
		for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
			const struct zmesh_radio_ir *rad = &nd->radios[r];
			if (!rad->present || rad->disabled || !rad->bssid_verified)
				continue;
			crc = nr_crc32_step(crc, rad->bssid, 6U);
			crc = nr_crc32_step(crc, &rad->channel, 1U);
			crc = nr_crc32_step(crc, rad->ssid, strlen(rad->ssid));
		}
	}
	crc ^= 0xFFFFFFFFU;
	return crc ? crc : 1U;
}

ZMESH_NOINLINE
ZMESHD_FUNC void zmeshd_reconcile_11k_neighbors(struct zmeshd_state *st,
					   uint64_t now_ms, bool force_now)
{
	uint32_t sig;
	uint8_t r;
	size_t i;
	struct zmesh_mod_host_api hapi;

	if (!st || st->role == ZMESH_ROLE_AGENT || !st->roam_cfg.roam_11k)
		return;
	sig = compute_cluster_nr_topo_sig(st);
	if (sig != st->last_topo_nr_sig) {
		st->last_topo_nr_sig = sig;
		st->nr_dirty_since_ms = now_ms;
		st->nr_sync_pending = true;
	}
	if (!force_now) {
		if (!st->nr_sync_pending)
			return;
		if (now_ms >= st->nr_dirty_since_ms &&
		    now_ms - st->nr_dirty_since_ms < ZMESH_NR_DEBOUNCE_MS)
			return;
	}
	st->nr_sync_pending = false;

	/* 1. Push to controller's local hostapd VAPs */
	for (r = 0U; r < ZMESHD_LOCAL_MAX_VAPS; ++r) {
		struct zmesh_radio_ir *rad = &st->local_hapd.radios[r];
		const char *essid;
		uint32_t h = 0U;
		size_t cnt;
		if (!st->local_hapd.vaps[r].active || !rad->present || rad->disabled)
			continue;
		essid = effective_radio_ssid(st, rad);
		cnt = zmeshd_synthesize_nr_for_radio(st, rad->bssid, essid, rad->band,
						     st->nr_scratch, ZMESH_MAX_NR_ENTRIES, &h);
		if (st->local_hapd.vaps[r].last_nr_hash != h) {
			if (zmeshd_local_hapd_sync_neighbors(&st->local_hapd, r,
							     st->nr_scratch, cnt) == ZMESH_OK) {
				st->local_hapd.vaps[r].last_nr_hash = h;
				rad->nr_hash = h;
				st->nr_sync_pushes++;
			}
		}
	}

	/* 2. Push to whitebox / agentless remote nodes supporting ZMESH_ACT_SYNC_NR */
	build_host_api(st, &hapi);
	for (i = 0U; i < st->node_count; ++i) {
		struct zmesh_node_ir *nd = &st->nodes[i];
		uint32_t nh = 0U;
		size_t cnt;
		struct zmesh_action_ir act;
		if (!nd->online)
			continue;
		if (strcmp(nd->proto_id, "owrt_ubus") != 0 &&
		    strcmp(nd->proto_id, "zmesh_ext") != 0)
			continue;
		cnt = zmeshd_synthesize_nr_for_node(st, nd, st->nr_scratch,
						    ZMESH_MAX_NR_ENTRIES, &nh);
		if (nd->nr_pushed_hash != nh) {
			memset(&act, 0, sizeof(act));
			act.kind = ZMESH_ACT_SYNC_NR;
			act.nr_entries = st->nr_scratch;
			act.nr_count   = (uint8_t)cnt;
			if (zmeshd_ir_exec_action(&st->ir, &hapi, nd, &act) == ZMESH_OK) {
				nd->nr_pushed_hash = nh;
				st->nr_sync_pushes++;
			}
		}
	}
}

/* ---- M5: Dynamic roam_11r='auto' Gating, 60s Boot Convergence & FT State Persistence ---- */

#define ZMESH_FT_BOOT_GRACE_MS 60000ULL

ZMESHD_FUNC const char *roam_11r_mode_str(zmesh_11r_mode_t m)
{
	if (m == ZMESH_11R_AUTO)
		return "auto";
	return (m == ZMESH_11R_ON) ? "1" : "0";
}

static bool zmeshd_node_is_closed_mtwifi(const struct zmeshd_state *st,
					 const struct zmesh_node_ir *nd)
{
	uint8_t r;
	size_t pi;

	if (!nd)
		return false;
	for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
		if (nd->radios[r].dialect == ZMESH_DIALECT_MTWIFI_JEDI ||
		    nd->radios[r].dialect == ZMESH_DIALECT_MTWIFI_LOGAN)
			return true;
	}
	if (nd->profile_id[0]) {
		if (strncasecmp(nd->profile_id, "mtwifi", 6U) == 0)
			return true;
		if (st) {
			for (pi = 0U; pi < st->ir.profile_count; ++pi) {
				const struct zmesh_device_profile *pf = &st->ir.profiles[pi];
				if (strcmp(pf->id, nd->profile_id) == 0 &&
				    (pf->dialect == ZMESH_DIALECT_MTWIFI_JEDI ||
				     pf->dialect == ZMESH_DIALECT_MTWIFI_LOGAN))
					return true;
			}
		}
	}
	return false;
}

static bool zmeshd_eval_node_11r_cap(const struct zmeshd_state *st,
				     struct zmesh_node_ir *nd,
				     char *reason_out, size_t reason_sz)
{
	bool is_whitebox = (strcmp(nd->proto_id, "zmesh_ext") == 0 ||
			    strcmp(nd->proto_id, "owrt_ubus") == 0);
	bool has_sae = ((st->intent.akm_mask & ZMESH_AKM_SAE) != 0U);

	if (!is_whitebox) {
		nd->caps_mask &= (uint16_t)~ZMESH_CAP_11R_FT;
		if (reason_out && reason_sz > 0U)
			(void)snprintf(reason_out, reason_sz, "hetero_proto:%.31s",
				       nd->proto_id[0] ? nd->proto_id : "unknown");
		return false;
	}
	if (zmeshd_node_is_closed_mtwifi(st, nd) && has_sae) {
		/* FG-ZRM-20 / M5-T1: Closed-source .dat mtwifi lacks hostapd wildcard R0KH FT-SAE */
		nd->caps_mask &= (uint16_t)~ZMESH_CAP_11R_FT;
		if (reason_out && reason_sz > 0U)
			(void)snprintf(reason_out, reason_sz, "mtwifi_sae_unsupported");
		return false;
	}
	nd->caps_mask |= ZMESH_CAP_11R_FT;
	return true;
}

ZMESH_NOINLINE
ZMESHD_FUNC void zmeshd_load_cluster_ft_state(struct zmeshd_state *st)
{
	FILE *fp;
	char buf[512];
	size_t n;
	bool had_h = false;

	if (!st || !st->cluster_state_path[0])
		return;
	fp = fopen(st->cluster_state_path, "rb");
	if (!fp)
		return;
	n = fread(buf, 1U, sizeof(buf) - 1U, fp);
	(void)fclose(fp);
	buf[n] = '\0';
	if (json_get_bool(buf, "had_hetero_nodes", &had_h))
		st->boot_had_hetero = had_h;
	if (json_get_bool(buf, "zte_ft", &had_h))
		st->zte_ft_used = had_h;
}

ZMESH_NOINLINE
static void zmeshd_write_ft_json_files(struct zmeshd_state *st)
{
	uint16_t mdid = zmeshd_ft_mdid(st);
	char ereason[96], tmp[192];
	FILE *fp;

	if (st->ft_files_persisted &&
	    st->last_persisted_11r == st->effective_11r &&
	    st->last_persisted_hetero == st->has_hetero_11r &&
	    st->last_persisted_mdid == mdid &&
	    st->last_persisted_zte_ft == st->zte_ft_used &&
	    strcmp(st->last_persisted_reason, st->ft_block_reason) == 0)
		return;

	zmesh_json_escape(ereason, sizeof(ereason), st->ft_block_reason);
	if (st->ft_runtime_path[0]) {
		ensure_parent_dir(st->ft_runtime_path);
		(void)snprintf(tmp, sizeof(tmp), "%.159s.tmp", st->ft_runtime_path);
		fp = fopen(tmp, "wb");
		if (fp) {
			fprintf(fp,
				"{\n"
				"  \"effective_11r\": %s,\n"
				"  \"roam_11r_mode\": \"%s\",\n"
				"  \"mdid\": \"%04x\",\n"
				"  \"zte_ft\": %s,\n"
				"  \"has_hetero_nodes\": %s,\n"
				"  \"ft_block_reason\": \"%s\"\n"
				"}\n",
				st->effective_11r ? "true" : "false",
				roam_11r_mode_str(st->roam_cfg.roam_11r_mode),
				(unsigned)mdid,
				st->zte_ft_used ? "true" : "false",
				st->has_hetero_11r ? "true" : "false",
				ereason);
			(void)fclose(fp);
			(void)rename(tmp, st->ft_runtime_path);
		}
	}
	if (st->cluster_state_path[0]) {
		bool persist_hetero = st->has_hetero_11r ||
			(strcmp(st->ft_block_reason, "boot_grace_hetero") == 0);
		ensure_parent_dir(st->cluster_state_path);
		(void)snprintf(tmp, sizeof(tmp), "%.159s.tmp", st->cluster_state_path);
		fp = fopen(tmp, "wb");
		if (fp) {
			fprintf(fp,
				"{\n"
				"  \"had_hetero_nodes\": %s,\n"
				"  \"last_effective_11r\": %s,\n"
				"  \"mdid\": \"%04x\",\n"
				"  \"zte_ft\": %s,\n"
				"  \"ft_block_reason\": \"%s\"\n"
				"}\n",
				persist_hetero ? "true" : "false",
				st->effective_11r ? "true" : "false",
				(unsigned)mdid,
				st->zte_ft_used ? "true" : "false",
				ereason);
			(void)fclose(fp);
			(void)rename(tmp, st->cluster_state_path);
		}
	}
	st->ft_files_persisted = true;
	st->last_persisted_11r = st->effective_11r;
	st->last_persisted_hetero = st->has_hetero_11r;
	st->last_persisted_mdid = mdid;
	st->last_persisted_zte_ft = st->zte_ft_used;
	(void)snprintf(st->last_persisted_reason, sizeof(st->last_persisted_reason),
		       "%s", st->ft_block_reason);
}

static void spawn_local_wifi_sync_nonblocking(const struct zmeshd_state *st)
{
	pid_t pid;

	if (!st || !st->allow_local_wifi_exec)
		return;
	if (access("/usr/libexec/zmesh/sync-local-wifi", X_OK) != 0)
		return;
	pid = fork();
	if (pid == 0) {
		char *av[2] = { "/usr/libexec/zmesh/sync-local-wifi", NULL };
		char *ev[2] = { "PATH=/usr/sbin:/sbin:/usr/bin:/bin", NULL };
		(void)setsid();
		execve(av[0], av, ev);
		_exit(127);
	}
}

/*
 * Whether every network a stock ZTE slave gets is WPA2-PSK or open. With PSK
 * both sides work out the FT keys from the passphrase. With SAE the target AP
 * has to ask the first one for them, and a stock slave neither answers nor
 * asks: the client is refused in both directions.
 */
static bool zte_ft_enc_ok(const struct zmeshd_state *st)
{
	unsigned int b, i;

	for (b = 0U; b < ZMESH_HOST_BANDS; ++b) {
		const struct zmesh_host_band *hb = &st->fh.band[b];

		if (hb->bss[0].akm_mask != ZMESH_AKM_PSK2)
			return false;
		for (i = 1U; i < hb->bss_count && i < ZMESH_HOST_BSS_MAX; ++i) {
			if ((hb->bss[i].akm_mask & ZMESH_AKM_SAE) != 0U)
				return false;
		}
	}
	return true;
}

ZMESH_NOINLINE
ZMESHD_FUNC void zmeshd_reconcile_ft_state(struct zmeshd_state *st, uint64_t now_ms)
{
	bool enc_allows_ft, has_hetero = false, want_11r = false, flipped = false;
	bool has_zte = false, zte_ft, zte_again;
	char blocker[48] = "none";
	uint16_t mdid;
	size_t i;
	struct zmesh_mod_host_api hapi;

	if (!st || st->role == ZMESH_ROLE_AGENT)
		return;

	enc_allows_ft = ((st->intent.akm_mask & (ZMESH_AKM_OPEN | ZMESH_AKM_OWE)) == 0U);

	for (i = 0U; i < st->node_count && i < ZMESH_MAX_NODES; ++i) {
		struct zmesh_node_ir *nd = &st->nodes[i];
		char rbuf[48] = "";
		if (host_is_node_unbound(st, nd->al_mac))
			continue;
		if (node_is_zte_oem(nd))
			has_zte = true;
		/*
		 * M5-T1 / M5-R3: Keep bound hetero child nodes counted even during brief
		 * transient offline flaps so effective_11r never oscillates 0->1->0!
		 */
		if (!zmeshd_eval_node_11r_cap(st, nd, rbuf, sizeof(rbuf))) {
			if (!has_hetero) {
				has_hetero = true;
				(void)snprintf(blocker, sizeof(blocker), "%s", rbuf);
			}
		}
	}
	if (has_hetero)
		st->boot_had_hetero = true;

	if (st->roam_cfg.roam_11r_mode == ZMESH_11R_OFF) {
		want_11r = false;
		(void)snprintf(st->ft_block_reason, sizeof(st->ft_block_reason),
			       "disabled_by_config");
	} else if (!enc_allows_ft) {
		want_11r = false;
		(void)snprintf(st->ft_block_reason, sizeof(st->ft_block_reason),
			       "encryption_open");
	} else if (st->roam_cfg.roam_11r_mode == ZMESH_11R_ON) {
		want_11r = true;
		if (has_hetero)
			(void)snprintf(st->ft_block_reason, sizeof(st->ft_block_reason),
				       "forced_on_with_hetero:%.36s", blocker);
		else
			(void)snprintf(st->ft_block_reason, sizeof(st->ft_block_reason),
				       "forced_on");
	} else {
		/* ZMESH_11R_AUTO */
		if (has_hetero) {
			want_11r = false;
			(void)snprintf(st->ft_block_reason, sizeof(st->ft_block_reason),
				       "%s", blocker);
		} else if (st->boot_had_hetero && now_ms >= st->boot_ms &&
			   (now_ms - st->boot_ms) < ZMESH_FT_BOOT_GRACE_MS) {
			want_11r = false;
			(void)snprintf(st->ft_block_reason, sizeof(st->ft_block_reason),
				       "boot_grace_hetero");
		} else {
			want_11r = true;
			(void)snprintf(st->ft_block_reason, sizeof(st->ft_block_reason), "none");
		}
	}

	/* Stock ZTE slaves only when the user asked for 802.11r, not with auto */
	build_host_api(st, &hapi);	/* also brings st->fh up to date */
	zte_ft = want_11r && has_zte && zte_ft_enc_ok(st);
	if (zte_ft)
		st->zte_ft_used = true;
	if (want_11r && has_zte)
		(void)snprintf(st->ft_block_reason, sizeof(st->ft_block_reason),
			       zte_ft ? "forced_on_zte" : "forced_on_zte_no_sae");
	if (st->zte_ft != zte_ft) {
		st->zte_ft = zte_ft;
		st->nr_sync_pending = true;
		st->nr_dirty_since_ms = now_ms;
	}
	mdid = zmeshd_ft_mdid(st);

	flipped = (!st->ft_state_inited || st->effective_11r != want_11r ||
		   st->intent.mdid != mdid);
	if (st->ft_state_inited && st->effective_11r != want_11r)
		st->ft_transitions++;

	st->ft_state_inited = true;
	st->has_hetero_11r = has_hetero;
	st->effective_11r = want_11r;
	st->intent.roam_11r = want_11r;
	st->intent.mdid = mdid;

	zmeshd_write_ft_json_files(st);

	if (flipped) {
		st->nr_sync_pending = true;
		st->nr_dirty_since_ms = now_ms;
		spawn_local_wifi_sync_nonblocking(st);
	}

	zte_again = st->zte_ft && now_ms >= st->zte_ft_next_ms;
	if (zte_again)
		st->zte_ft_next_ms = now_ms + ZMESH_FT_ZTE_RESEND_MS;
	for (i = 0U; i < st->node_count && i < ZMESH_MAX_NODES; ++i) {
		struct zmesh_node_ir *nd = &st->nodes[i];
		struct zmesh_action_ir act;
		int8_t want_i8 = want_11r ? 1 : 0;
		if (!nd->online)
			continue;
		if (node_is_zte_oem(nd)) {
			/* One that never got it is off already: leave it alone */
			if (!st->zte_ft_used || host_is_node_unbound(st, nd->al_mac))
				continue;
			want_i8 = st->zte_ft ? 1 : 0;
			if (zte_again)
				st->node_ft_pushed[i] = -1;
		} else if (strcmp(nd->proto_id, "zmesh_ext") != 0 &&
		    strcmp(nd->proto_id, "owrt_ubus") != 0)
			continue;
		/* For closed-source mtwifi under SAE, force child FT=0 even if forced_on */
		if ((nd->caps_mask & ZMESH_CAP_11R_FT) == 0U && !node_is_zte_oem(nd))
			want_i8 = 0;
		if (st->node_ft_pushed[i] == want_i8 && st->node_ft_mdid[i] == mdid)
			continue;
		memset(&act, 0, sizeof(act));
		act.kind      = ZMESH_ACT_SYNC_FT;
		act.ft_enable = (want_i8 != 0);
		act.mdid      = mdid;
		if (zmeshd_ir_exec_action(&st->ir, &hapi, nd, &act) == ZMESH_OK) {
			st->node_ft_pushed[i] = want_i8;
			st->node_ft_mdid[i]   = mdid;
		}
	}
}

/* ---- M4: Unicast 7-Protocol Steering Dispatch & Multi-Factor Arbitrator ---- */

static bool is_verified_local_radio_bssid(const struct zmeshd_state *st,
					  const uint8_t mac[6])
{
	uint8_t r;

	if (!st || !mac)
		return false;
	for (r = 0U; r < ZMESHD_LOCAL_MAX_VAPS; ++r) {
		const struct zmesh_radio_ir *rad = &st->local_hapd.radios[r];
		if (rad->present && !rad->disabled && rad->bssid_verified &&
		    memcmp(rad->bssid, mac, 6U) == 0)
			return true;
	}
	return false;
}

ZMESHD_FUNC bool is_valid_wireless_steer_target(const struct zmeshd_state *st,
					   const uint8_t dst_bssid[6])
{
	if (!st || !zmesh_is_verified_unicast_bssid(dst_bssid))
		return false;
	/* FG-ZRM-17 / M4-R1: Reject controller br-lan MAC unless explicitly a verified VAP BSSID */
	if (!zmesh_mac_is_zero(st->net.local_mac) &&
	    memcmp(dst_bssid, st->net.local_mac, 6U) == 0 &&
	    !is_verified_local_radio_bssid(st, dst_bssid))
		return false;
	return true;
}

ZMESHD_FUNC size_t zmeshd_collect_roam_cand_pool(struct zmeshd_state *st)
{
	size_t cnt = 0U, ni;
	uint8_t r;

	if (!st)
		return 0U;
	for (r = 0U; r < ZMESHD_LOCAL_MAX_VAPS && cnt < ZMESH_ROAM_MAX_CAND_POOL; ++r) {
		const struct zmesh_radio_ir *rad = &st->local_hapd.radios[r];
		const char *essid;
		struct zmesh_roam_cand_bss *cb;
		if (!rad->present || rad->disabled ||
		    !zmesh_is_valid_primary_channel(rad->band, rad->channel) ||
		    !rad->bssid_verified || !zmesh_is_verified_unicast_bssid(rad->bssid))
			continue;
		essid = effective_radio_ssid(st, rad);
		if (!essid[0])
			continue;
		cb = &st->roam.cand_pool[cnt++];
		memset(cb, 0, sizeof(*cb));
		cb->slot = 0U;
		memcpy(cb->owner_al, st->net.local_mac, 6U);
		memcpy(cb->bssid, rad->bssid, 6U);
		(void)snprintf(cb->ssid, sizeof(cb->ssid), "%s", essid);
		(void)snprintf(cb->proto_id, sizeof(cb->proto_id), "local_hapd");
		cb->band = rad->band;
		cb->channel = rad->channel;
		cb->bw_mhz = rad->bw_mhz ? rad->bw_mhz : 80U;
		cb->op_class = zmesh_calc_global_opclass(rad->band, rad->channel, cb->bw_mhz);
		cb->chan_util_pct = rad->chan_util_pct;
		cb->backhaul = ZMESH_LINK_WIRED;
		cb->hops = 0U;
		cb->is_he = (!rad->htmode[0] || strncmp(rad->htmode, "HE", 2U) == 0 ||
			     strncmp(rad->htmode, "EHT", 3U) == 0);
		cb->has_11r = true;
		cb->est_sta_rssi_dbm = ZMESH_RSSI_INVALID;
	}

	for (ni = 0U; ni < st->node_count && ni < ZMESH_MAX_NODES; ++ni) {
		const struct zmesh_node_ir *nd = &st->nodes[ni];
		bool nd_11r;
		if (!nd->online)
			continue;
		nd_11r = node_has_11r(st, nd);
		for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS &&
		     cnt < ZMESH_ROAM_MAX_CAND_POOL; ++r) {
			const struct zmesh_radio_ir *rad = &nd->radios[r];
			const char *essid;
			struct zmesh_roam_cand_bss *cb;
			if (!rad->present || rad->disabled ||
			    !zmesh_is_valid_primary_channel(rad->band, rad->channel) ||
			    ((rad->valid & ZMESH_RV_STATE) != 0U && !rad->up) ||
			    !rad->bssid_verified || !zmesh_is_verified_unicast_bssid(rad->bssid))
				continue;
			essid = effective_radio_ssid(st, rad);
			if (!essid[0])
				continue;
			cb = &st->roam.cand_pool[cnt++];
			memset(cb, 0, sizeof(*cb));
			cb->slot = (uint8_t)(ni + 1U);
			memcpy(cb->owner_al, nd->al_mac, 6U);
			memcpy(cb->bssid, rad->bssid, 6U);
			(void)snprintf(cb->ssid, sizeof(cb->ssid), "%s", essid);
			(void)snprintf(cb->proto_id, sizeof(cb->proto_id), "%.19s", nd->proto_id);
			cb->band = rad->band;
			cb->channel = rad->channel;
			cb->bw_mhz = rad->bw_mhz ? rad->bw_mhz : 80U;
			cb->op_class = zmesh_calc_global_opclass(rad->band, rad->channel, cb->bw_mhz);
			cb->chan_util_pct = rad->chan_util_pct;
			cb->backhaul = nd->backhaul;
			cb->hops = nd->hops ? nd->hops : ((nd->backhaul == ZMESH_LINK_WIRED) ? 0U : 1U);
			cb->is_he = (!rad->htmode[0] || strncmp(rad->htmode, "HE", 2U) == 0 ||
				     strncmp(rad->htmode, "EHT", 3U) == 0);
			cb->has_11r = nd_11r;
			cb->est_sta_rssi_dbm = ZMESH_RSSI_INVALID;
		}
	}
	return cnt;
}

ZMESHD_FUNC void resolve_verified_node_src_bssid(const struct zmesh_node_ir *nd,
					    const uint8_t hint_bssid[6],
					    uint8_t hint_band,
					    uint8_t out_bssid[6])
{
	uint8_t r;

	if (hint_bssid && zmesh_is_verified_unicast_bssid(hint_bssid)) {
		memcpy(out_bssid, hint_bssid, 6U);
		return;
	}
	if (nd) {
		for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
			if (nd->radios[r].band == hint_band && nd->radios[r].bssid_verified &&
			    zmesh_is_verified_unicast_bssid(nd->radios[r].bssid)) {
				memcpy(out_bssid, nd->radios[r].bssid, 6U);
				return;
			}
		}
		for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
			if (nd->radios[r].bssid_verified &&
			    zmesh_is_verified_unicast_bssid(nd->radios[r].bssid)) {
				memcpy(out_bssid, nd->radios[r].bssid, 6U);
				return;
			}
		}
	}
	memset(out_bssid, 0, 6U);
}

/* Channel of an AP of the mesh, 0 = not known */
ZMESHD_FUNC uint8_t bssid_channel(const struct zmeshd_state *st, const uint8_t bssid[6])
{
	size_t i;
	uint8_t r;

	for (r = 0U; r < ZMESHD_LOCAL_MAX_VAPS; ++r)
		if (st->local_hapd.radios[r].present &&
		    memcmp(st->local_hapd.radios[r].bssid, bssid, 6U) == 0)
			return st->local_hapd.radios[r].channel;
	for (i = 0U; i < st->node_count; ++i)
		for (r = 0U; r < st->nodes[i].radio_count && r < ZMESH_MAX_RADIOS; ++r)
			if (memcmp(st->nodes[i].radios[r].bssid, bssid, 6U) == 0)
				return st->nodes[i].radios[r].channel;
	return 0U;
}

ZMESHD_FUNC bool zmeshd_locate_sta_owner(const struct zmeshd_state *st,
				    const uint8_t sta_mac[6],
				    uint8_t *slot_out,
				    uint8_t src_bssid_out[6],
				    uint8_t *band_out)
{
	uint8_t lc, c;
	size_t ni;
	int best_node = -1;
	uint64_t best_seen = 0ULL;
	uint8_t best_bssid[6] = { 0 };
	uint8_t best_band = 1U;
	const struct zmesh_sta_track_entry *tr;

	if (!st || !sta_mac || zmesh_mac_is_zero(sta_mac))
		return false;

	for (lc = 0U; lc < st->local_hapd.client_count; ++lc) {
		const struct zmesh_client_ir *cl = &st->local_hapd.clients[lc];
		if (memcmp(cl->mac, sta_mac, 6U) == 0 &&
		    strcmp(cl->conn_type, "wired") != 0) {
			*slot_out = 0U;
			memcpy(src_bssid_out, cl->bssid, 6U);
			*band_out = (strcmp(cl->band, "2.4G") == 0) ? 0U :
				    ((strcmp(cl->band, "6G") == 0) ? 2U : 1U);
			return true;
		}
	}

	for (ni = 0U; ni < st->node_count && ni < ZMESH_MAX_NODES; ++ni) {
		const struct zmesh_node_ir *nd = &st->nodes[ni];
		if (!nd->online)
			continue;
		for (c = 0U; c < st->node_client_cnt[ni] && c < ZMESH_MAX_REMOTE_CLIENTS; ++c) {
			const struct zmesh_remote_sta *rs = &st->node_clients[ni][c];
			if (memcmp(rs->info.mac, sta_mac, 6U) == 0 &&
			    strcmp(rs->info.conn_type, "wired") != 0) {
				if (best_node < 0 || rs->last_seen_ms >= best_seen) {
					uint8_t b = (strcmp(rs->info.band, "2.4G") == 0) ? 0U :
						    ((strcmp(rs->info.band, "6G") == 0) ? 2U : 1U);
					best_node = (int)ni;
					best_seen = rs->last_seen_ms;
					best_band = b;
					resolve_verified_node_src_bssid(nd, rs->info.bssid, b, best_bssid);
				}
			}
		}
	}
	if (best_node >= 0) {
		*slot_out = (uint8_t)(best_node + 1);
		memcpy(src_bssid_out, best_bssid, 6U);
		*band_out = best_band;
		return true;
	}

	tr = zmeshd_roam_find_sta_const(&st->roam, sta_mac);
	if (tr && !tr->is_wired && !zmesh_mac_is_zero(tr->owner_al)) {
		if (!zmesh_mac_is_zero(st->net.local_mac) &&
		    memcmp(tr->owner_al, st->net.local_mac, 6U) == 0) {
			*slot_out = 0U;
			memcpy(src_bssid_out, tr->bssid, 6U);
			*band_out = tr->band;
			return true;
		}
		for (ni = 0U; ni < st->node_count && ni < ZMESH_MAX_NODES; ++ni) {
			if (st->nodes[ni].online &&
			    memcmp(st->nodes[ni].al_mac, tr->owner_al, 6U) == 0) {
				*slot_out = (uint8_t)(ni + 1U);
				resolve_verified_node_src_bssid(&st->nodes[ni], tr->bssid,
								tr->band, src_bssid_out);
				*band_out = tr->band;
				return true;
			}
		}
	}
	return false;
}

ZMESH_NOINLINE
ZMESHD_FUNC zmesh_err_t zmeshd_dispatch_unicast_steer(struct zmeshd_state *st,
						 uint8_t src_slot,
						 uint8_t src_band,
						 const uint8_t dst_owner_al[6],
						 const struct zmesh_roam_req_ir *rreq,
						 uint64_t now_ms)
{
	struct zmesh_mod_host_api hapi;
	struct zmesh_action_ir act;
	struct zmesh_node_ir *nd;
	const uint8_t *src_al;
	bool is_hard;
	uint8_t ci;
	zmesh_err_t rc;

	if (!st || !rreq)
		return ZMESH_ERR_INVAL;
	if (!is_valid_wireless_steer_target(st, rreq->dst_bssid))
		return ZMESH_ERR_INVAL;

	is_hard = ((rreq->steer_flags & ZMESH_STEER_F_HARD) != 0U);
	if (src_slot == 0U) {
		rc = zmeshd_local_hapd_send_btm(&st->local_hapd, rreq);
		src_al = st->net.local_mac;
	} else {
		size_t idx = (size_t)(src_slot - 1U);
		if (idx >= st->node_count || !st->nodes[idx].online)
			return ZMESH_ERR_NOENT;
		nd = &st->nodes[idx];
		src_al = nd->al_mac;

		memset(&act, 0, sizeof(act));
		act.kind           = ZMESH_ACT_STEER;
		act.band           = src_band;
		act.channel        = rreq->dst_channel;
		memcpy(act.sta_mac, rreq->sta_mac, 6U);
		memcpy(act.src_bssid, rreq->src_bssid, 6U);
		memcpy(act.target_bssid, rreq->dst_bssid, 6U);
		act.disassoc_timer = rreq->disassoc_timer;
		act.steer_flags    = rreq->steer_flags;
		act.cand_count     = (rreq->cand_count > ZMESH_MAX_BTM_CANDS) ?
				     ZMESH_MAX_BTM_CANDS : rreq->cand_count;
		for (ci = 0U; ci < act.cand_count; ++ci) {
			(void)snprintf(act.cand_nr_hex[ci], sizeof(act.cand_nr_hex[ci]),
				       "%s", rreq->cand_nr_hex[ci]);
		}

		build_host_api(st, &hapi);
		rc = zmeshd_ir_exec_action(&st->ir, &hapi, nd, &act);
		if (rc == ZMESH_ERR_UNSUPPORTED) {
			rc = zmeshd_ir_lower_roam(&st->ir, nd, rreq, &st->rpc_tx);
			if (rc == ZMESH_OK) {
				rc = zmeshd_net_send_l2(&st->net, st->rpc_tx.dst_mac,
							st->rpc_tx.ethertype,
							st->rpc_tx.buf, st->rpc_tx.len);
			}
		}
	}

	if (rc == ZMESH_OK) {
		zmeshd_roam_mark_btm_sent(&st->roam, rreq->sta_mac,
					  src_al, rreq->src_bssid,
					  dst_owner_al ? dst_owner_al : src_al,
					  rreq->dst_bssid, is_hard, now_ms);
	}
	return rc;
}

ZMESH_NOINLINE
ZMESHD_FUNC void zmeshd_run_roam_arbitrator_tick(struct zmeshd_state *st, uint64_t now_ms)
{
	size_t ccnt, pcnt, p;

	if (!st || st->role != ZMESH_ROLE_CONTROLLER || !st->roam_cfg.roam_11v)
		return;
	st->roam.meas_req = st->roam_cfg.roam_11k ? roam_request_beacon : NULL;
	st->roam.meas_ctx = st;
	ccnt = zmeshd_collect_roam_cand_pool(st);
	pcnt = zmeshd_roam_arbitrate(&st->roam, st->roam.cand_pool, ccnt,
				     st->roam_cfg.roam_auto_steer,
				     st->roam_cfg.band_steering,
				     st->roam_cfg.roam_rssi_2g,
				     st->roam_cfg.roam_rssi_5g,
				     st->roam_cfg.roam_hysteresis,
				     st->effective_11r, now_ms,
				     st->roam.plan_scratch,
				     ZMESH_ROAM_MAX_PLANS_TICK);
	for (p = 0U; p < pcnt; ++p) {
		const struct zmesh_roam_steer_plan *pl = &st->roam.plan_scratch[p];
		(void)zmeshd_dispatch_unicast_steer(st, pl->src_slot, pl->src_band,
						    pl->dst_owner_al, &pl->req, now_ms);
	}
}

/* ---- IEEE 1905.1a Multi-Fragment Reassembly ---- */
