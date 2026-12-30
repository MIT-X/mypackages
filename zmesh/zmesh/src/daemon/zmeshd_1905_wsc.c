/* SPDX-License-Identifier: GPL-2.0-only */
/* zmeshd_1905_wsc.c — IEEE 1905.1a CMDU reassembly & WSC M1/M2 Registrar */
#include "zmeshd_internal.h"
#include <time.h>


static size_t strip_nonlast_frag_eom(const uint8_t *frag, size_t frag_len,
				     size_t *mid_tlv_rem_io)
{
	size_t p = 0U;

	if (*mid_tlv_rem_io > 0U) {
		size_t data_len = frag_len;
		if (data_len >= 3U && frag[data_len - 3U] == 0U &&
		    frag[data_len - 2U] == 0U && frag[data_len - 1U] == 0U)
			data_len -= 3U;
		if (*mid_tlv_rem_io > data_len) {
			*mid_tlv_rem_io -= data_len;
			return data_len;
		}
		p = *mid_tlv_rem_io;
		*mid_tlv_rem_io = 0U;
	}

	while (p + 3U <= frag_len) {
		uint8_t t = frag[p];
		uint16_t tl = (uint16_t)(((uint16_t)frag[p + 1U] << 8) |
					 (uint16_t)frag[p + 2U]);
		if (t == ZMESH_TLV_EOM && tl == 0U)
			return p;
		if (p + 3U + (size_t)tl > frag_len) {
			size_t data_len = frag_len;
			if (data_len >= 3U && frag[data_len - 3U] == 0U &&
			    frag[data_len - 2U] == 0U && frag[data_len - 1U] == 0U)
				data_len -= 3U;
			if (p + 3U + (size_t)tl > data_len)
				*mid_tlv_rem_io = (p + 3U + (size_t)tl) - data_len;
			return data_len;
		}
		p += 3U + (size_t)tl;
	}

	if (frag_len >= 3U && frag[frag_len - 3U] == 0U &&
	    frag[frag_len - 2U] == 0U && frag[frag_len - 1U] == 0U)
		return frag_len - 3U;
	return frag_len;
}

static int cmdu_reassemble(struct zmeshd_state *st, const uint8_t src_mac[6],
			   const struct zmesh_cmdu_hdr *hdr,
			   const uint8_t *frag, size_t frag_len,
			   const uint8_t **out_buf, size_t *out_len)
{
	uint64_t now_ms = zmesh_mono_ms();
	struct zmesh_cmdu_reasm *slot = NULL;
	struct zmesh_cmdu_reasm *free_slot = NULL;
	struct zmesh_cmdu_reasm *oldest_slot = &st->reasm[0];
	size_t i, add_len;
	bool is_last = (hdr->flags & ZMESH_1905_FLAG_LAST_FRAG) != 0U;

	for (i = 0U; i < ZMESH_REASM_SLOTS; ++i) {
		struct zmesh_cmdu_reasm *s = &st->reasm[i];
		if (s->active && now_ms > s->ts_ms &&
		    now_ms - s->ts_ms > ZMESH_REASM_TIMEOUT_MS)
			s->active = false;
		if (s->active &&
		    memcmp(s->src_mac, src_mac, 6U) == 0 &&
		    s->msg_type == hdr->msg_type &&
		    s->mid == hdr->mid) {
			slot = s;
		}
		if (!s->active && !free_slot)
			free_slot = s;
		if (s->ts_ms < oldest_slot->ts_ms)
			oldest_slot = s;
	}

	if (hdr->fid == 0U) {
		if (!slot)
			slot = free_slot ? free_slot : oldest_slot;
		slot->active = false;
		slot->mid_tlv_rem = 0U;
		add_len = strip_nonlast_frag_eom(frag, frag_len, &slot->mid_tlv_rem);
		if (add_len > ZMESH_REASM_BUF_SZ)
			return -1;
		memcpy(slot->src_mac, src_mac, 6U);
		slot->msg_type = hdr->msg_type;
		slot->mid = hdr->mid;
		slot->next_fid = 1U;
		slot->ts_ms = now_ms;
		slot->len = add_len;
		if (add_len > 0U)
			memcpy(slot->buf, frag, add_len);
		slot->active = true;
		return 0;
	}

	if (!slot)
		return -1;
	if (hdr->fid < slot->next_fid)
		return 0;
	if (hdr->fid != slot->next_fid) {
		slot->active = false;
		return -1;
	}

	add_len = is_last ? frag_len : strip_nonlast_frag_eom(frag, frag_len, &slot->mid_tlv_rem);
	if (slot->len + add_len > ZMESH_REASM_BUF_SZ) {
		slot->active = false;
		return -1;
	}
	if (add_len > 0U)
		memcpy(slot->buf + slot->len, frag, add_len);
	slot->len += add_len;
	slot->next_fid++;
	slot->ts_ms = now_ms;

	if (!is_last)
		return 0;

	slot->active = false;
	*out_buf = slot->buf;
	*out_len = slot->len;
	return 1;
}

static const char *resolve_band_for_bssid(const struct zmesh_node_ir *nd,
					  const uint8_t bssid[6])
{
	uint8_t r;

	if (!nd || !bssid || zmesh_mac_is_zero(bssid))
		return "";
	for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
		const struct zmesh_radio_ir *rd = &nd->radios[r];
		if ((!zmesh_mac_is_zero(rd->bssid) && memcmp(rd->bssid, bssid, 6U) == 0) ||
		    (!zmesh_mac_is_zero(rd->ruid) && memcmp(rd->ruid, bssid, 6U) == 0))
			return band_name(rd->band);
	}
	return "";
}

/*
 * Drop the clients of node idx that only 1905 told about and that were last
 * seen before min_seen_ms, and in a metrics report before min_metrics_ms.
 */
static void sweep_1905_clients(struct zmeshd_state *st, size_t idx, uint64_t min_seen_ms,
			       uint64_t min_metrics_ms)
{
	uint8_t c = 0U;

	while (c < st->node_client_cnt[idx]) {
		struct zmesh_remote_sta *sta = &st->node_clients[idx][c];

		if ((sta->source_mask & (ZMESH_CLI_SRC_OEM_WIFI | ZMESH_CLI_SRC_OEM_WIRED)) != 0U ||
		    (sta->source_mask & (ZMESH_CLI_SRC_1905_ASSOC | ZMESH_CLI_SRC_1905_METRICS)) == 0U ||
		    sta->last_seen_ms >= min_seen_ms || sta->metrics_ms >= min_metrics_ms) {
			c++;
			continue;
		}
		/* No fast polling and no steering for one that is gone */
		zmeshd_roam_notify_sta_left(&st->roam, st->nodes[idx].al_mac, sta->info.mac, NULL);
		st->node_client_cnt[idx]--;
		memmove(sta, sta + 1, (size_t)(st->node_client_cnt[idx] - c) * sizeof(*sta));
	}
}

