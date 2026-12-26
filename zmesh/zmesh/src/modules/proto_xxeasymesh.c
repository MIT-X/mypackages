/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * proto_xxeasymesh.c — XxEasyMesh original-firmware protocol driver
 *
 * Standard IEEE 1905.1 / WFA EasyMesh is handled by proto_easymesh.c and the
 * common zmesh_1905 codec. This module owns ONLY vendor-specific extensions
 * and quirks for stock EasyMesh/FTTR firmware:
 *   - H3C HL202-DU (OUI 44:76:09, MTK Turnkey p1905_managerd + mapd)
 *   - Realtek RTL8198D/TYFCA1 (Realtek stock EasyMesh)
 * Future vendor-specific protocols belong here, not in zmeshd core.
 */
#include "zmesh_1905.h"
#include "zmesh_mod_abi.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

static uint16_t g_xem_mid = 700U;

static int xem_ci_contains(const char *hay, const char *needle)
{
	size_t nlen;

	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen(needle);
	while (*hay) {
		if (strncasecmp(hay, needle, nlen) == 0)
			return 1;
		hay++;
	}
	return 0;
}

static int xem_payload_has(const uint8_t *buf, size_t len, const char *needle)
{
	size_t nlen, i;

	if (!buf || !needle || !needle[0])
		return 0;
	nlen = strlen(needle);
	if (len < nlen)
		return 0;
	for (i = 0U; i + nlen <= len; ++i) {
		if (memcmp(buf + i, needle, nlen) == 0)
			return 1;
	}
	return 0;
}

static int xem_is_h3c_mac(const uint8_t mac[6])
{
	return mac && mac[0] == 0x44U && mac[1] == 0x76U && mac[2] == 0x09U;
}

static int xem_is_h3c_node(const struct zmesh_node_ir *t)
{
	if (!t)
		return 0;
	if (strcmp(t->profile_id, "h3c_hl202du") == 0)
		return 1;
	if (xem_is_h3c_mac(t->al_mac))
		return 1;
	return xem_ci_contains(t->vendor, "H3C");
}

static int xem_is_realtek_node(const struct zmesh_node_ir *t)
{
	if (!t)
		return 0;
	if (strcmp(t->profile_id, "realtek_tyfca1") == 0)
		return 1;
	return xem_ci_contains(t->model, "RTL8198D") ||
	       xem_ci_contains(t->model, "RTL9617C") ||
	       xem_ci_contains(t->model, "TYFCA1") ||
	       xem_ci_contains(t->vendor, "Realtek");
}

static int xem_frame_is_realtek(const struct zmesh_rx_frame *rx)
{
	if (!rx)
		return 0;
	if (rx->has_oui && memcmp(rx->oui, ZMESH_EXT_OUI, 3U) == 0)
		return 0;
	if (rx->payload &&
	    (xem_payload_has(rx->payload, rx->payload_len, "RTL8198D") ||
	     xem_payload_has(rx->payload, rx->payload_len, "RTL9617C") ||
	     xem_payload_has(rx->payload, rx->payload_len, "Realtek")))
		return 1;
	return 0;
}

static int xem_match(const struct zmesh_rx_frame *rx)
{
	if (!rx || rx->ethertype != ZMESH_ETH_P_1905)
		return 0;
	if (rx->has_oui && memcmp(rx->oui, ZMESH_EXT_OUI, 3U) == 0)
		return 0;
	if (xem_is_h3c_mac(rx->src_mac) || xem_frame_is_realtek(rx))
		return 85;
	return 0;
}

static void xem_fill_identity(struct zmesh_node_ir *n, int h3c)
{
	if (h3c) {
		(void)snprintf(n->profile_id, sizeof(n->profile_id), "h3c_hl202du");
		(void)snprintf(n->vendor, sizeof(n->vendor), "H3C");
		(void)snprintf(n->model, sizeof(n->model), "H3C HL202-DU");
	} else {
		(void)snprintf(n->profile_id, sizeof(n->profile_id), "realtek_tyfca1");
		(void)snprintf(n->vendor, sizeof(n->vendor), "Realtek");
		(void)snprintf(n->model, sizeof(n->model), "TYFCA1");
	}
	(void)snprintf(n->proto_id, sizeof(n->proto_id), "xxeasymesh");
}

