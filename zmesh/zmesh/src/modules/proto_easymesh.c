/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * proto_easymesh.c — WFA EasyMesh R1-R3+ / IEEE 1905.1a Protocol Module
 * Supports both compile-time builtin and runtime dlopen() .so loading.
 */
#include "zmesh_1905.h"
#include "zmesh_mod_abi.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

static uint16_t g_em_mid = 1U;

static int easymesh_match(const struct zmesh_rx_frame *rx)
{
	if (!rx || rx->ethertype != ZMESH_ETH_P_1905)
		return 0;
	return 60; /* Baseline EasyMesh score; specific OUI modules override with >=85 */
}

static zmesh_err_t easymesh_decode(const struct zmesh_rx_frame *rx,
				   struct zmesh_ir_event *ev)
{
	const struct zmesh_tlv_span *al, *dev, *svc, *prof;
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

		prof = zmesh_tlv_find(rx->tlvs, ZMESH_TLV_MULTIAP_PROFILE);
		if (prof && prof->len >= 1U)
			map_ver = prof->val[0];
		if (map_ver >= 2U)
			ev->node.caps_mask |= (ZMESH_CAP_EASYMESH_R2 | ZMESH_CAP_8021Q_VAP);
		zmesh_1905_extract_topo_tlvs(rx->tlvs, &ev->node);
	} else {
		ev->node.role = ZMESH_ROLE_AGENT;
	}
	ev->node.caps_mask |= ZMESH_CAP_STEER;
	ev->node.light_state = -1;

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

	(void)snprintf(ev->source_proto, sizeof(ev->source_proto), "easymesh");
	(void)snprintf(ev->node.vendor, sizeof(ev->node.vendor), "WFA EasyMesh");
	(void)snprintf(ev->node.model, sizeof(ev->node.model), "EasyMesh-R%u", (unsigned)map_ver);
	(void)snprintf(ev->node.proto_id, sizeof(ev->node.proto_id), "easymesh");
	ev->node.backhaul = ZMESH_LINK_WIRED;
	ev->node.online = true;
	ev->node.last_seen_ms = zmesh_mono_ms();
	(void)snprintf(ev->summary, sizeof(ev->summary),
		       "1905.1 CMDU 0x%04x (R%u)", (unsigned)rx->msg_type, (unsigned)map_ver);
	return ZMESH_OK;
}

static zmesh_err_t easymesh_lower_intent(const struct zmesh_node_ir *target,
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
					      g_em_mid++, target->al_mac, band);
}

static zmesh_err_t easymesh_lower_roam(const struct zmesh_node_ir *target,
				       const struct zmesh_roam_req_ir *req,
				       struct zmesh_tx_frame *tx_out)
{
	if (!target || !req || !tx_out)
		return ZMESH_ERR_INVAL;
	memset(tx_out, 0, sizeof(*tx_out));
	tx_out->ethertype = ZMESH_ETH_P_1905;
	memcpy(tx_out->dst_mac, target->al_mac, 6U);
	return zmesh_1905_build_client_steer(tx_out->buf, sizeof(tx_out->buf), &tx_out->len,
					     g_em_mid++, req);
}

static uint16_t em_bw_from_htmode(const char *htmode)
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

static int em_pick_radio(const struct zmesh_node_ir *target, uint8_t band,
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

static int8_t em_power_from_action(const struct zmesh_action_ir *act)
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

/* Generic EasyMesh radio actions for standard agents. Vendor-specific
 * behavior (H3C/Realtek) lives in proto_xxeasymesh.c. */
static zmesh_err_t easymesh_exec_action(const struct zmesh_mod_host_api *host,
					struct zmesh_node_ir *target,
					const struct zmesh_action_ir *act)
{
	uint8_t ruid[6];
	uint8_t channel = 0U;
	uint16_t bw = 0U;
	int8_t tp = 0;
	uint8_t buf[256];
	size_t len = 0U;
	uint16_t mid;
	zmesh_err_t rc;

	if (!host || !target || !act || !host->send_l2)
		return ZMESH_ERR_INVAL;
	if (strcmp(target->proto_id, "easymesh") != 0)
		return ZMESH_ERR_UNSUPPORTED;
	if (act->kind != ZMESH_ACT_RADIO_CFG && act->kind != ZMESH_ACT_TXPOWER)
		return ZMESH_ERR_UNSUPPORTED;
	if (act->band > 1U)
		return ZMESH_ERR_UNSUPPORTED;
	if (em_pick_radio(target, act->band, ruid, &bw) != 0)
		return ZMESH_ERR_NOENT;

	if (act->kind == ZMESH_ACT_RADIO_CFG) {
		channel = act->channel;
		if (channel == 0U)
			return ZMESH_OK;
		bw = em_bw_from_htmode(act->htmode);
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
		tp = em_power_from_action(act);
		if (tp == 0)
			return ZMESH_ERR_INVAL;
	}

	mid = host->next_mid ? host->next_mid(host->host_ctx) : g_em_mid++;
	rc = zmesh_1905_build_channel_sel_req(buf, sizeof(buf), &len, mid,
					      host->local_al_mac, target->al_mac, ruid,
					      act->band, channel, bw, tp);
	if (rc != ZMESH_OK)
		return rc;
	return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
					  ZMESH_ETH_P_1905, buf, len);
}

static const struct zmesh_proto_ops g_easymesh_ops = {
	.match_frame  = easymesh_match,
	.decode_to_ir = easymesh_decode,
	.lower_intent = easymesh_lower_intent,
	.lower_roam   = easymesh_lower_roam,
	.exec_action  = easymesh_exec_action
};

static const struct zmesh_mod_desc g_easymesh_desc = {
	.abi_version = ZMESH_MOD_ABI_VERSION,
	.struct_size = sizeof(struct zmesh_mod_desc),
	.kind        = ZMESH_MOD_KIND_PROTOCOL,
	.id          = "easymesh",
	.name        = "WFA EasyMesh R1-R3+ (IEEE 1905.1a)",
	.version     = "1.0.0",
	.vendor      = "WFA",
	.ethertype   = ZMESH_ETH_P_1905,
	.oui         = { 0x00, 0x00, 0x00 },
	.has_oui     = false,
	.caps        = ZMESH_MOD_CAP_EASYMESH | ZMESH_MOD_CAP_ROAM_BTM,
	.proto_ops   = &g_easymesh_ops
};

#ifdef ZMESH_MOD_BUILTIN
const struct zmesh_mod_desc *zmesh_mod_easymesh_desc(void)
{
	return &g_easymesh_desc;
}
#else
const struct zmesh_mod_desc *zmesh_mod_get_desc(void)
{
	return &g_easymesh_desc;
}
#endif