static void parse_assoc_bss(struct zmeshd_state *st, const struct zmesh_node_ir *nd,
			    const struct zmesh_tlv_span *t)
{
	size_t pos = 1U;
	uint8_t bi;

	for (bi = 0U; bi < t->val[0] && pos + 8U <= t->len; ++bi) {
		const uint8_t *bssid = t->val + pos;
		uint16_t nsta = (uint16_t)(((uint16_t)t->val[pos + 6U] << 8) | t->val[pos + 7U]);
		uint16_t si;
		const char *bname = resolve_band_for_bssid(nd, bssid);

		pos += 8U;
		for (si = 0U; si < nsta && pos + 8U <= t->len; ++si) {
			struct zmesh_client_ir cli;
			memset(&cli, 0, sizeof(cli));
			memcpy(cli.mac, t->val + pos, 6U);
			memcpy(cli.bssid, bssid, 6U);
			(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
			if (bname[0])
				(void)snprintf(cli.band, sizeof(cli.band), "%s", bname);
			cli.online_sec = (uint32_t)(
				((uint16_t)t->val[pos + 6U] << 8) | t->val[pos + 7U]);
			cli.source_bit = ZMESH_CLI_SRC_1905_ASSOC;
			host_report_client(st, nd->al_mac, &cli);
			pos += 8U;
		}
	}
}

/*
 * The Associated Clients of a frame are all clients of the node, but an agent
 * with many of them leaves out what does not fit into it: one with a recent
 * metrics report stays.
 */
ZMESH_NOINLINE
static void parse_assoc_clients_tlv(struct zmeshd_state *st, int idx,
				    const struct zmesh_tlv_index *tlvs, uint16_t msg_type)
{
	const uint64_t sweep_ts = zmesh_mono_ms();
	bool any = false;
	uint16_t ti;

	if (!st || idx < 0 || (size_t)idx >= st->node_count || !tlvs)
		return;
	for (ti = 0U; ti < tlvs->count; ++ti) {
		if (tlvs->items[ti].type != ZMESH_TLV_ASSOC_CLIENTS || tlvs->items[ti].len < 1U)
			continue;
		any = true;
		parse_assoc_bss(st, &st->nodes[idx], &tlvs->items[ti]);
	}
	/* A zmesh-agent without clients leaves the TLV out */
	if (any || (msg_type == ZMESH_CMDU_TOPO_RESPONSE &&
		    strcmp(st->nodes[idx].proto_id, "zmesh_ext") == 0))
		sweep_1905_clients(st, (size_t)idx, sweep_ts,
				   sweep_ts > ZMESH_METRICS_KEEP_MS ?
				   sweep_ts - ZMESH_METRICS_KEEP_MS : 1U);
}

ZMESH_NOINLINE
static void parse_sta_link_metrics_tlvs(struct zmeshd_state *st, int idx,
					const struct zmesh_tlv_index *tlvs)
{
	uint16_t ti;

	if (!st || idx < 0 || (size_t)idx >= st->node_count || !tlvs)
		return;
	for (ti = 0U; ti < tlvs->count; ++ti) {
		const struct zmesh_tlv_span *t = &tlvs->items[ti];
		struct zmesh_client_ir cli;
		const char *bname;

		if (t->type == ZMESH_TLV_ASSOC_STA_LINK_METRIC) {
			if (!zmesh_1905_parse_sta_link_metrics(t->val, t->len, &cli))
				continue;
			bname = resolve_band_for_bssid(&st->nodes[idx], cli.bssid);
			if (bname[0])
				(void)snprintf(cli.band, sizeof(cli.band), "%s", bname);
			host_report_client(st, st->nodes[idx].al_mac, &cli);
		} else if (t->type == ZMESH_TLV_EXT_ASSOC_STA_METRIC) {
			uint8_t smac[6], bmac[6];
			uint16_t dlm = 0U, ulm = 0U;
			uint8_t c, cnt;
			if (!zmesh_1905_parse_ext_sta_link_metrics(t->val, t->len,
								   smac, bmac, &dlm, &ulm))
				continue;
			/*
			 * TLV 0xC8 carries DL/UL rates only (no RSSI). Update rates in-place
			 * on already-tracked STAs without altering BSSID or triggering roam.
			 */
			if (node_has_verified_radio_bssids(&st->nodes[idx]) &&
			    !node_matches_radio_bssid(&st->nodes[idx], bmac)) {
				st->roam.unknown_bssid_dropped++;
				continue;
			}
			cnt = st->node_client_cnt[idx];
			for (c = 0U; c < cnt && c < ZMESH_MAX_REMOTE_CLIENTS; ++c) {
				struct zmesh_remote_sta *rs = &st->node_clients[idx][c];
				if (memcmp(rs->info.mac, smac, 6U) != 0)
					continue;
				if (dlm > 0U)
					rs->info.tx_mbps = dlm;
				if (ulm > 0U)
					rs->info.rx_mbps = ulm;
				rs->last_seen_ms = zmesh_mono_ms();
				{
					struct zmesh_sta_track_entry *tr =
						zmeshd_roam_find_sta(&st->roam, smac);
					if (tr && memcmp(tr->owner_al, st->nodes[idx].al_mac, 6U) == 0) {
						if (dlm > 0U)
							tr->tx_mbps = dlm;
						if (ulm > 0U)
							tr->rx_mbps = ulm;
					}
				}
				break;
			}
		}
	}
}

/*
 * Handle IEEE 1905.1 0x0001 Topology Notification + WFA Multi-AP TLV 0x92
 * Client Association Event with out-of-order Left guard (M1-T5, M1-R4).
 */
ZMESH_NOINLINE
static void handle_rx_topo_notification(struct zmeshd_state *st,
					const uint8_t src_mac[6],
					const struct zmesh_tlv_index *tlvs)
{
	struct zmesh_client_assoc_ev cev;
	struct zmesh_node_ir *nd;

	if (zmesh_1905_parse_client_assoc_event(tlvs, src_mac, &cev) != ZMESH_OK)
		return;
	if (zmesh_mac_is_zero(cev.al_mac) || zmesh_mac_is_zero(cev.sta_mac))
		return;

	nd = host_find_node(st, cev.al_mac);
	if (!nd && cev.joined)
		nd = host_find_or_add_node(st, cev.al_mac, "easymesh");
	if (!nd)
		return;

	if (cev.joined) {
		struct zmesh_client_ir cli;
		const char *bname = resolve_band_for_bssid(nd, cev.bssid);

		memset(&cli, 0, sizeof(cli));
		memcpy(cli.mac, cev.sta_mac, 6U);
		memcpy(cli.bssid, cev.bssid, 6U);
		(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
		if (bname[0])
			(void)snprintf(cli.band, sizeof(cli.band), "%s", bname);
		cli.source_bit = ZMESH_CLI_SRC_1905_ASSOC;
		host_report_client(st, nd->al_mac, &cli);
	} else {
		/*
		 * Out-of-order Left guard (R-RM003, M1-R4):
		 * ONLY inspect the reporting node (cev.al_mac), and ONLY remove if
		 * the recorded BSSID on that node still matches cev.bssid!
		 * Never touch a STA that already joined another node or band.
		 */
		int idx = find_node_idx(st, cev.al_mac);
		uint8_t c = 0U;

		if (idx < 0)
			return;
		zmeshd_roam_notify_sta_left(&st->roam, cev.al_mac, cev.sta_mac, cev.bssid);
		while (c < st->node_client_cnt[idx]) {
			struct zmesh_remote_sta *sta = &st->node_clients[idx][c];
			if (memcmp(sta->info.mac, cev.sta_mac, 6U) == 0 &&
			    (zmesh_mac_is_zero(cev.bssid) ||
			     zmesh_mac_is_zero(sta->info.bssid) ||
			     memcmp(sta->info.bssid, cev.bssid, 6U) == 0)) {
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
}

/* Nothing measured on a node that is away counts any longer */
static void node_went_offline(struct zmeshd_state *st, size_t idx)
{
	struct zmesh_node_ir *nd = &st->nodes[idx];
	uint8_t r, c;

	for (c = 0U; c < st->node_client_cnt[idx]; ++c)
		zmeshd_roam_notify_sta_left(&st->roam, nd->al_mac,
					    st->node_clients[idx][c].info.mac, NULL);
	st->node_client_cnt[idx] = 0U;
	for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
		nd->radios[r].valid = 0U;
		nd->radios[r].up = false;
		nd->radios[r].sta_count = 0U;
		nd->radios[r].chan_util_pct = 0U;
	}
	/*
	 * An OpenWrt node keeps its settings in UCI. Sending FT
	 * again would write the whole Wi-Fi profile there and
	 * restart its Wi-Fi.
	 */
	if (strcmp(nd->proto_id, "owrt_ubus") != 0)
		ft_push_forget(st, idx);
}

ZMESHD_FUNC void age_nodes(struct zmeshd_state *st, uint64_t now_ms)
{
	size_t i;

	for (i = 0U; i < st->node_count; ++i) {
		if (st->nodes[i].online &&
		    now_ms > st->nodes[i].last_seen_ms &&
		    now_ms - st->nodes[i].last_seen_ms > ZMESH_NODE_TIMEOUT_MS)
			st->nodes[i].online = false;
		if (!st->nodes[i].online) {
			/* Modules set it too */
			if (!st->node_ext[i].down)
				node_went_offline(st, i);
			st->node_ext[i].down = true;
			continue;
		}
		if (st->node_ext[i].down) {
			/* It may have rebooted: neighbours and metric policy are gone */
			st->node_ext[i].down = false;
			st->roam.node_sched[i].policy_pushed = false;
			nr_push_forget(st, i);
			if (st->mgmt)
				zmesh_mgmt_mark_node_reconnected(st->mgmt, st->nodes[i].al_mac);
		}
		/* Three topology queries without the client */
		if (now_ms > ZMESH_CLIENT_TIMEOUT_MS)
			sweep_1905_clients(st, i, now_ms - ZMESH_CLIENT_TIMEOUT_MS,
					   now_ms - ZMESH_CLIENT_TIMEOUT_MS);
	}
}

static void fill_ctrl_ext_caps(const struct zmeshd_state *st,
			       struct zmesh_ext_caps_msg *caps,
			       bool *has_ext)
{
	*has_ext = zmeshd_ir_has_capability(&st->ir, ZMESH_MOD_CAP_ZMESH_EXT);
	if (!*has_ext)
		return;
	memset(caps, 0, sizeof(*caps));
	caps->caps_bitmap = ZMESH_EXT_CAP_EASYMESH_R2 |
			    ZMESH_EXT_CAP_WSC_M1M2 |
			    ZMESH_EXT_CAP_IR_DELTA |
			    ZMESH_EXT_CAP_2PC_ROLLBACK |
			    ZMESH_EXT_CAP_ROAM_STEER |
			    ZMESH_EXT_CAP_CONTROLLER_READY;
	if (st->net.udp_active)
		caps->caps_bitmap |= ZMESH_EXT_CAP_UDP_FALLBACK;
	caps->role = (uint8_t)st->role;
	caps->proto_mode = ZMESH_PROTO_MODE_ZMESH_EXT;
	(void)snprintf(caps->backend_id, sizeof(caps->backend_id), "zmeshd");
}

static bool cmdu_has_zte_vendor_tlv(const struct zmesh_tlv_index *tlvs)
{
	static const uint8_t zte_oui[3] = { 0x00U, 0x19U, 0xC6U };
	const struct zmesh_tlv_span *vt = tlvs ? zmesh_tlv_find_vendor(tlvs, zte_oui) : NULL;

	return vt && !(vt->len >= 7U && memcmp(vt->val + 3, "ZML2", 4U) == 0);
}

static bool has_known_zte_peer(const struct zmeshd_state *st)
{
	size_t i;

	if (st->fh_cfg.zte_peer_seen)
		return true;
	for (i = 0U; i < st->node_count; ++i) {
		if (st->nodes[i].online && strcmp(st->nodes[i].vendor, "ZTE") == 0)
			return true;
	}
	return false;
}

ZMESHD_FUNC void send_periodic_discovery(struct zmeshd_state *st)
{
	uint8_t buf[512];
	size_t len = 0U;
	struct zmesh_ext_caps_msg ext;
	bool has_ext = false;

	/* OS d48d4a6: An agent-mode unit answers no Search/M1; never broadcast controller discovery */
	if (!st || st->role != ZMESH_ROLE_CONTROLLER)
		return;
	fill_ctrl_ext_caps(st, &ext, &has_ext);
	if (zmesh_1905_build_discovery(buf, sizeof(buf), &len, ++st->mid_seq,
				       st->net.local_mac, st->net.local_mac,
				       has_ext ? &ext : NULL) == ZMESH_OK) {
		if (!st->fh_cfg.easymesh_std &&
		    (st->fh_cfg.zte_acd || has_known_zte_peer(st))) {
			(void)zmesh_1905_append_zte_dev_iden_ext(
				buf, sizeof(buf), &len, st->net.local_mac,
				st->fh_cfg.local_model, NULL);
		}
		(void)zmeshd_net_send_l2(&st->net, ZMESH_1905_MCAST_MAC,
					 ZMESH_ETH_P_1905, buf, len);
	}
}

/* Is there a Wi-Fi profile to hand out? Not on a unit nobody has set up. */
ZMESHD_FUNC bool profile_is_set(const struct zmeshd_state *st)
{
	return st->intent.passphrase[0] != '\0' || strcmp(st->intent.ssid, "ZMesh") != 0;
}

#ifndef ZMESH_NO_WSC
static bool enrolled_has(const struct zmeshd_state *st, const uint8_t mac[6])
{
	size_t i;

	if (!st || !mac || zmesh_mac_is_zero(mac))
		return false;
	for (i = 0U; i < st->enrolled_count; ++i) {
		if (memcmp(st->enrolled[i], mac, 6U) == 0)
			return true;
	}
	return false;
}

ZMESH_NOINLINE
static void enrolled_save(const struct zmeshd_state *st)
{
	char dir[160], tmp[180], line[24];
	char *slash;
	int fd;
	size_t i;

	if (!st || !st->enroll_path[0])
		return;
	(void)snprintf(dir, sizeof(dir), "%s", st->enroll_path);
	slash = strrchr(dir, '/');
	if (slash && slash != dir) {
		*slash = '\0';
		(void)mkdir(dir, 0700);
	}
	(void)snprintf(tmp, sizeof(tmp), "%.168s.tmp", st->enroll_path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return;
	for (i = 0U; i < st->enrolled_count; ++i) {
		int n = snprintf(line, sizeof(line), "%02x:%02x:%02x:%02x:%02x:%02x\n",
				 st->enrolled[i][0], st->enrolled[i][1], st->enrolled[i][2],
				 st->enrolled[i][3], st->enrolled[i][4], st->enrolled[i][5]);
		if (n > 0 && write(fd, line, (size_t)n) != (ssize_t)n) {
			(void)close(fd);
			(void)unlink(tmp);
			return;
		}
	}
	if (close(fd) != 0) {
		(void)unlink(tmp);
		return;
	}
	(void)rename(tmp, st->enroll_path);
}

ZMESH_NOINLINE
ZMESHD_FUNC void enrolled_load(struct zmeshd_state *st)
{
	FILE *fp;
	char line[64];

	if (!st || !st->enroll_path[0])
		return;
	fp = fopen(st->enroll_path, "r");
	if (!fp)
		return;
	while (fgets(line, sizeof(line), fp) && st->enrolled_count < ZMESH_MAX_NODES) {
		uint8_t mac[6];
		char *nl = strpbrk(line, "\r\n");
		if (nl)
			*nl = '\0';
		if (zmesh_parse_mac(line, mac) && !zmesh_mac_is_zero(mac) &&
		    !enrolled_has(st, mac)) {
			memcpy(st->enrolled[st->enrolled_count++], mac, 6U);
		}
	}
	fclose(fp);
}

ZMESH_NOINLINE
static void enrolled_add(struct zmeshd_state *st, const uint8_t mac[6])
{
	if (!st || !mac || zmesh_mac_is_zero(mac) || enrolled_has(st, mac))
		return;
	if (st->enrolled_count >= ZMESH_MAX_NODES)
		return;
	memcpy(st->enrolled[st->enrolled_count++], mac, 6U);
	enrolled_save(st);
}

ZMESH_NOINLINE
ZMESHD_FUNC void enrolled_remove(struct zmeshd_state *st, const uint8_t mac[6])
{
	size_t i;

	if (!st || !mac)
		return;
	for (i = 0U; i < st->enrolled_count; ++i) {
		if (memcmp(st->enrolled[i], mac, 6U) == 0) {
			if (i + 1U < st->enrolled_count) {
				memmove(st->enrolled[i], st->enrolled[i + 1U],
					(st->enrolled_count - i - 1U) * 6U);
			}
			st->enrolled_count--;
			enrolled_save(st);
			return;
		}
	}
}

static bool wsc_is_trusted_port(const struct zmeshd_state *st, const char *ifname)
{
	size_t i;

	if (!st || !ifname || !ifname[0])
		return false;
	for (i = 0U; i < st->trusted_port_count; ++i) {
		if (strcmp(st->trusted_ports[i], ifname) == 0)
			return true;
	}
	return false;
}

ZMESH_NOINLINE
static bool wsc_bridge_port_of_mac(const char *bridge, const uint8_t mac[6],
				   char *port_out, size_t port_sz)
{
	const char *sys_root = getenv("ZMESH_SYSFS_ROOT");
	char path[256], buf[32];
	unsigned long max_age_cs = 30000UL;
	uint16_t found_port = 0U;
	bool found = false;
	FILE *fp;
	DIR *dir;
	struct dirent *de;

	if (!bridge || !bridge[0] || !mac || !port_out || port_sz < 2U)
		return false;
	if (!sys_root)
		sys_root = "";
	port_out[0] = '\0';

	(void)snprintf(path, sizeof(path), "%.96s/sys/class/net/%.31s/bridge/ageing_time",
		       sys_root, bridge);
	fp = fopen(path, "r");
	if (fp) {
		if (fgets(buf, sizeof(buf), fp)) {
			unsigned long v = strtoul(buf, NULL, 10);
			if (v > 0UL)
				max_age_cs = v;
		}
		fclose(fp);
	}

	(void)snprintf(path, sizeof(path), "%.96s/sys/class/net/%.31s/brforward",
		       sys_root, bridge);
	fp = fopen(path, "rb");
	if (!fp)
		return false;
	for (;;) {
		uint8_t rec[16];
		uint32_t age_cs = 0U;
		if (fread(rec, 1U, sizeof(rec), fp) != sizeof(rec))
			break;
		if (memcmp(rec, mac, 6U) != 0)
			continue;
		if (rec[7] != 0U) /* is_local */
			continue;
		memcpy(&age_cs, rec + 8, sizeof(age_cs));
		if ((unsigned long)age_cs >= max_age_cs)
			continue;
		found_port = (uint16_t)rec[6] | (uint16_t)((uint16_t)rec[12] << 8);
		found = (found_port > 0U);
		if (found)
			break;
	}
	fclose(fp);
	if (!found)
		return false;

	(void)snprintf(path, sizeof(path), "%.96s/sys/class/net/%.31s/brif",
		       sys_root, bridge);
	dir = opendir(path);
	if (!dir)
		return false;
	while ((de = readdir(dir)) != NULL) {
		char ppath[320];
		FILE *pfp;
		unsigned long pno;

		if (de->d_name[0] == '.')
			continue;
		(void)snprintf(ppath, sizeof(ppath), "%.240s/%.48s/port_no", path, de->d_name);
		pfp = fopen(ppath, "r");
		if (!pfp)
			continue;
		if (fgets(buf, sizeof(buf), pfp)) {
			pno = strtoul(buf, NULL, 0);
			if (pno == (unsigned long)found_port) {
				size_t nl = strnlen(de->d_name, port_sz - 1U);

				memcpy(port_out, de->d_name, nl);
				port_out[nl] = '\0';
				fclose(pfp);
				closedir(dir);
				return true;
			}
		}
		fclose(pfp);
	}
	closedir(dir);
	return false;
}

/* Ours without a pairing window: gate off, enrolled, or on a trusted bridge port */
static bool wsc_peer_is_ours(const struct zmeshd_state *st, const uint8_t src_mac[6])
{
	char port[32];

	if (!st->wps_gate || enrolled_has(st, src_mac))
		return true;
	if (st->mgmt && st->mgmt->active &&
	    zmesh_mgmt_find_desired(st->mgmt->active, src_mac) != NULL)
		return true;
	return st->trusted_port_count > 0U &&
	       wsc_bridge_port_of_mac(st->bridge, src_mac, port, sizeof(port)) &&
	       wsc_is_trusted_port(st, port);
}

/*
 * Would the WSC gate admit src_mac right now? Same rules as wsc_m1_admit()
 * without its side effects (no enrolment, no logging): gate off, pairing
 * window open, enrolled, or seen on a trusted bridge port.
 */
ZMESHD_FUNC bool host_peer_admitted(void *host_ctx, const uint8_t src_mac[6])
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;

	if (!st || !src_mac)
		return false;
	if (st->pair_until_ms > 0ULL && zmesh_mono_ms() < st->pair_until_ms)
		return true;
	return wsc_peer_is_ours(st, src_mac);
}

ZMESH_NOINLINE
static bool wsc_m1_admit(struct zmeshd_state *st, const uint8_t src_mac[6],
			 const uint8_t enrollee_mac[6], const char **reason_out)
{
	const uint8_t *target = (enrollee_mac && !zmesh_mac_is_zero(enrollee_mac)) ?
				enrollee_mac : src_mac;
	uint64_t now = zmesh_mono_ms();
	bool pairing_open = (st->pair_until_ms > 0ULL && now < st->pair_until_ms);
	char port[32];
	size_t i, slot = 0U;
	uint64_t oldest_ts = UINT64_MAX;
	bool should_log = true;

	if (!st->wps_gate) {
		if (reason_out)
			*reason_out = "gate_off";
		return true;
	}
	if (pairing_open) {
		enrolled_add(st, target);
		if (reason_out)
			*reason_out = "pairing";
		return true;
	}
	if (enrolled_has(st, target) || enrolled_has(st, src_mac)) {
		if (reason_out)
			*reason_out = "enrolled";
		return true;
	}
	if (st->trusted_port_count > 0U &&
	    wsc_bridge_port_of_mac(st->bridge, src_mac, port, sizeof(port)) &&
	    wsc_is_trusted_port(st, port)) {
		enrolled_add(st, target);
		if (reason_out)
			*reason_out = "trusted_port";
		return true;
	}

	/* 4-slot per-MAC rate limiter (10s window) to avoid log flood */
	for (i = 0U; i < 4U; ++i) {
		if (st->wsc_deny_ts[i] != 0ULL &&
		    memcmp(st->wsc_deny_macs[i], src_mac, 6U) == 0) {
			if (now < st->wsc_deny_ts[i] + 10000ULL)
				should_log = false;
			else
				st->wsc_deny_ts[i] = now;
			slot = 4U;
			break;
		}
		if (st->wsc_deny_ts[i] < oldest_ts) {
			oldest_ts = st->wsc_deny_ts[i];
			slot = i;
		}
	}
	if (slot < 4U) {
		memcpy(st->wsc_deny_macs[slot], src_mac, 6U);
		st->wsc_deny_ts[slot] = now;
	}
	if (should_log) {
		fprintf(stderr,
			"zmeshd: WSC M1 rejected (wps_gate_1905=1, pairing closed) src=%02x:%02x:%02x:%02x:%02x:%02x\n",
			src_mac[0], src_mac[1], src_mac[2], src_mac[3], src_mac[4], src_mac[5]);
	}
	if (reason_out)
		*reason_out = "denied";
	return false;
}

/*
 * Stock ZTE agents (G1615 multiapd) send one M1 per radio band and learn
 * one fronthaul BSS per WSC TLV of the M2, in TLV order; that order is the
 * "SSID index" of their ACD vendor queries (proto_zte_oem.c). Answer such
 * an M1 with every BSS of that band from st->fh, so the M2 and the ACD
 * replies come from the same table. A peer counts as ZTE by its M1
 * manufacturer, a ZTE OUI TLV in the M1, or an earlier ZTE OUI frame.
 * Other agents, and M1s naming several bands (zmesh-agent sends 0x03),
 * keep the single-TLV M2, and so does everyone with zte_acd off. Returns
 * true when sent.
 */
static bool wsc_peer_is_zte(const struct zmeshd_state *st, const uint8_t src_mac[6],
			    const struct zmesh_tlv_index *tlvs)
{
	static const uint8_t zte_oui[3] = { 0x00, 0x19, 0xC6 };
	const struct zmesh_tlv_span *vt;
	int idx;

	if (strncasecmp(st->wsc_sess.peer_vendor, "ZTE", 3U) == 0)
		return true;
	/* ZTE OUI vendor TLV in the M1 CMDU (not a ZWRT "ZML2" one) */
	vt = tlvs ? zmesh_tlv_find_vendor(tlvs, zte_oui) : NULL;
	if (vt && !(vt->len >= 7U && memcmp(vt->val + 3, "ZML2", 4U) == 0))
		return true;
	/* Node already seen through ZTE OUI frames (zte_oem sets vendor "ZTE") */
	idx = find_node_idx(st, src_mac);
	return idx >= 0 && strcmp(st->nodes[idx].vendor, "ZTE") == 0;
}

/*
 * M2 Manufacturer for a stock ZTE agent. multiapd (acd_client.c) enters
 * its ACD vendor phase after the M2 only when the M2 Manufacturer equals
 * (strcmp) an entry of its ZTE manufacturer list, which holds its own
 * manufacturer; with any other value it skips the vendor phase and
 * enables its SSIDs by default. So echo the agent's own M1 Manufacturer;
 * when the M1 carried none, keep "ZWRT" (NULL).
 */
static const char *wsc_m2_manufacturer(const struct zmeshd_state *st)
{
	return st->wsc_sess.peer_vendor[0] ? st->wsc_sess.peer_vendor : NULL;
}

/*
 * One intent per BSS of fronthaul band @band, in table order. Each already
 * holds that band's credentials, so split_band is cleared: otherwise
 * wsc_build_m2_attrs() would swap every BSS (Guest, IoT) for the primary
 * 5G SSID on a 5G M1. Returns the BSS count, 0 when there is none.
 */
static unsigned int wsc_band_intents(struct zmeshd_state *st, unsigned int band,
				     struct zmesh_intent_ir *in)
{
	const struct zmesh_host_band *hb;
	unsigned int i;

	fronthaul_rebuild(st);
	hb = &st->fh.band[band];
	if (hb->bss_count == 0U || hb->bss_count > ZMESH_HOST_BSS_MAX)
		return 0U;
	for (i = 0U; i < hb->bss_count; ++i) {
		in[i] = st->intent;
		(void)snprintf(in[i].ssid, sizeof(in[i].ssid), "%s", hb->bss[i].ssid);
		(void)snprintf(in[i].passphrase, sizeof(in[i].passphrase), "%s",
			       hb->bss[i].passphrase);
		in[i].akm_mask = hb->bss[i].akm_mask;
		in[i].split_band = false;
	}
	return hb->bss_count;
}

static bool wsc_m2_per_band(struct zmeshd_state *st, const uint8_t src_mac[6],
			    const uint8_t ruid[6], uint16_t mid,
			    const struct zmesh_tlv_index *tlvs)
{
	struct zmesh_intent_ir *in = st->m2_intents;
	uint8_t rf = st->wsc_sess.peer_rf_bands;
	unsigned int band, n;
	size_t len = 0U;
	int rc;

	if (!st->fh_cfg.zte_acd || !wsc_peer_is_zte(st, src_mac, tlvs))
		return false;
	/* WSC RF Bands: 0x01 2.4G, 0x02 5G (stock ACD knows only these two) */
	if (rf == 0x01U)
		band = 0U;
	else if (rf == 0x02U)
		band = 1U;
	else
		return false;
	n = wsc_band_intents(st, band, in);
	if (n == 0U)
		return false;
	if (zmesh_wsc_build_m2_tlvs(&st->wsc_sess, ruid, in, n, rf, wsc_m2_manufacturer(st),
				    st->m2_tlv_buf, sizeof(st->m2_tlv_buf), &len) != ZMESH_OK) {
		zmesh_wipe_secret(in, sizeof(st->m2_intents));
		return false;
	}
	zmesh_wipe_secret(in, sizeof(st->m2_intents));
	rc = host_send_cmdu_frag(st, src_mac, ZMESH_CMDU_AP_AUTOCFG_WSC, mid, 0U,
				 st->m2_tlv_buf, len);
	zmesh_wipe_secret(st->m2_tlv_buf, len);
	fprintf(stderr, "zmeshd: WSC M2 tx band=%s bss=%u len=%zu map=0x%02x acd=%d rc=%d\n",
		band_name((uint8_t)band), n, len,
		(unsigned)(st->wsc_sess.map_bss_flags ? st->wsc_sess.map_bss_flags : 0x20U),
		wsc_m2_manufacturer(st) != NULL, rc);
	return rc == (int)ZMESH_OK;
}

static bool wsc_m1_has_cap(const struct zmesh_tlv_index *tlvs, uint32_t cap)
{
	struct zmesh_ext_caps_msg caps;
	size_t plen = 0U;
	const uint8_t *p = zmesh_ext_find_sub(tlvs, ZMESH_EXT_SUB_CAPS, NULL, &plen);

	return p && zmesh_ext_parse_caps(p, plen, &caps) == ZMESH_OK &&
	       (caps.caps_bitmap & cap) != 0U;
}

/*
 * zmesh-agent sends one M1 for all its radios. With different names or keys
 * for 2.4G and 5G a single WSC TLV would put the 2.4G ones on every radio, so
 * an agent that says it takes one TLV per band gets two: 2.4G, and 5G with 6G
 * (a third one does not fit the frame). Fills in[] and rf[], returns false
 * when one TLV is right.
 */
static bool wsc_m2_split(const struct zmeshd_state *st, const struct zmesh_tlv_index *tlvs,
			 struct zmesh_intent_ir in[2], uint8_t rf[2])
{
	const struct zmesh_intent_ir *cfg = &st->intent;
	uint8_t bands = st->wsc_sess.peer_rf_bands;

	if (bands == 0U)
		bands = 0x03U;
	if (!cfg->split_band || !cfg->ssid_5g[0] ||
	    (bands & 0x01U) == 0U || (bands & 0x06U) == 0U)
		return false;
	if (!wsc_m1_has_cap(tlvs, ZMESH_EXT_CAP_WSC_PER_BAND))
		return false;

	in[0] = *cfg;
	in[0].split_band = false;
	in[1] = in[0];
	(void)snprintf(in[1].ssid, sizeof(in[1].ssid), "%s", cfg->ssid_5g);
	if (cfg->passphrase_5g[0])
		(void)snprintf(in[1].passphrase, sizeof(in[1].passphrase), "%s",
			       cfg->passphrase_5g);
	if (cfg->akm_mask_5g != 0U)
		in[1].akm_mask = cfg->akm_mask_5g;
	rf[0] = 0x01U;
	rf[1] = bands & 0x06U;
	return true;
}

/* Node idx got an M2 for @bands: no more Renews for these (renew_tick) */
static void renew_note_m2(struct zmeshd_state *st, int idx, uint8_t bands)
{
	uint64_t next = zmesh_mono_ms() + ZMESH_RENEW_WAIT_MS;
	struct zmesh_node_renew *r;

	if (idx < 0)
		return;
	r = &st->node_renew[idx];
	r->bands  |= bands;
	r->all_bss = bands != ZMESH_RENEW_BANDS;
	/* The M1 of the other band may be on its way */
	if (r->next_ms < next)
		r->next_ms = next;
}

/*
 * An M2 for @bands went out to node widx: count it, send FT again (the agent
 * applies the M2 with 11r off) and ask for the topology. Whether the M2
 * arrived is not known: asking again after a lost one is up to the agent.
 */
static void wsc_m2_sent(struct zmeshd_state *st, const uint8_t src_mac[6], int widx,
			uint8_t bands)
{
	uint8_t *txbuf = st->tx_frag_buf;
	size_t txlen = 0U;
	int sidx = find_node_idx(st, src_mac);

	st->wsc_handshakes++;
	/* An M1 may name another MAC than its sender: that one is done as well */
	if (sidx >= 0 && widx != sidx)
		renew_note_m2(st, widx, ZMESH_RENEW_BANDS);
	renew_note_m2(st, sidx >= 0 ? sidx : widx, bands);
	if (widx >= 0) {
		ft_push_forget(st, (size_t)widx);
		/* Its hostapd starts again: neighbours and metric policy are gone */
		nr_push_forget(st, (size_t)widx);
		st->roam.node_sched[widx].policy_pushed = false;
	}
	if (zmesh_1905_build_topo_query(txbuf, sizeof(st->tx_frag_buf),
					&txlen, ++st->mid_seq) == ZMESH_OK)
		(void)zmeshd_net_send_l2(&st->net, src_mac, ZMESH_ETH_P_1905,
					 txbuf, txlen);
}

/* Everything this unit manages on the radios of the node, for its M2 */
static void fill_wsc_radio_cfg(struct zmeshd_state *st, const uint8_t al_mac[6])
{
	struct zmesh_wsc_radio_cfg *rc = &st->wsc_sess.rcfg;
	struct zmesh_node_rcfg n;

	memset(rc, 0, sizeof(*rc));
	rc->present = true;
	rc->policy  = ZMESH_WSC_POLICY_VALID;
	if (st->roam_cfg.roam_11k)
		rc->policy |= ZMESH_WSC_POLICY_11K;
	if (st->roam_cfg.roam_11v)
		rc->policy |= ZMESH_WSC_POLICY_11V;
	if (st->effective_11r)
		rc->policy |= ZMESH_WSC_POLICY_11R;
	rc->mdid = zmeshd_ft_mdid(st);
	rcfg_effective(st, al_mac, &n);
	rc->count = n.count;
	memcpy(rc->r, n.r, sizeof(rc->r));
}

/* The MAC list for our own agents, an empty one when it is off */
static void fill_wsc_acl(struct zmeshd_state *st)
{
	struct zmesh_wsc_acl *a = &st->wsc_sess.acl;

	memset(a, 0, sizeof(*a));
	a->present = true;
	if (st->fh_cfg.acl_policy == ZMESH_HOST_ACL_OFF || st->fh.acl_cnt == 0U)
		return;
	a->policy = st->fh_cfg.acl_policy == ZMESH_HOST_ACL_ALLOW ?
		    ZMESH_WSC_ACL_ALLOW : ZMESH_WSC_ACL_DENY;
	a->count = st->fh.acl_cnt < ZMESH_WSC_MAX_ACL ?
		   (uint8_t)st->fh.acl_cnt : (uint8_t)ZMESH_WSC_MAX_ACL;
	memcpy(a->macs, st->fh.acl_macs, (size_t)a->count * 6U);
}

/*
 * One M2 (rf[0] == 0: all bands of the M1) or two into st->tx_frag_buf, with
 * the backhaul settings, the radio settings of node @nidx (-1: @src_mac) and
 * the MAC list where asked for.
 */
static zmesh_err_t build_own_m2(struct zmeshd_state *st, const uint8_t src_mac[6],
				const uint8_t ruid[6], uint16_t mid, const uint8_t rf[2],
				int nidx, bool with_bh, bool with_rcfg, bool with_acl,
				size_t *txlen)
{
	zmesh_err_t rc;

	for (;;) {
		/* Each goes into the first M2 only and is gone after that */
		if (with_bh)
			st->wsc_sess.bh = st->bh;
		if (with_rcfg)
			fill_wsc_radio_cfg(st, nidx >= 0 ? st->nodes[nidx].al_mac : src_mac);
		if (with_acl)
			fill_wsc_acl(st);
		else
			st->wsc_sess.acl.present = false;
		if (rf[0] != 0U)
			rc = zmesh_wsc_build_m2_multi_cmdu(&st->wsc_sess, ruid, st->m2_intents,
							   rf, 2U, mid, NULL, st->tx_frag_buf,
							   sizeof(st->tx_frag_buf), txlen);
		else
			rc = zmesh_wsc_build_m2_cmdu(&st->wsc_sess, ruid, &st->intent, mid, NULL,
						     st->tx_frag_buf, sizeof(st->tx_frag_buf),
						     txlen);
		if (rc != ZMESH_ERR_NOSPC || !with_acl)
			return rc;
		/* Two long names and keys and a long list: the profile comes first */
		with_acl = false;
		fprintf(stderr, "zmeshd: the MAC list does not fit into the M2 for %02x:%02x:%02x:%02x:%02x:%02x, left out\n",
			src_mac[0], src_mac[1], src_mac[2], src_mac[3], src_mac[4], src_mac[5]);
	}
}

/*
 * FG-AC-02: Append paired WFA Multi-AP R2 Default 802.1Q Settings (0xB5) +
 * Traffic Separation Policy (0xB6) TLVs into an outgoing WSC M2 CMDU when the
 * enrollee is an EasyMesh Profile-2+ agent and the node's Effective Plan
 * contains 802.1Q Tagged VAPs (vlan_id >= 2).
 */
ZMESH_NOINLINE
static void append_r2_tsep_to_m2(struct zmeshd_state *st, int nidx,
				 const struct zmesh_tlv_index *m1_tlvs,
				 uint8_t *txbuf, size_t cap, size_t *txlen_io)
{
	const struct zmesh_tlv_span *prof;
	bool is_r2 = false;
	struct zmesh_node_plan *plan;
	struct zmesh_1905_tsep_ssid tsep[ZMESH_WIRE_MAX_TSEP_SSIDS];
	size_t tcnt = 0U;
	bool has_tagged = false;
	uint8_t k;

	if (!st || !st->mgmt || !st->mgmt->active || !txbuf || !txlen_io ||
	    *txlen_io < ZMESH_1905_HDR_LEN + 3U)
		return;
	if (m1_tlvs) {
		prof = zmesh_tlv_find(m1_tlvs, ZMESH_TLV_MULTIAP_PROFILE);
		if (prof && prof->len >= 1U && prof->val[0] >= 2U)
			is_r2 = true;
	}
	if (!is_r2 && nidx >= 0 && (size_t)nidx < st->node_count) {
		if ((st->nodes[nidx].caps_mask & ZMESH_CAP_EASYMESH_R2) != 0U ||
		    (strcmp(st->nodes[nidx].proto_id, "easymesh") == 0 &&
		     (st->nodes[nidx].caps_mask & ZMESH_CAP_8021Q_VAP) != 0U))
			is_r2 = true;
	}
	if (!is_r2)
		return;
	if (nidx >= 0 && (size_t)nidx < st->node_count)
		st->nodes[nidx].caps_mask |= (ZMESH_CAP_EASYMESH_R2 | ZMESH_CAP_8021Q_VAP);

	plan = &st->ac_plan_scratch;
	zmesh_reconcile_build_node_plan(
		st, (nidx >= 0 && (size_t)nidx < st->node_count) ? &st->nodes[nidx] : NULL,
		(nidx >= 0 && (size_t)nidx < st->node_count) ? st->node_ext[nidx].caps : 0U,
		plan);
	for (k = 0U; k < plan->vap_count && tcnt < ZMESH_WIRE_MAX_TSEP_SSIDS; ++k) {
		memset(&tsep[tcnt], 0, sizeof(tsep[tcnt]));
		(void)snprintf(tsep[tcnt].ssid, sizeof(tsep[tcnt].ssid),
			       "%s", plan->vaps[k].prof->ssid);
		tsep[tcnt].vlan_id = (plan->vaps[k].vlan_id >= 2U) ?
				     plan->vaps[k].vlan_id :
				     st->mgmt->active->mgmt_vlan;
		if (plan->vaps[k].vlan_id >= 2U)
			has_tagged = true;
		tcnt++;
	}
	if (!has_tagged)
		return;
	{
		struct zmesh_cmdu_writer w;
		size_t new_len = *txlen_io;
		w.buf = txbuf;
		w.cap = cap;
		w.len = *txlen_io - 3U; /* overwrite trailing EOM */
		w.overflow = false;
		if (zmesh_1905_append_traffic_sep_tlvs(
			    &w, st->mgmt->active->mgmt_vlan, 0U, tsep, tcnt) == ZMESH_OK &&
		    zmesh_cmdu_finish(&w, &new_len) == ZMESH_OK) {
			*txlen_io = new_len;
		}
	}
}

ZMESH_NOINLINE
static void handle_rx_wsc_m1(struct zmeshd_state *st, const uint8_t src_mac[6],
			     uint16_t mid, const struct zmesh_tlv_index *tlvs)
{
	const struct zmesh_tlv_span *wsc = zmesh_tlv_find(tlvs, ZMESH_TLV_WSC);
	const struct zmesh_tlv_span *rbc = zmesh_tlv_find(tlvs, ZMESH_TLV_AP_RADIO_BASIC_CAPS);
	const struct zmesh_tlv_span *rid = zmesh_tlv_find(tlvs, ZMESH_TLV_AP_RADIO_ID);
	const uint8_t *ruid = (rbc && rbc->len >= 6U) ? rbc->val :
			      ((rid && rid->len >= 6U) ? rid->val : st->net.local_mac);
	uint8_t *txbuf = st->tx_frag_buf;
	size_t txlen = 0U;
	int widx;
	uint8_t bands = ZMESH_RENEW_BANDS;
	const char *admit_reason = NULL;
	uint8_t rf[2] = { 0U, 0U };
	bool with_bh, with_rcfg, with_acl;
	int nidx;

	if (!wsc || zmesh_wsc_parse_m1_tlv(wsc->val, wsc->len, &st->wsc_sess) != ZMESH_OK)
		return;

	if (!wsc_m1_admit(st, src_mac, st->wsc_sess.enrollee_mac, &admit_reason)) {
		zmesh_wsc_session_clear(&st->wsc_sess);
		return;
	}

	memset(&st->rx_wnode, 0, sizeof(st->rx_wnode));
	memcpy(st->rx_wnode.al_mac,
	       !zmesh_mac_is_zero(st->wsc_sess.enrollee_mac) ?
	       st->wsc_sess.enrollee_mac : src_mac, 6U);
	st->rx_wnode.role = ZMESH_ROLE_AGENT;
	st->rx_wnode.backhaul = ZMESH_LINK_WIRED;
	st->rx_wnode.light_state = -1;
	if (st->wsc_sess.peer_vendor[0])
		(void)snprintf(st->rx_wnode.vendor, sizeof(st->rx_wnode.vendor), "%s",
			       st->wsc_sess.peer_vendor);
	if (st->wsc_sess.peer_model[0])
		(void)snprintf(st->rx_wnode.model, sizeof(st->rx_wnode.model), "%s",
			       st->wsc_sess.peer_model);
	if (st->wsc_sess.peer_serial[0])
		(void)snprintf(st->rx_wnode.serial_number, sizeof(st->rx_wnode.serial_number),
			       "%s", st->wsc_sess.peer_serial);
	widx = upsert_node_idx(st, &st->rx_wnode, NULL);
	if (widx >= 0) {
		(void)zmeshd_ir_identify_node(&st->ir, &st->nodes[widx],
					      st->wsc_sess.peer_vendor,
					      st->wsc_sess.peer_model);
		(void)zmeshd_ir_prepare_m2(&st->ir, &st->nodes[widx], &st->wsc_sess);
	}
	/*
	 * An M2 with the untouched profile would open a network "ZMesh" on the
	 * agent, bridged into this LAN. Once a profile is set, renew_tick() asks
	 * the node for a new M1.
	 */
	if (!profile_is_set(st)) {
		fprintf(stderr, "zmeshd: WSC M1 from %02x:%02x:%02x:%02x:%02x:%02x not answered, no Wi-Fi profile set\n",
			src_mac[0], src_mac[1], src_mac[2], src_mac[3], src_mac[4], src_mac[5]);
		zmesh_wsc_session_clear(&st->wsc_sess);
		return;
	}
	/* Stock ZTE runs WSC per band; other agents answer any Renew for all radios */
	if ((st->wsc_sess.peer_rf_bands == ZMESH_RENEW_2G ||
	     st->wsc_sess.peer_rf_bands == ZMESH_RENEW_5G) && wsc_peer_is_zte(st, src_mac, tlvs))
		bands = st->wsc_sess.peer_rf_bands;

	fprintf(stderr,
		"zmeshd: WSC M1 rx src=%02x:%02x:%02x:%02x:%02x:%02x ruid=%02x:%02x:%02x:%02x:%02x:%02x(%s) auth=0x%04x rf=0x%02x m1=%zu\n",
		src_mac[0], src_mac[1], src_mac[2], src_mac[3], src_mac[4], src_mac[5],
		ruid[0], ruid[1], ruid[2], ruid[3], ruid[4], ruid[5],
		(rbc && rbc->len >= 6U) ? "0x85" : ((rid && rid->len >= 6U) ? "0x82" : "fallback"),
		(unsigned)st->wsc_sess.peer_auth_flags,
		(unsigned)st->wsc_sess.peer_rf_bands,
		st->wsc_sess.m1_len);

	/* With the gate off nobody has admitted this node: no key for it */
	with_bh   = st->wps_gate && wsc_m1_has_cap(tlvs, ZMESH_EXT_CAP_BACKHAUL);
	with_rcfg = wsc_m1_has_cap(tlvs, ZMESH_EXT_CAP_RADIO_CFG);
	with_acl  = wsc_m1_has_cap(tlvs, ZMESH_EXT_CAP_ACL);
	nidx = find_node_idx(st, src_mac);
	if (nidx < 0)
		nidx = widx;
	if (nidx >= 0 && with_bh)
		st->node_renew[nidx].bh = true;
	if (nidx >= 0 && with_rcfg)
		st->node_renew[nidx].rcfg = true;
	if (nidx >= 0 && with_acl)
		st->node_renew[nidx].acl = true;

	/* EasyMesh Multi-AP Backhaul BSS (0x60 = FH|BH) when wireless/auto backhaul is enabled */
	st->wsc_sess.map_bss_flags = (st->bh_policy != ZMESH_BH_MODE_WIRED) ? 0x60U : 0x20U;

	if (wsc_m2_per_band(st, src_mac, ruid, mid, tlvs)) {
		wsc_m2_sent(st, src_mac, widx, bands);
	} else if (wsc_m2_split(st, tlvs, st->m2_intents, rf)) {
		if (build_own_m2(st, src_mac, ruid, mid, rf, nidx, with_bh, with_rcfg, with_acl,
				 &txlen) == ZMESH_OK) {
			append_r2_tsep_to_m2(st, nidx, tlvs, txbuf, sizeof(st->tx_frag_buf), &txlen);
			fprintf(stderr, "zmeshd: WSC M2 tx len=%zu ssid=%s, rf=0x%02x ssid=%s\n",
				txlen, st->m2_intents[0].ssid, (unsigned)rf[1],
				st->m2_intents[1].ssid);
			(void)zmeshd_net_send_l2(&st->net, src_mac, ZMESH_ETH_P_1905, txbuf, txlen);
			wsc_m2_sent(st, src_mac, widx, ZMESH_RENEW_BANDS);
		}
		zmesh_wipe_secret(st->m2_intents, sizeof(st->m2_intents));
	} else if (build_own_m2(st, src_mac, ruid, mid, rf, nidx, with_bh, with_rcfg, with_acl,
				&txlen) == ZMESH_OK) {
		const char *log_ssid = st->intent.ssid;
		uint8_t log_akm = st->intent.akm_mask;

		append_r2_tsep_to_m2(st, nidx, tlvs, txbuf, sizeof(st->tx_frag_buf), &txlen);
		if (st->intent.split_band) {
			if (st->wsc_sess.peer_rf_bands == 0x04U && st->intent.ssid_5gh[0]) {
				log_ssid = st->intent.ssid_5gh;
				if (st->intent.akm_mask_5gh != 0U)
					log_akm = st->intent.akm_mask_5gh;
			} else if ((st->wsc_sess.peer_rf_bands == 0x02U ||
				    st->wsc_sess.peer_rf_bands == 0x04U) &&
				   st->intent.ssid_5g[0]) {
				log_ssid = st->intent.ssid_5g;
				if (st->intent.akm_mask_5g != 0U)
					log_akm = st->intent.akm_mask_5g;
			}
		}
		fprintf(stderr, "zmeshd: WSC M2 tx len=%zu ssid=%s akm=0x%x map=0x%02x\n",
			txlen, log_ssid, (unsigned)log_akm,
			(unsigned)(st->wsc_sess.map_bss_flags ? st->wsc_sess.map_bss_flags : 0x20U));
		(void)zmeshd_net_send_l2(&st->net, src_mac, ZMESH_ETH_P_1905, txbuf, txlen);
		wsc_m2_sent(st, src_mac, widx, bands);
	}
	zmesh_wsc_session_clear(&st->wsc_sess);
}
#endif

/*
 * What a frame of node idx says beyond struct zmesh_node_ir, after its event
 * (NULL: the frame made none) was merged.
 */
ZMESH_NOINLINE
static void rx_node_ext(struct zmeshd_state *st, size_t idx, uint16_t msg_type,
			const struct zmesh_tlv_index *tlvs, const struct zmesh_node_ir *in)
{
	struct zmesh_node_ir *nd = &st->nodes[idx];
	struct zmesh_node_ext *ext = &st->node_ext[idx];
	const bool is_ext = strcmp(nd->proto_id, "zmesh_ext") == 0;
	struct zmesh_ext_caps_msg caps;
	uint8_t was_up[ZMESH_MAX_RADIOS][6], n = 0U, r, k;
	const uint8_t *p;
	size_t len = 0U;

	if (!is_ext && strcmp(nd->proto_id, "easymesh") != 0)
		return;
	if (!is_ext && tlvs) {
		const struct zmesh_tlv_span *mprof =
			zmesh_tlv_find(tlvs, ZMESH_TLV_MULTIAP_PROFILE);
		if (mprof && mprof->len >= 1U && mprof->val[0] >= 2U)
			nd->caps_mask |= (ZMESH_CAP_EASYMESH_R2 | ZMESH_CAP_8021Q_VAP);
	}
	p = is_ext ? zmesh_ext_find_sub(tlvs, ZMESH_EXT_SUB_CAPS, NULL, &len) : NULL;
	/*
	 * A slave may run a zmeshd beside its agent, with the same AL MAC. Only
	 * the agent sets the radios, so its word stands.
	 */
	if (p && in && zmesh_ext_parse_caps(p, len, &caps) == ZMESH_OK &&
	    ((caps.caps_bitmap & ZMESH_EXT_CAP_CONTROLLER_READY) == 0U || ext->caps == 0U ||
	     (ext->caps & ZMESH_EXT_CAP_CONTROLLER_READY) != 0U)) {
		ext->caps = caps.caps_bitmap;
		nd->ext_caps = caps.caps_bitmap;
		/* The port list is in other frames */
		nd->caps_mask = in->caps_mask | (nd->caps_mask & ZMESH_CAP_PORTS);
	}

	p = is_ext ? zmesh_ext_find_sub(tlvs, ZMESH_EXT_SUB_RADIO_STATE, NULL, &len) : NULL;
	if (p) {
		for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r)
			if (nd->radios[r].up)
				memcpy(was_up[n++], nd->radios[r].ruid, 6U);
		if (zmesh_ext_parse_radio_state(p, len, nd) != ZMESH_OK)
			return;
		ext->radio_state = true;
		for (r = 0U; r < nd->radio_count; ++r) {
			struct zmesh_radio_ir *rd = &nd->radios[r];

			for (k = 0U; in && k < in->radio_count && k < ZMESH_MAX_RADIOS; ++k)
				if (in->radios[k].ssid[0] &&
				    memcmp(in->radios[k].ruid, rd->ruid, 6U) == 0)
					memcpy(rd->ssid, in->radios[k].ssid, sizeof(rd->ssid));
			for (k = 0U; k < n && memcmp(was_up[k], rd->ruid, 6U) != 0; ++k)
				;
			if (rd->up && k == n)
				nr_push_forget(st, idx);
		}
		return;
	}
	if (!in || msg_type != ZMESH_CMDU_TOPO_RESPONSE)
		return;
	/* An older agent took over */
	ext->radio_state = false;
	if (!zmesh_tlv_find(tlvs, ZMESH_TLV_AP_OPER_BSS))
		return;
	/* The list of a Topology Response is complete */
	for (r = 0U, n = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
		for (k = 0U; k < in->radio_count && k < ZMESH_MAX_RADIOS; ++k)
			if (memcmp(in->radios[k].ruid, nd->radios[r].ruid, 6U) == 0)
				break;
		if (k == in->radio_count || k == ZMESH_MAX_RADIOS)
			continue;
		if (n != r)
			nd->radios[n] = nd->radios[r];
		n++;
	}
	nd->radio_count = n;
}

ZMESH_NOINLINE
static void handle_ext_fw_status(struct zmeshd_state *st,
				 const uint8_t src_mac[6],
				 const struct zmesh_tlv_index *tlvs)
{
	const uint8_t *p;
	size_t plen = 0U;
	uint8_t stage = 0U, err = 0U;
	char msg[96] = "", emsg[192], mac_s[18];
	const char *sname;
	FILE *fp;

	(void)st;
	p = zmesh_ext_find_sub(tlvs, ZMESH_EXT_SUB_FW_STATUS, NULL, &plen);
	if (!p || !zmesh_ext_parse_fw_status(p, plen, &stage, &err, msg, sizeof(msg)))
		return;
	sname = (stage == 1U) ? "downloaded" : (stage == 2U) ? "verified" :
		(stage == 3U) ? "flashing" : "error";
	(void)snprintf(mac_s, sizeof(mac_s), "%02x:%02x:%02x:%02x:%02x:%02x",
		       src_mac[0], src_mac[1], src_mac[2],
		       src_mac[3], src_mac[4], src_mac[5]);
	zmesh_json_escape(emsg, sizeof(emsg), msg);
	fp = fopen("/tmp/zmesh_fw_node_status.json.tmp", "w");
	if (!fp)
		return;
	fprintf(fp,
		"{\"node_id\":\"%s\",\"stage\":\"%s\",\"err\":%u,"
		"\"message\":\"%s\",\"ts\":%lu}\n",
		mac_s, sname, (unsigned)err, emsg,
		(unsigned long)time(NULL));
	fclose(fp);
	(void)rename("/tmp/zmesh_fw_node_status.json.tmp",
		     "/tmp/zmesh_fw_node_status.json");
	fprintf(stderr, "zmeshd: FW status from %s stage=%s err=%u %s\n",
		mac_s, sname, (unsigned)err, msg);
}

static void handle_ext_beacon_rep(struct zmeshd_state *st,
				  const struct zmesh_tlv_index *tlvs)
{
	const uint8_t *p;
	size_t plen = 0U;
	struct zmesh_beacon_rep_ir rep;
	uint8_t i;
	uint64_t now_ms;

	p = zmesh_ext_find_sub(tlvs, ZMESH_EXT_SUB_BEACON_REP, NULL, &plen);
	if (!p || zmesh_ext_parse_beacon_rep(p, plen, &rep) != ZMESH_OK)
		return;
	now_ms = zmesh_mono_ms();
	for (i = 0U; i < rep.count && i < ZMESH_BEACON_REP_MAX_ITEMS; ++i) {
		int rcpi_i = ((int)rep.items[i].rssi_dbm + 110) * 2;
		uint8_t rcpi = (rcpi_i < 0) ? 0U : ((rcpi_i > 220) ? 220U : (uint8_t)rcpi_i);

		zmeshd_roam_on_beacon_report(&st->roam, rep.sta_mac, 0U, 0U,
					     rep.items[i].bssid, rcpi, now_ms);
	}
}

ZMESHD_FUNC zmesh_err_t process_rx_cmdu(struct zmeshd_state *st,
				   const uint8_t src_mac[6], const uint8_t dst_mac[6],
				   uint16_t ethertype,
				   const uint8_t *payload, size_t payload_len,
				   struct zmesh_ir_event *ev_out)
{
	struct zmesh_cmdu_hdr hdr;
	struct zmesh_rx_frame rx;
	const struct zmesh_tlv_span *vt = NULL;
	const uint8_t *tlv_buf = NULL;
	size_t tlv_len = 0U;
	zmesh_err_t rc;
	uint16_t i;

	if (!st || !payload || payload_len < ZMESH_1905_HDR_LEN)
		return ZMESH_ERR_PARSE;
	if (!zmesh_mac_is_zero(st->net.local_mac) &&
	    memcmp(src_mac, st->net.local_mac, 6U) == 0)
		return ZMESH_OK;

	memset(&hdr, 0, sizeof(hdr));
	memset(&rx, 0, sizeof(rx));
	rx.ethertype   = ethertype;
	rx.payload     = payload;
	rx.payload_len = payload_len;
	memcpy(rx.src_mac, src_mac, 6U);
	memcpy(rx.dst_mac, dst_mac, 6U);

	if (ethertype == ZMESH_ETH_P_1905) {
		struct zmesh_mod_host_api host;

		hdr.version  = payload[0];
		hdr.msg_type = (uint16_t)(((uint16_t)payload[2] << 8) | (uint16_t)payload[3]);
		hdr.mid      = (uint16_t)(((uint16_t)payload[4] << 8) | (uint16_t)payload[5]);
		hdr.fid      = payload[6];
		hdr.flags    = payload[7];

		if (hdr.fid == 0U && (hdr.flags & ZMESH_1905_FLAG_LAST_FRAG) != 0U) {
			tlv_buf = payload + ZMESH_1905_HDR_LEN;
			tlv_len = payload_len - ZMESH_1905_HDR_LEN;
		} else {
			int rrc = cmdu_reassemble(st, src_mac, &hdr,
						  payload + ZMESH_1905_HDR_LEN,
						  payload_len - ZMESH_1905_HDR_LEN,
						  &tlv_buf, &tlv_len);
			if (rrc == 0) {
				if (ev_out)
					(void)snprintf(ev_out->summary, sizeof(ev_out->summary),
						       "fragment buffered");
				return ZMESH_OK;
			}
			if (rrc < 0)
				return ZMESH_ERR_PARSE;
		}

		build_host_api(st, &host);
		if (zmeshd_ir_dispatch_rx_cmdu(&st->ir, &host, src_mac, hdr.msg_type,
					       hdr.mid, hdr.flags, tlv_buf, tlv_len) > 0) {
			if (ev_out) {
				ev_out->kind = ZMESH_IR_EV_OEM_TELEMETRY;
				(void)snprintf(ev_out->summary, sizeof(ev_out->summary),
					       "handled by module");
			}
			return ZMESH_OK;
		}

		rc = zmesh_tlv_scan(tlv_buf, tlv_len, &st->rx_tlvs);
		if (rc != ZMESH_OK)
			return rc;
		rx.msg_type = hdr.msg_type;
		rx.tlvs     = &st->rx_tlvs;

		for (i = 0U; i < st->rx_tlvs.count; ++i) {
			if (st->rx_tlvs.items[i].type == ZMESH_TLV_VENDOR_SPECIFIC &&
			    st->rx_tlvs.items[i].len >= 3U) {
				vt = &st->rx_tlvs.items[i];
				memcpy(rx.oui, vt->val, 3U);
				rx.has_oui = true;
				break;
			}
		}

		if (hdr.msg_type == ZMESH_CMDU_VENDOR_SPECIFIC) {
			if (zmesh_ext_find_sub(&st->rx_tlvs, ZMESH_EXT_SUB_FW_STATUS, NULL, NULL)) {
				handle_ext_fw_status(st, src_mac, &st->rx_tlvs);
				return ZMESH_OK;
			}
			if (zmesh_ext_find_sub(&st->rx_tlvs, ZMESH_EXT_SUB_BEACON_REP, NULL, NULL)) {
				handle_ext_beacon_rep(st, &st->rx_tlvs);
				return ZMESH_OK;
			}
		}

		if (hdr.msg_type == ZMESH_CMDU_TOPO_NOTIFICATION)
			handle_rx_topo_notification(st, src_mac, &st->rx_tlvs);
		else if (hdr.msg_type == ZMESH_CMDU_CLIENT_STEER_BTM) {
			struct zmesh_btm_report_ev bev;
			if (zmesh_1905_parse_btm_report(&st->rx_tlvs, &bev) == ZMESH_OK) {
				zmeshd_roam_on_btm_report(
					&st->roam, bev.sta_mac, bev.status_code,
					bev.has_target_bssid ? bev.target_bssid : NULL,
					zmesh_mono_ms());
			}
			return ZMESH_OK;
		} else if (hdr.msg_type == ZMESH_CMDU_AP_METRICS_RESP ||
			   hdr.msg_type == ZMESH_CMDU_ASSOC_STA_METRICS_R) {
			int midx = find_node_idx(st, src_mac);
			if (midx >= 0) {
				st->nodes[midx].last_seen_ms = zmesh_mono_ms();
				rx_node_ext(st, (size_t)midx, hdr.msg_type, &st->rx_tlvs, NULL);
				for (i = 0U; !st->node_ext[midx].radio_state &&
				     i < st->rx_tlvs.count; ++i) {
					if (st->rx_tlvs.items[i].type == ZMESH_TLV_AP_METRICS)
						(void)zmesh_1905_apply_ap_metrics(
							st->rx_tlvs.items[i].val,
							st->rx_tlvs.items[i].len, &st->nodes[midx]);
				}
				parse_sta_link_metrics_tlvs(st, midx, &st->rx_tlvs);
			}
			return ZMESH_OK;
		}
	}

	rc = zmeshd_ir_translate_rx(&st->ir, &rx, &st->rx_ev);
	if (rc == ZMESH_OK) {
		bool is_new = false;
		int idx = upsert_node_idx(st, &st->rx_ev.node, &is_new);
		if (idx >= 0 && ethertype == ZMESH_ETH_P_1905) {
			rx_node_ext(st, (size_t)idx, hdr.msg_type, &st->rx_tlvs, &st->rx_ev.node);
			parse_assoc_clients_tlv(st, idx, &st->rx_tlvs, hdr.msg_type);
			if (hdr.msg_type == ZMESH_CMDU_ASSOC_STA_METRICS_R ||
			    hdr.msg_type == ZMESH_CMDU_AP_METRICS_RESP)
				parse_sta_link_metrics_tlvs(st, idx, &st->rx_tlvs);
			if (is_new && st->role == ZMESH_ROLE_CONTROLLER &&
			    strcmp(st->nodes[idx].proto_id, "tplink_tpds") != 0)
				send_topo_query_to(st, src_mac);
		}
		if (ev_out)
			*ev_out = st->rx_ev;
	}

	if (ethertype == ZMESH_ETH_P_1905 && st->role == ZMESH_ROLE_CONTROLLER) {
		uint8_t *txbuf = st->tx_frag_buf;
		size_t txlen = 0U;
		struct zmesh_ext_caps_msg ext;
		bool has_ext = false;

		fill_ctrl_ext_caps(st, &ext, &has_ext);

		if (hdr.msg_type == ZMESH_CMDU_AP_AUTOCFG_SEARCH) {
			const struct zmesh_tlv_span *fb =
				zmesh_tlv_find(&st->rx_tlvs, ZMESH_TLV_AUTOCFG_FREQ_BAND);
			uint8_t band = (fb && fb->len >= 1U) ? fb->val[0] : ZMESH_1905_BAND_5G;
			int nidx = find_node_idx(st, src_mac);
			bool zte_search = cmdu_has_zte_vendor_tlv(&st->rx_tlvs) ||
					  (nidx >= 0 && strcmp(st->nodes[nidx].vendor, "ZTE") == 0);
			if (zte_search)
				st->fh_cfg.zte_peer_seen = true;
			if (zmesh_1905_build_autocfg_resp(txbuf, sizeof(st->tx_frag_buf), &txlen,
							  hdr.mid, band,
							  has_ext ? &ext : NULL) == ZMESH_OK) {
				if (!st->fh_cfg.easymesh_std && zte_search) {
					(void)zmesh_1905_append_zte_dev_iden_ext(
						txbuf, sizeof(st->tx_frag_buf), &txlen,
						st->net.local_mac, st->fh_cfg.local_model, NULL);
				}
				(void)zmeshd_net_send_l2(&st->net, src_mac, ZMESH_ETH_P_1905,
							 txbuf, txlen);
			}
		} else if (hdr.msg_type == ZMESH_CMDU_TOPO_QUERY) {
			/* host_send_cmdu_frag() uses st->tx_frag_buf as its frame
			 * buffer, so build the TLV template in st->topo_resp_tlvs
			 * (kept in zmeshd_state rather than stack to stay under
			 * -Wframe-larger-than=1536) to avoid memcpy() overlap. */
			if (zmesh_1905_build_ctrl_topo_resp_tlvs(
					st->topo_resp_tlvs, sizeof(st->topo_resp_tlvs), &txlen,
					st->net.local_mac,
					st->topo_radios, topo_local_radios(st),
					st->local_hapd.clients, st->local_hapd.client_count,
					has_ext ? &ext : NULL) == ZMESH_OK) {
				(void)host_send_cmdu_frag(st, src_mac, ZMESH_CMDU_TOPO_RESPONSE,
							  hdr.mid, 0U, st->topo_resp_tlvs, txlen);
			}
		}
#ifndef ZMESH_NO_WSC
		else if (hdr.msg_type == ZMESH_CMDU_AP_AUTOCFG_WSC) {
			handle_rx_wsc_m1(st, src_mac, hdr.mid, &st->rx_tlvs);
		}
#endif
	}
	return rc;
}

ZMESHD_FUNC int host_send_autocfg_resp(void *host_ctx, const uint8_t dst_mac[6],
				       uint16_t mid, uint8_t band, bool include_ext)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	struct zmesh_ext_caps_msg ext;
	bool has_ext = false;
	uint8_t buf[256];
	size_t len = 0U;

	if (!st || !dst_mac)
		return (int)ZMESH_ERR_INVAL;
	if (include_ext)
		fill_ctrl_ext_caps(st, &ext, &has_ext);
	if (zmesh_1905_build_autocfg_resp(buf, sizeof(buf), &len, mid, band,
					  has_ext ? &ext : NULL) != ZMESH_OK)
		return (int)ZMESH_ERR_NOSPC;
	return (int)zmeshd_net_send_l2(&st->net, dst_mac, ZMESH_ETH_P_1905, buf, len);
}

ZMESHD_FUNC int host_send_ctrl_topo_resp(void *host_ctx, const uint8_t dst_mac[6],
					 uint16_t mid, bool include_ext)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	struct zmesh_ext_caps_msg ext;
	bool has_ext = false;
	size_t txlen = 0U;

	if (!st || !dst_mac)
		return (int)ZMESH_ERR_INVAL;
	if (include_ext)
		fill_ctrl_ext_caps(st, &ext, &has_ext);
	if (zmesh_1905_build_ctrl_topo_resp_tlvs(
			st->topo_resp_tlvs, sizeof(st->topo_resp_tlvs), &txlen,
			st->net.local_mac,
			st->topo_radios, topo_local_radios(st),
			st->local_hapd.clients, st->local_hapd.client_count,
			has_ext ? &ext : NULL) != ZMESH_OK)
		return (int)ZMESH_ERR_NOSPC;
	return host_send_cmdu_frag(st, dst_mac, ZMESH_CMDU_TOPO_RESPONSE,
				   mid, 0U, st->topo_resp_tlvs, txlen);
}

ZMESHD_FUNC int host_send_topo_query(void *host_ctx, const uint8_t dst_mac[6])
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;

	if (!st || !dst_mac)
		return (int)ZMESH_ERR_INVAL;
	send_topo_query_to(st, dst_mac);
	return (int)ZMESH_OK;
}