static zmesh_err_t xem_decode(const struct zmesh_rx_frame *rx,
			      struct zmesh_ir_event *ev)
{
	const struct zmesh_tlv_span *al, *dev, *svc;
	uint8_t map_ver = 1U;

	if (!rx || !ev)
		return ZMESH_ERR_INVAL;
	memset(ev, 0, sizeof(*ev));
	memcpy(ev->src_mac, rx->src_mac, 6U);
	memcpy(ev->node.al_mac, rx->src_mac, 6U);
	if (rx->tlvs) {
		al = zmesh_tlv_find(rx->tlvs, ZMESH_TLV_AL_MAC);
		if (al && al->len >= 6U)
			memcpy(ev->node.al_mac, al->val, 6U);
		else {
			dev = zmesh_tlv_find(rx->tlvs, ZMESH_TLV_DEVICE_INFO);
			if (dev && dev->len >= 6U)
				memcpy(ev->node.al_mac, dev->val, 6U);
		}
		svc = zmesh_tlv_find(rx->tlvs, ZMESH_TLV_SUPPORTED_SERVICE);
		if (svc && svc->len >= 2U && svc->val[0] >= 1U &&
		    svc->val[1] == ZMESH_MAP_SVC_CONTROLLER)
			ev->node.role = ZMESH_ROLE_CONTROLLER;
		else
			ev->node.role = ZMESH_ROLE_AGENT;
		zmesh_1905_extract_topo_tlvs(rx->tlvs, &ev->node);
	} else {
		ev->node.role = ZMESH_ROLE_AGENT;
	}
	ev->node.caps_mask |= ZMESH_CAP_STEER;
	ev->node.light_state = -1;
	ev->node.backhaul = ZMESH_LINK_WIRED;
	ev->node.online = true;
	ev->node.last_seen_ms = zmesh_mono_ms();
	xem_fill_identity(&ev->node, xem_is_h3c_mac(ev->node.al_mac) ||
			  xem_is_h3c_mac(rx->src_mac) ? 1 : 0);

	switch (rx->msg_type) {
	case ZMESH_CMDU_TOPO_RESPONSE:
		ev->kind = ZMESH_IR_EV_TOPO_UPDATE;
		break;
	case ZMESH_CMDU_AP_AUTOCFG_SEARCH:
	case ZMESH_CMDU_AP_AUTOCFG_RESP:
	case ZMESH_CMDU_AP_AUTOCFG_WSC:
	case ZMESH_CMDU_AP_AUTOCFG_RENEW:
		ev->kind = ZMESH_IR_EV_AP_AUTOCFG;
		break;
	case ZMESH_CMDU_CLIENT_STEER_BTM:
		ev->kind = ZMESH_IR_EV_STA_ROAM;
		break;
	default:
		ev->kind = ZMESH_IR_EV_NODE_SEEN;
		break;
	}
	(void)snprintf(ev->source_proto, sizeof(ev->source_proto), "xxeasymesh");
	(void)snprintf(ev->summary, sizeof(ev->summary),
		       "XxEasyMesh 1905 CMDU 0x%04x (R%u)",
		       (unsigned)rx->msg_type, (unsigned)map_ver);
	return ZMESH_OK;
}

static zmesh_err_t xem_lower_intent(const struct zmesh_node_ir *target,
				    const struct zmesh_intent_ir *intent,
				    struct zmesh_tx_frame *tx_out)
{
	uint8_t band;

	if (!target || !intent || !tx_out)
		return ZMESH_ERR_INVAL;
	memset(tx_out, 0, sizeof(*tx_out));
	tx_out->ethertype = ZMESH_ETH_P_1905;
	memcpy(tx_out->dst_mac, ZMESH_1905_MCAST_MAC, 6U);
	band = (intent->channel_5g > 0U) ? ZMESH_1905_BAND_5G : ZMESH_1905_BAND_24G;
	return zmesh_1905_build_autocfg_renew(tx_out->buf, sizeof(tx_out->buf), &tx_out->len,
					      g_xem_mid++, target->al_mac, band);
}

static zmesh_err_t xem_lower_roam(const struct zmesh_node_ir *target,
				  const struct zmesh_roam_req_ir *req,
				  struct zmesh_tx_frame *tx_out)
{
	if (!target || !req || !tx_out)
		return ZMESH_ERR_INVAL;
	memset(tx_out, 0, sizeof(*tx_out));
	tx_out->ethertype = ZMESH_ETH_P_1905;
	memcpy(tx_out->dst_mac, target->al_mac, 6U);
	return zmesh_1905_build_client_steer(tx_out->buf, sizeof(tx_out->buf), &tx_out->len,
					     g_xem_mid++, req);
}

static uint16_t xem_bw_from_htmode(const char *htmode)
{
	if (!htmode || !htmode[0] || strcasecmp(htmode, "auto") == 0)
		return 0U;
	if (strstr(htmode, "320"))
		return 320U;
	if (strstr(htmode, "160"))
		return 160U;
	if (strstr(htmode, "80"))
		return 80U;
	if (strstr(htmode, "40"))
		return 40U;
	if (strstr(htmode, "20"))
		return 20U;
	return 0U;
}

static int xem_pick_radio(const struct zmesh_node_ir *target, uint8_t band,
			  uint8_t ruid_out[6], uint16_t *bw_out)
{
	uint8_t i;

	if (!target || band > 1U)
		return -1;
	for (i = 0U; i < target->radio_count && i < ZMESH_MAX_RADIOS; ++i) {
		const struct zmesh_radio_ir *r = &target->radios[i];
		bool band_ok;

		if (!r->present)
			continue;
		if (r->band == 2U)
			band_ok = false; /* 6 GHz must not match 2.4/5 GHz */
		else if (r->channel > 0U)
			band_ok = (band == 0U) ? (r->channel <= 14U) : (r->channel > 14U);
		else
			band_ok = (r->band == band);
		if (!band_ok)
			continue;
		if (!zmesh_mac_is_zero(r->ruid))
			memcpy(ruid_out, r->ruid, 6U);
		else if (!zmesh_mac_is_zero(r->bssid))
			memcpy(ruid_out, r->bssid, 6U);
		else
			continue;
		if (bw_out)
			*bw_out = r->bw_mhz;
		return 0;
	}
	return -1;
}

static int8_t xem_power_from_action(const struct zmesh_action_ir *act)
{
	if (!act)
		return 0;
	if (act->txpower_dbm > 0)
		return act->txpower_dbm;
	if (act->txpower_dbm < 0)
		return -1;
	if (strcasecmp(act->power_level, "high") == 0)
		return 30;
	if (strcasecmp(act->power_level, "middle") == 0)
		return 20;
	if (strcasecmp(act->power_level, "low") == 0)
		return 10;
	if (strcasecmp(act->power_level, "0") == 0)
		return 30;
	if (strcasecmp(act->power_level, "1") == 0)
		return 20;
	if (strcasecmp(act->power_level, "2") == 0)
		return 10;
	return 0;
}