ZMESHD_FUNC bool send_autocfg_renew(struct zmeshd_state *st, const uint8_t dst_mac[6], uint8_t rf)
{
	static const uint8_t bands[2] = { ZMESH_1905_BAND_24G, ZMESH_1905_BAND_5G };
	static const uint8_t rf_bit[2] = { ZMESH_RENEW_2G, ZMESH_RENEW_5G };
	uint8_t txbuf[256];
	size_t txlen = 0U;
	size_t i;
	bool ok = false;

	if (!st || st->role != ZMESH_ROLE_CONTROLLER || st->net.l2_fd < 0)
		return false;
	for (i = 0U; i < 2U; ++i) {
		if ((rf & rf_bit[i]) == 0U)
			continue;
		if (zmesh_1905_build_autocfg_renew(txbuf, sizeof(txbuf), &txlen,
						   ++st->mid_seq, st->net.local_mac,
						   bands[i]) == ZMESH_OK) {
			/* A unicast CMDU is not relayed */
			if ((dst_mac[0] & 0x01U) == 0U)
				txbuf[7] &= (uint8_t)~ZMESH_1905_FLAG_RELAY;
			if (zmeshd_net_send_l2(&st->net, dst_mac, ZMESH_ETH_P_1905,
					       txbuf, txlen) == ZMESH_OK)
				ok = true;
		}
	}
	return ok;
}

ZMESHD_FUNC bool broadcast_autocfg_renew(struct zmeshd_state *st)
{
	return send_autocfg_renew(st, ZMESH_1905_MCAST_MAC, ZMESH_RENEW_BANDS);
}

#ifndef ZMESH_NO_WSC
/*
 * The Wi-Fi profile was loaded or synced: when the names, keys or encryption
 * are not the ones from before, every node has to fetch them again. Guest,
 * IoT and hidden only reach stock ZTE nodes (all_bss), and only with zte_acd
 * on. The MAC list also goes to our own agents.
 */
ZMESHD_FUNC void renew_profile_loaded(struct zmeshd_state *st)
{
	uint32_t crc = 0xFFFFFFFFU, crc_all, crc_bh, crc_acl, pol;
	bool changed;
	size_t i;

	fronthaul_rebuild(st);
	for (i = 0U; i < ZMESH_HOST_BANDS; ++i) {
		const struct zmesh_host_bss *p = &st->fh.band[i].bss[0];

		crc = nr_crc32_step(crc, p->ssid, sizeof(p->ssid));
		crc = nr_crc32_step(crc, p->passphrase, sizeof(p->passphrase));
		crc = nr_crc32_step(crc, &p->akm_mask, sizeof(p->akm_mask));
	}
	crc_all = !st->fh_cfg.zte_acd ? crc :
		  nr_crc32_step(0xFFFFFFFFU, &st->fh, sizeof(st->fh));
	crc_bh = nr_crc32_step(0xFFFFFFFFU, &st->bh, sizeof(st->bh));
	/* 11r is not in it: FT_CONFIG changes that without a new M2 */
	pol = ((uint32_t)zmeshd_ft_mdid(st) << 8) |
	      (st->roam_cfg.roam_11k ? 1U : 0U) | (st->roam_cfg.roam_11v ? 2U : 0U);
	crc_acl = nr_crc32_step(0xFFFFFFFFU, st->fh.acl_macs, (size_t)st->fh.acl_cnt * 6U);
	crc_acl = nr_crc32_step(crc_acl, &st->fh_cfg.acl_policy, sizeof(st->fh_cfg.acl_policy));
	changed = crc != st->profile_crc;
	for (i = 0U; i < ZMESH_MAX_NODES; ++i) {
		if (changed || (crc_all != st->profile_crc_all && st->node_renew[i].all_bss) ||
		    (crc_bh != st->profile_crc_bh && st->node_renew[i].bh) ||
		    (pol != st->profile_policy && st->node_renew[i].rcfg) ||
		    (crc_acl != st->profile_crc_acl && st->node_renew[i].acl))
			memset(&st->node_renew[i], 0, sizeof(st->node_renew[i]));
	}
	st->profile_crc     = crc;
	st->profile_crc_all = crc_all;
	st->profile_crc_bh  = crc_bh;
	st->profile_policy  = pol;
	st->profile_crc_acl = crc_acl;
}