static const uint8_t xem_rtk_2g20[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
static const uint8_t xem_rtk_2g40a[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
static const uint8_t xem_rtk_2g40b[] = { 5, 6, 7, 8, 9, 10, 11, 12, 13 };
static const uint8_t xem_rtk_5g80[] = { 42, 58, 106, 122, 138, 155 };
static const uint8_t xem_rtk_5g160[] = { 50, 114 };

static const uint8_t xem_rtk_5g20_u1[] = { 36, 40, 44, 48 };
static const uint8_t xem_rtk_5g20_u2[] = { 52, 56, 60, 64 };
static const uint8_t xem_rtk_5g20_u3[] = { 100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144 };
static const uint8_t xem_rtk_5g20_u4[] = { 149, 153, 157, 161, 165, 169 };
static const uint8_t xem_rtk_5g40_a[] = { 36, 44 };
static const uint8_t xem_rtk_5g40_b[] = { 40, 48 };
static const uint8_t xem_rtk_5g40_c[] = { 52, 60 };
static const uint8_t xem_rtk_5g40_d[] = { 56, 64 };
static const uint8_t xem_rtk_5g40_e[] = { 100, 108, 116, 124, 132, 140 };
static const uint8_t xem_rtk_5g40_f[] = { 104, 112, 120, 128, 136, 144 };
static const uint8_t xem_rtk_5g40_g[] = { 149, 157 };
static const uint8_t xem_rtk_5g40_h[] = { 153, 161 };

struct xem_rtk_ch_group {
	uint8_t op;
	const uint8_t *chs;
	uint8_t n;
};

static const struct xem_rtk_ch_group xem_rtk_5g20_groups[] = {
	{ 115, xem_rtk_5g20_u1, 4 },
	{ 118, xem_rtk_5g20_u2, 4 },
	{ 121, xem_rtk_5g20_u3, 12 },
	{ 125, xem_rtk_5g20_u4, 6 },
};
static const struct xem_rtk_ch_group xem_rtk_5g40_groups[] = {
	{ 116, xem_rtk_5g40_a, 2 },
	{ 117, xem_rtk_5g40_b, 2 },
	{ 119, xem_rtk_5g40_c, 2 },
	{ 120, xem_rtk_5g40_d, 2 },
	{ 122, xem_rtk_5g40_e, 6 },
	{ 123, xem_rtk_5g40_f, 6 },
	{ 126, xem_rtk_5g40_g, 2 },
	{ 127, xem_rtk_5g40_h, 2 },
};

static bool xem_rtk_contains(const uint8_t *chs, uint8_t n, uint8_t ch)
{
	uint8_t i;
	for (i = 0U; i < n; ++i) {
		if (chs[i] == ch)
			return true;
	}
	return false;
}

static uint8_t xem_rtk_5g_center(uint8_t ch, uint16_t bw)
{
	if (bw >= 160U) {
		if (ch >= 36U && ch <= 64U)
			return 50U;
		if (ch >= 100U && ch <= 128U)
			return 114U;
		return ch;
	}
	if (bw >= 80U) {
		if (ch >= 36U && ch <= 48U)
			return 42U;
		if (ch >= 52U && ch <= 64U)
			return 58U;
		if (ch >= 100U && ch <= 112U)
			return 106U;
		if (ch >= 116U && ch <= 128U)
			return 122U;
		if (ch >= 132U && ch <= 144U)
			return 138U;
		if (ch >= 149U && ch <= 161U)
			return 155U;
	}
	return ch;
}

static bool xem_rtk_put_group(uint8_t *val, size_t cap, size_t *off, uint8_t *count,
			  uint8_t op, const uint8_t *chs, uint8_t n, uint8_t pref)
{
	if (*off + 3U + n + 1U > cap || n == 0U)
		return false;
	val[(*off)++] = op;
	val[(*off)++] = n;
	memcpy(val + *off, chs, n);
	*off += n;
	val[(*off)++] = (uint8_t)((pref & 0x0FU) << 4);
	(*count)++;
	return true;
}

static bool xem_rtk_build_pref_table(uint8_t *val, size_t cap, size_t *off,
				 uint8_t band, uint8_t ch, uint16_t bw)
{
	uint8_t count = 0U;
	size_t i;

	*off = 7U; /* RadioID(6) + NumOpClass(1) */
	if (band == 0U) {
		if (bw == 40U) {
			if (!xem_rtk_put_group(val, cap, off, &count, 83U, xem_rtk_2g40a,
					   sizeof(xem_rtk_2g40a), 0U) ||
			    !xem_rtk_put_group(val, cap, off, &count, 84U, xem_rtk_2g40b,
					   sizeof(xem_rtk_2g40b), 0U))
				return false;
			if (xem_rtk_contains(xem_rtk_2g40a, sizeof(xem_rtk_2g40a), ch))
				(void)xem_rtk_put_group(val, cap, off, &count, 83U, &ch, 1U, 15U);
			if (xem_rtk_contains(xem_rtk_2g40b, sizeof(xem_rtk_2g40b), ch))
				(void)xem_rtk_put_group(val, cap, off, &count, 84U, &ch, 1U, 15U);
		} else {
			if (!xem_rtk_put_group(val, cap, off, &count, 81U, xem_rtk_2g20,
					   sizeof(xem_rtk_2g20), 0U))
				return false;
			(void)xem_rtk_put_group(val, cap, off, &count, 81U, &ch, 1U, 15U);
		}
		val[6] = count;
		return true;
	}

	for (i = 0U; i < sizeof(xem_rtk_5g20_groups) / sizeof(xem_rtk_5g20_groups[0]); ++i) {
		if (!xem_rtk_put_group(val, cap, off, &count, xem_rtk_5g20_groups[i].op,
				   xem_rtk_5g20_groups[i].chs, xem_rtk_5g20_groups[i].n, 0U))
			return false;
	}
	for (i = 0U; i < sizeof(xem_rtk_5g20_groups) / sizeof(xem_rtk_5g20_groups[0]); ++i) {
		if (xem_rtk_contains(xem_rtk_5g20_groups[i].chs, xem_rtk_5g20_groups[i].n, ch))
			(void)xem_rtk_put_group(val, cap, off, &count, xem_rtk_5g20_groups[i].op,
					    &ch, 1U, 15U);
	}
	if (bw == 40U) {
		for (i = 0U; i < sizeof(xem_rtk_5g40_groups) / sizeof(xem_rtk_5g40_groups[0]); ++i) {
			if (!xem_rtk_put_group(val, cap, off, &count, xem_rtk_5g40_groups[i].op,
					   xem_rtk_5g40_groups[i].chs, xem_rtk_5g40_groups[i].n, 0U))
				return false;
		}
		for (i = 0U; i < sizeof(xem_rtk_5g40_groups) / sizeof(xem_rtk_5g40_groups[0]); ++i) {
			if (xem_rtk_contains(xem_rtk_5g40_groups[i].chs, xem_rtk_5g40_groups[i].n, ch))
				(void)xem_rtk_put_group(val, cap, off, &count, xem_rtk_5g40_groups[i].op,
						    &ch, 1U, 15U);
		}
	} else if (bw >= 80U) {
		uint8_t center = xem_rtk_5g_center(ch, bw);
		if (bw >= 160U && xem_rtk_contains(xem_rtk_5g160, sizeof(xem_rtk_5g160), center)) {
			if (!xem_rtk_put_group(val, cap, off, &count, 129U, xem_rtk_5g160,
					   sizeof(xem_rtk_5g160), 0U))
				return false;
			(void)xem_rtk_put_group(val, cap, off, &count, 129U, &center, 1U, 15U);
		} else {
			uint8_t c80 = xem_rtk_5g_center(ch, 80U);
			if (!xem_rtk_put_group(val, cap, off, &count, 128U, xem_rtk_5g80,
					   sizeof(xem_rtk_5g80), 0U))
				return false;
			(void)xem_rtk_put_group(val, cap, off, &count, 128U, &c80, 1U, 15U);
		}
	}
	val[6] = count;
	return true;
}

static zmesh_err_t xem_build_realtek_0x8006(uint8_t *buf, size_t cap, size_t *out_len,
					     uint16_t mid, const uint8_t src_al[6],
					     const uint8_t dst_al[6],
					     const uint8_t radio_id[6],
					     uint8_t band, uint8_t channel,
					     uint16_t bw, int8_t txpower_dbm)
{
	struct zmesh_cmdu_writer w;
	uint8_t pref[384];
	uint8_t tp[7];
	size_t off = 0U;
	zmesh_err_t rc;

	(void)src_al;
	(void)dst_al;
	if (channel == 0U && txpower_dbm == 0)
		return ZMESH_ERR_INVAL;
	zmesh_cmdu_init(&w, buf, cap, ZMESH_CMDU_CHANNEL_SEL_REQ, mid,
			ZMESH_1905_FLAG_LAST_FRAG);
	if (channel > 0U) {
		if (!xem_rtk_build_pref_table(pref, sizeof(pref), &off, band, channel, bw))
			return ZMESH_ERR_NOSPC;
		memcpy(pref, radio_id, 6U);
		rc = zmesh_cmdu_put_tlv(&w, ZMESH_TLV_CHANNEL_PREFERENCE, pref, (uint16_t)off);
		if (rc != ZMESH_OK)
			return rc;
	}
	if (txpower_dbm != 0) {
		memcpy(tp, radio_id, 6U);
		tp[6] = (uint8_t)txpower_dbm;
		rc = zmesh_cmdu_put_tlv(&w, ZMESH_TLV_TRANSMIT_POWER_LIMIT, tp, sizeof(tp));
		if (rc != ZMESH_OK)
			return rc;
	}
	return zmesh_cmdu_finish(&w, out_len);
}

static zmesh_err_t xem_exec_action(const struct zmesh_mod_host_api *host,
				   struct zmesh_node_ir *target,
				   const struct zmesh_action_ir *act)
{
	uint8_t ruid[6];
	uint8_t channel = 0U;
	uint16_t bw = 0U;
	int8_t tp = 0;
	int h3c, realtek;
	uint8_t buf[512];
	size_t len = 0U;
	uint16_t mid;
	zmesh_err_t rc;

	if (!host || !target || !act || !host->send_l2)
		return ZMESH_ERR_INVAL;
	if (strcmp(target->proto_id, "xxeasymesh") != 0)
		return ZMESH_ERR_UNSUPPORTED;
	if (act->kind != ZMESH_ACT_RADIO_CFG && act->kind != ZMESH_ACT_TXPOWER)
		return ZMESH_ERR_UNSUPPORTED;
	if (act->band > 1U)
		return ZMESH_ERR_UNSUPPORTED;
	if (xem_pick_radio(target, act->band, ruid, &bw) != 0)
		return ZMESH_ERR_NOENT;

	h3c = xem_is_h3c_node(target);
	realtek = xem_is_realtek_node(target);

	if (act->kind == ZMESH_ACT_RADIO_CFG) {
		channel = act->channel;
		if (channel == 0U)
			return ZMESH_OK;
		if (h3c && act->band == 0U) {
			fprintf(stderr,
				"xxeasymesh: H3C 2.4G channel change is vendor-unsupported; ignored\n");
			return ZMESH_OK;
		}
		bw = xem_bw_from_htmode(act->htmode);
		if (bw == 0U) {
			uint8_t i;
			for (i = 0U; i < target->radio_count && i < ZMESH_MAX_RADIOS; ++i) {
				if (target->radios[i].present &&
				    target->radios[i].band == act->band &&
				    target->radios[i].bw_mhz > 0U) {
					bw = target->radios[i].bw_mhz;
					break;
				}
			}
		}
		if (bw == 0U)
			bw = (act->band == 0U) ? 20U : 80U;
	} else {
		tp = xem_power_from_action(act);
		if (tp == 0)
			return ZMESH_ERR_INVAL;
	}

	mid = host->next_mid ? host->next_mid(host->host_ctx) : g_xem_mid++;
	if (realtek) {
		rc = xem_build_realtek_0x8006(buf, sizeof(buf), &len, mid,
					      host->local_al_mac, target->al_mac, ruid,
					      act->band, channel, bw, tp);
	} else {
		rc = zmesh_1905_build_channel_sel_req(buf, sizeof(buf), &len, mid,
						      host->local_al_mac, target->al_mac, ruid,
						      act->band, channel, bw, tp);
	}
	if (rc != ZMESH_OK)
		return rc;
	rc = (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
					ZMESH_ETH_P_1905, buf, len);
	if (rc == ZMESH_OK) {
		fprintf(stderr,
			"xxeasymesh: 0x8006 tx to %02x:%02x:%02x:%02x:%02x:%02x "
			"band=%u ch=%u bw=%u realtek=%d tp=%d\n",
			target->al_mac[0], target->al_mac[1], target->al_mac[2],
			target->al_mac[3], target->al_mac[4], target->al_mac[5],
			(unsigned)act->band, (unsigned)channel, (unsigned)bw,
			realtek, (int)tp);
	}
	return rc;
}

static uint8_t xem_tlv_get_u8(const uint8_t *buf, size_t len, uint8_t type)
{
	size_t p = 0U;

	if (!buf)
		return 0xFFU;
	while (p + 3U <= len) {
		uint8_t t = buf[p];
		uint16_t l = (uint16_t)(((uint16_t)buf[p + 1U] << 8) | buf[p + 2U]);
		if (t == ZMESH_TLV_EOM && l == 0U)
			break;
		if (p + 3U + (size_t)l > len)
			break;
		if (t == type && l >= 1U)
			return buf[p + 3U];
		p += 3U + (size_t)l;
	}
	return 0xFFU;
}

static int xem_on_rx_cmdu(const struct zmesh_mod_host_api *host,
			  const uint8_t src_mac[6], uint16_t msg_type,
			  uint16_t mid, uint8_t flags,
			  const uint8_t *tlv_buf, size_t tlv_len)
{
	uint8_t band;
	uint8_t buf[512];
	size_t len = 0U;
	uint16_t nid;

	(void)flags;
	if (!host || !src_mac || msg_type != ZMESH_CMDU_AP_AUTOCFG_SEARCH)
		return 0;
	if (!xem_is_h3c_mac(src_mac))
		return 0;
	if (!host->send_autocfg_resp || !host->send_ctrl_topo_resp ||
	    !host->send_topo_query || !host->send_l2)
		return 0;

	band = xem_tlv_get_u8(tlv_buf, tlv_len, ZMESH_TLV_AUTOCFG_FREQ_BAND);
	if (band == 0xFFU)
		band = ZMESH_1905_BAND_5G;

	(void)host->send_autocfg_resp(host->host_ctx, src_mac, mid, band, false);
	nid = host->next_mid ? host->next_mid(host->host_ctx) : g_xem_mid++;
	if (zmesh_1905_build_discovery(buf, sizeof(buf), &len, nid,
				       host->local_al_mac, host->local_al_mac,
				       NULL) == ZMESH_OK) {
		(void)host->send_l2(host->host_ctx, ZMESH_1905_MCAST_MAC,
				    ZMESH_ETH_P_1905, buf, len);
	}
	(void)host->send_ctrl_topo_resp(host->host_ctx, src_mac,
					host->next_mid ? host->next_mid(host->host_ctx) : g_xem_mid++,
					false);
	nid = host->next_mid ? host->next_mid(host->host_ctx) : g_xem_mid++;
	if (zmesh_1905_build_topo_notification(buf, sizeof(buf), &len, nid,
					       host->local_al_mac) == ZMESH_OK) {
		(void)host->send_l2(host->host_ctx, ZMESH_1905_MCAST_MAC,
				    ZMESH_ETH_P_1905, buf, len);
	}
	(void)host->send_topo_query(host->host_ctx, src_mac);
	return 1;
}

static int xem_identify_node(struct zmesh_node_ir *target,
			     const char *peer_vendor, const char *peer_model)
{
	if (!target)
		return 0;
	if (target->proto_id[0] && strcmp(target->proto_id, "zmesh_ext") == 0)
		return 0;
	if (xem_is_h3c_mac(target->al_mac) || xem_ci_contains(peer_vendor, "H3C")) {
		xem_fill_identity(target, 1);
		return 1;
	}
	if (xem_ci_contains(peer_vendor, "Realtek") ||
	    xem_ci_contains(peer_model, "RTL8198D") ||
	    xem_ci_contains(peer_model, "RTL9617C") ||
	    xem_ci_contains(peer_model, "TYFCA1")) {
		xem_fill_identity(target, 0);
		return 1;
	}
	return 0;
}

static zmesh_err_t xem_prepare_m2(const struct zmesh_node_ir *target,
				  struct zmesh_wsc_session *sess)
{
	if (!target || !sess)
		return ZMESH_ERR_INVAL;
	memset(&sess->m2_ov, 0, sizeof(sess->m2_ov));
	if (xem_is_h3c_node(target)) {
		/* H3C HL202-DU / MTK Turnkey WSC M2 attribute layout. */
		sess->m2_ov.active = true;
		(void)snprintf(sess->m2_ov.manufacturer, sizeof(sess->m2_ov.manufacturer), "mediatek");
		sess->m2_ov.auth_flags = 0x0063U;
		sess->m2_ov.encr_flags = 0x000FU;
		sess->m2_ov.config_methods = 0x0680U;
		sess->m2_ov.assoc_state = 0x0001U;
		sess->m2_ov.dev_pass_id = 0x0004U;
		(void)snprintf(sess->m2_ov.model_name, sizeof(sess->m2_ov.model_name), "MTK 0000");
		(void)snprintf(sess->m2_ov.model_number, sizeof(sess->m2_ov.model_number), "v2.0.2");
		(void)snprintf(sess->m2_ov.serial_number, sizeof(sess->m2_ov.serial_number),
			       "22233333-768367373646");
		(void)snprintf(sess->m2_ov.device_name, sizeof(sess->m2_ov.device_name), "ENROLEE");
		return ZMESH_OK;
	}
	if (xem_is_realtek_node(target)) {
		/* Realtek reads Multi-AP Extension (id=6) from outer VendorExt. */
		sess->m2_ov.active = true;
		sess->m2_ov.outer_map_ext = true;
		return ZMESH_OK;
	}
	return ZMESH_ERR_NOENT;
}

static const struct zmesh_proto_ops g_xem_ops = {
	.match_frame  = xem_match,
	.decode_to_ir = xem_decode,
	.lower_intent = xem_lower_intent,
	.lower_roam   = xem_lower_roam,
	.on_rx_cmdu   = xem_on_rx_cmdu,
	.exec_action  = xem_exec_action,
	.identify_node = xem_identify_node,
	.prepare_m2   = xem_prepare_m2
};

static const struct zmesh_mod_desc g_xem_desc = {
	.abi_version = ZMESH_MOD_ABI_VERSION,
	.struct_size = sizeof(struct zmesh_mod_desc),
	.kind        = ZMESH_MOD_KIND_PROTOCOL,
	.id          = "xxeasymesh",
	.name        = "XxEasyMesh (H3C/Realtek original firmware extensions)",
	.version     = "1.0.0",
	.vendor      = "XxEasyMesh",
	.ethertype   = ZMESH_ETH_P_1905,
	.oui         = { 0x00, 0x00, 0x00 },
	.has_oui     = false,
	.caps        = ZMESH_MOD_CAP_EASYMESH | ZMESH_MOD_CAP_OEM_VENDOR |
		       ZMESH_MOD_CAP_ROAM_BTM,
	.proto_ops   = &g_xem_ops
};

#ifdef ZMESH_MOD_BUILTIN
const struct zmesh_mod_desc *zmesh_mod_xxeasymesh_desc(void)
{
	return &g_xem_desc;
}
#else
const struct zmesh_mod_desc *zmesh_mod_get_desc(void)
{
	return &g_xem_desc;
}
#endif