/* A 1905 agent whose M1 comes to handle_rx_wsc_m1() */
ZMESHD_FUNC bool node_is_wsc_agent(const struct zmesh_node_ir *nd)
{
	/* tplink_tpds pairs on its own; owrt_ubus and aimesh are no 1905 agents */
	return nd->role != ZMESH_ROLE_CONTROLLER &&
	       (strcmp(nd->proto_id, "easymesh") == 0 ||
		strcmp(nd->proto_id, "zte_oem") == 0 ||
		strcmp(nd->proto_id, "zmesh_ext") == 0);
}

/* ... and would be answered */
static bool renew_node_ok(struct zmeshd_state *st, const struct zmesh_node_ir *nd)
{
	return node_is_wsc_agent(nd) && !host_is_node_unbound(st, nd->al_mac) && wsc_peer_is_ours(st, nd->al_mac);
}

/*
 * The multicast Renew at start and on a sync goes out once. A node that was
 * away or lost it would keep the old Wi-Fi until the next one, so ask every
 * online node that has got no M2 since the profile was loaded again, by
 * unicast: nodes that are up to date must not see it, a Renew makes any agent
 * redo WSC. A stock ZTE agent that has fetched one band is asked for the other
 * one only. Stock ZTE controllers do the same (up to three times, 5 s apart),
 * prplMesh sends unicast Renews too, and agents of both, and zmesh-agent, do
 * not look at the destination.
 *
 * Waits 10 s, 30 s, 60 s, then 5 min; 10 s at least after coming online. An
 * agent that never answers, or whose M1 matches no node, gets ZMESH_RENEW_TRIES_*
 * of them per profile. Coming online does not start the count again: a node
 * heard about once a minute goes offline and online all the time. None goes to
 * a node that was silent for a while, so an absence does not use them up. One
 * node per tick, so several do not run WSC at the same moment.
 */
ZMESHD_FUNC void renew_tick(struct zmeshd_state *st, uint64_t now_ms)
{
	static const uint32_t wait_ms[4] = { ZMESH_RENEW_WAIT_MS, 30000U, 60000U, 300000U };
	bool sent = false;
	char mac_s[18];
	size_t i;

	if (st->role != ZMESH_ROLE_CONTROLLER || !st->net.l2_active || !profile_is_set(st))
		return;
	for (i = 0U; i < st->node_count; ++i) {
		const struct zmesh_node_ir *nd = &st->nodes[i];
		struct zmesh_node_renew *r = &st->node_renew[i];
		unsigned int max;

		if (!nd->online) {
			r->online = false;
			continue;
		}
		if (!r->online) {
			r->online = true;
			if (r->next_ms < now_ms + wait_ms[0])
				r->next_ms = now_ms + wait_ms[0];
		}
		max = (strcmp(nd->proto_id, "zmesh_ext") == 0) ?
		      ZMESH_RENEW_TRIES_EXT : ZMESH_RENEW_TRIES_STD;
		if (sent || r->bands == ZMESH_RENEW_BANDS || r->tries >= max ||
		    now_ms < r->next_ms || now_ms > nd->last_seen_ms + ZMESH_RENEW_HEARD_MS)
			continue;
		if (!renew_node_ok(st, nd)) {
			r->next_ms = now_ms + wait_ms[0];
			continue;
		}
		r->tries++;
		r->next_ms = now_ms + wait_ms[r->tries < 3U ? r->tries : 3U];
		zmesh_format_mac(nd->al_mac, mac_s);
		fprintf(stderr, "zmeshd: %s has not fetched the current Wi-Fi profile (bands 0x%02x), Renew %u/%u\n",
			mac_s, (unsigned)r->bands, (unsigned)r->tries, max);
		(void)send_autocfg_renew(st, nd->al_mac, ZMESH_RENEW_BANDS & (uint8_t)~r->bands);
		sent = true;
	}
}
#endif

/* ---- Stack-Isolated JSON-RPC Method Handlers (FG-ZRM-37) ---- */
