/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * proto_zmesh_ext.c — Optional ZMesh-Ext v1 Translator Module (OUI 02:5A:4D)
 *
 * Provides enhanced ZMesh-Ext v1 wire translation for fxfall/zmesh-agent peers
 * (such as qwrt-qcom) on top of standard IEEE 1905.1a / EasyMesh R2.
 * Can be completely omitted in pure-OEM pruned builds.
 */
#include "zmesh_1905.h"
#include "zmesh_mod_abi.h"

#include <stdio.h>
#include <string.h>

static uint16_t g_ext_mid = 500U;

static int zmesh_ext_match(const struct zmesh_rx_frame *rx)
{
	if (!rx || rx->ethertype != ZMESH_ETH_P_1905)
		return 0;
	if (rx->tlvs) {
		if (zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_CAPS, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_2PC_CTRL, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_TELEMETRY, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_INTENT_DELTA, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_ROAM_STEER, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_ROAM_FLUSH, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_NEIGHBOR_LIST, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_FT_CONFIG, NULL, NULL))
			return 96;
	}
	if (rx->has_oui && memcmp(rx->oui, ZMESH_EXT_OUI, 3U) == 0 &&
	    rx->payload && rx->payload_len >= ZMESH_EXT_HDR_LEN &&
	    rx->payload[3] == ZMESH_EXT_MAGIC && rx->payload[4] == ZMESH_EXT_VERSION)
		return 96;
	return 0;
}

static zmesh_err_t zmesh_ext_decode(const struct zmesh_rx_frame *rx,
				    struct zmesh_ir_event *ev)
{
	const struct zmesh_tlv_span *al, *dev;
	const uint8_t *p;
	size_t plen = 0U;
	struct zmesh_ext_caps_msg caps;
	struct zmesh_ext_2pc_msg tpc;
	struct zmesh_ext_telemetry_msg tel;

	if (!rx || !ev)
		return ZMESH_ERR_INVAL;
	memset(ev, 0, sizeof(*ev));
	memcpy(ev->src_mac, rx->src_mac, 6U);
	memcpy(ev->node.al_mac, rx->src_mac, 6U);
	ev->node.role = ZMESH_ROLE_AGENT;
	ev->node.ssh_managed = true;
	ev->node.online = true;
	/*
	 * FG-ZRM-21: The Ext protocol now covers radio override (0x0C) and
	 * client assoc control (0x8016), so advertise those capabilities to
	 * the dashboard/UI. LED/locate/reboot remain unadvertised until the
	 * agent has matching EXT subtypes.
	 */
	ev->node.caps_mask |= ZMESH_CAP_STEER | ZMESH_CAP_11R_FT |
			      ZMESH_CAP_RADIO_OVERRIDE | ZMESH_CAP_KICK;
	ev->node.light_state = -1;
	ev->node.last_seen_ms = zmesh_mono_ms();
	(void)snprintf(ev->source_proto, sizeof(ev->source_proto), "zmesh_ext");
	(void)snprintf(ev->node.vendor, sizeof(ev->node.vendor), "ZMesh-Agent");
	(void)snprintf(ev->node.model, sizeof(ev->node.model), "ZMesh-Ext-v1");
	(void)snprintf(ev->node.proto_id, sizeof(ev->node.proto_id), "zmesh_ext");

	if (rx->tlvs) {
		al = zmesh_tlv_find(rx->tlvs, ZMESH_TLV_AL_MAC);
		if (al && al->len >= 6U) {
			memcpy(ev->node.al_mac, al->val, 6U);
		} else {
			dev = zmesh_tlv_find(rx->tlvs, ZMESH_TLV_DEVICE_INFO);
			if (dev && dev->len >= 6U)
				memcpy(ev->node.al_mac, dev->val, 6U);
		}

		/*
		 * FG-QWRT-011: Always extract standard IEEE 1905.1 / EasyMesh topology TLVs
		 * (0x03 Device Info, 0x15 Device ID, 0x83 Operational BSS, 0x8F Oper Chan)
		 * BEFORE checking ZMesh-Ext sub-TLVs so multi-radio QWRT state is preserved!
		 */
		zmesh_1905_extract_topo_tlvs(rx->tlvs, &ev->node);

		p = zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_TELEMETRY, NULL, &plen);
		if (p && zmesh_ext_parse_telemetry(p, plen, &tel) == ZMESH_OK) {
			if (ev->node.radio_count == 0U && tel.radio_count > 0U)
				ev->node.radio_count = tel.radio_count;
		}

		p = zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_PORT_STATE, NULL, &plen);
		if (p) {
			size_t pcnt = 0U;
			if (zmesh_ext_parse_ports(p, plen, ev->node.ports,
						  ZMESH_MAX_PORTS, &pcnt) == ZMESH_OK &&
			    pcnt > 0U) {
				ev->node.port_count = (uint8_t)pcnt;
				ev->node.caps_mask |= ZMESH_CAP_PORTS;
			}
		}

		p = zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_SERIAL, NULL, &plen);
		if (p && plen > 0U) {
			size_t n = (plen < sizeof(ev->node.serial_number) - 1U) ?
				   plen : (sizeof(ev->node.serial_number) - 1U);
			memcpy(ev->node.serial_number, p, n);
			ev->node.serial_number[n] = '\0';
		}

		p = zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_CAPS, NULL, &plen);
		if (p && zmesh_ext_parse_caps(p, plen, &caps) == ZMESH_OK) {
			ev->kind = (rx->msg_type == ZMESH_CMDU_TOPO_RESPONSE) ?
				   ZMESH_IR_EV_TOPO_UPDATE : ZMESH_IR_EV_NODE_SEEN;
			if (caps.caps_bitmap & ZMESH_EXT_CAP_LED)
				ev->node.caps_mask |= ZMESH_CAP_LED;
			if (caps.caps_bitmap & ZMESH_EXT_CAP_LED_STATE_VALID)
				ev->node.light_state = (caps.caps_bitmap & ZMESH_EXT_CAP_LED_STATE_ON) ? 1 : 0;
			if (caps.caps_bitmap & ZMESH_EXT_CAP_LOCATE)
				ev->node.caps_mask |= ZMESH_CAP_LOCATE;
			if (caps.caps_bitmap & ZMESH_EXT_CAP_REBOOT)
				ev->node.caps_mask |= ZMESH_CAP_REBOOT;
			if (caps.caps_bitmap & ZMESH_EXT_CAP_FW_UPGRADE)
				ev->node.caps_mask |= ZMESH_CAP_UPGRADE;
			if (caps.fw_ver[0])
				(void)snprintf(ev->node.fw_ver, sizeof(ev->node.fw_ver),
					       "%.*s", (int)(sizeof(ev->node.fw_ver) - 1U),
					       caps.fw_ver);
			if (caps.backend_id[0]) {
				(void)snprintf(ev->node.profile_id, sizeof(ev->node.profile_id),
					       "%s", caps.backend_id);
				if (strcmp(ev->node.model, "ZMesh-Ext-v1") == 0) {
					(void)snprintf(ev->node.model, sizeof(ev->node.model),
						       "agent:%s", caps.backend_id);
				}
			}
			(void)snprintf(ev->summary, sizeof(ev->summary),
				       "ZMesh-Ext v1 CAPS=0x%08x mode=%u backend=%s radios=%u",
				       (unsigned)caps.caps_bitmap, (unsigned)caps.proto_mode,
				       caps.backend_id[0] ? caps.backend_id : "none",
				       (unsigned)ev->node.radio_count);
			return ZMESH_OK;
		}

		p = zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_2PC_CTRL, NULL, &plen);
		if (p && zmesh_ext_parse_2pc(p, plen, &tpc) == ZMESH_OK) {
			ev->kind = ZMESH_IR_EV_AP_AUTOCFG;
			(void)snprintf(ev->summary, sizeof(ev->summary),
				       "ZMesh-Ext v1 2PC tx=%u phase=%u err=%u",
				       (unsigned)tpc.tx_id, (unsigned)tpc.phase,
				       (unsigned)tpc.err_code);
			return ZMESH_OK;
		}

		p = zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_TELEMETRY, NULL, &plen);
		if (p && zmesh_ext_parse_telemetry(p, plen, &tel) == ZMESH_OK) {
			ev->kind = ZMESH_IR_EV_OEM_TELEMETRY;
			(void)snprintf(ev->summary, sizeof(ev->summary),
				       "ZMesh-Ext v1 tel radios=%u stas=%u util=%u",
				       (unsigned)tel.radio_count, (unsigned)tel.sta_count,
				       (unsigned)tel.chan_util);
			return ZMESH_OK;
		}
	}

	ev->kind = ZMESH_IR_EV_NODE_SEEN;
	(void)snprintf(ev->summary, sizeof(ev->summary),
		       "ZMesh-Ext v1 CMDU 0x%04x", (unsigned)rx->msg_type);
	return ZMESH_OK;
}

static zmesh_err_t zmesh_ext_lower_intent(const struct zmesh_node_ir *target,
					  const struct zmesh_intent_ir *intent,
					  struct zmesh_tx_frame *tx_out)
{
	struct zmesh_cmdu_writer w;
	struct zmesh_ext_2pc_msg tpc;

	if (!target || !intent || !tx_out)
		return ZMESH_ERR_INVAL;
	memset(tx_out, 0, sizeof(*tx_out));
	tx_out->ethertype = ZMESH_ETH_P_1905;
	memcpy(tx_out->dst_mac, target->al_mac, 6U);

	memset(&tpc, 0, sizeof(tpc));
	tpc.tx_id        = intent->tx_id;
	tpc.phase        = ZMESH_2PC_PREPARE;
	tpc.deadline_sec = 45U;

	zmesh_cmdu_init(&w, tx_out->buf, sizeof(tx_out->buf),
			ZMESH_CMDU_VENDOR_SPECIFIC, g_ext_mid++, ZMESH_1905_FLAG_LAST_FRAG);
	if (zmesh_ext_put_intent(&w, intent, ZMESH_EXT_FLAG_ACK_REQ) != ZMESH_OK)
		return ZMESH_ERR_NOSPC;
	{
		struct zmesh_ext_ft_config_msg ftm;
		memset(&ftm, 0, sizeof(ftm));
		ftm.enable   = intent->roam_11r;
		ftm.mdid     = intent->mdid ? intent->mdid : 0x5A4DU;
		ftm.ft_flags = 0U;
		if (zmesh_ext_put_ft_config(&w, &ftm, 0U) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
	}
	if (zmesh_ext_put_2pc(&w, &tpc, ZMESH_EXT_FLAG_ACK_REQ) != ZMESH_OK)
		return ZMESH_ERR_NOSPC;
	return zmesh_cmdu_finish(&w, &tx_out->len);
}

static zmesh_err_t zmesh_ext_encode_roam_cmdu(uint16_t mid,
					      const struct zmesh_roam_req_ir *req,
					      uint8_t *buf, size_t cap, size_t *out_len)
{
	struct zmesh_cmdu_writer w;
	uint8_t steer[27];
	uint8_t op_class, ch;
	bool is_soft;
	uint16_t timer_tu;

	ch = req->dst_channel ? req->dst_channel : 36U;
	op_class = req->dst_op_class ? req->dst_op_class :
		   zmesh_calc_global_opclass((ch <= 14U) ? 0U : 1U, ch, 20U);
	is_soft = ((req->steer_flags & ZMESH_STEER_F_SOFT) != 0U) &&
		  ((req->steer_flags & ZMESH_STEER_F_HARD) == 0U);
	timer_tu = is_soft ? 0U : (req->disassoc_timer ? req->disassoc_timer : 100U);

	memcpy(steer, req->src_bssid, 6U);
	steer[6] = is_soft ? 0xA0U : 0xE0U;
	steer[7] = 0U;
	steer[8] = 0U;
	steer[9] = (uint8_t)((timer_tu >> 8) & 0xFFU);
	steer[10] = (uint8_t)(timer_tu & 0xFFU);
	steer[11] = 1U;
	memcpy(steer + 12, req->sta_mac, 6U);
	steer[18] = 1U; /* WFA Multi-AP R2 §17.2.29: single Target BSSID in TLV 0x9B */
	memcpy(steer + 19, req->dst_bssid, 6U);
	steer[25] = op_class;
	steer[26] = ch;

	zmesh_cmdu_init(&w, buf, cap, ZMESH_CMDU_CLIENT_STEER_REQ, mid,
			ZMESH_1905_FLAG_LAST_FRAG);
	(void)zmesh_cmdu_put_tlv(&w, ZMESH_TLV_STEERING_REQ, steer, 27U);
	(void)zmesh_ext_put_roam(&w, req, ZMESH_EXT_FLAG_ACK_REQ);
	return zmesh_cmdu_finish(&w, out_len);
}

static zmesh_err_t zmesh_ext_lower_roam(const struct zmesh_node_ir *target,
					const struct zmesh_roam_req_ir *req,
					struct zmesh_tx_frame *tx_out)
{
	if (!target || !req || !tx_out)
		return ZMESH_ERR_INVAL;
	memset(tx_out, 0, sizeof(*tx_out));
	tx_out->ethertype = ZMESH_ETH_P_1905;
	memcpy(tx_out->dst_mac, target->al_mac, 6U);
	return zmesh_ext_encode_roam_cmdu(g_ext_mid++, req,
					  tx_out->buf, sizeof(tx_out->buf), &tx_out->len);
}

static zmesh_err_t zmesh_ext_exec_action(const struct zmesh_mod_host_api *host,
					 struct zmesh_node_ir *target,
					 const struct zmesh_action_ir *act)
{
	if (!host || !target || !act || !host->send_l2)
		return ZMESH_ERR_INVAL;
	if (strcmp(target->proto_id, "zmesh_ext") != 0)
		return ZMESH_ERR_UNSUPPORTED;

	if (act->kind == ZMESH_ACT_ROAM_FLUSH) {
		uint8_t buf[128];
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		struct zmesh_ext_roam_flush_msg fmsg;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		if (zmesh_mac_is_zero(act->sta_mac))
			return ZMESH_ERR_INVAL;
		memset(&fmsg, 0, sizeof(fmsg));
		memcpy(fmsg.sta_mac, act->sta_mac, 6U);
		memcpy(fmsg.new_owner_al, act->new_owner_al, 6U);
		memcpy(fmsg.new_bssid, act->target_bssid, 6U);

		zmesh_cmdu_init(&w, buf, sizeof(buf), ZMESH_CMDU_VENDOR_SPECIFIC,
				mid, ZMESH_1905_FLAG_LAST_FRAG);
		(void)zmesh_ext_put_roam_flush(&w, &fmsg, 0U);
		if (zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, buf, len);
	}

	if (act->kind == ZMESH_ACT_SYNC_NR) {
		static uint8_t g_nr_tx_buf[1024];
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		if (act->nr_count > 0U && !act->nr_entries)
			return ZMESH_ERR_INVAL;
		zmesh_cmdu_init(&w, g_nr_tx_buf, sizeof(g_nr_tx_buf), ZMESH_CMDU_VENDOR_SPECIFIC,
				mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_ext_put_neighbor_list(&w, act->nr_entries, act->nr_count, 0U) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		if (zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, g_nr_tx_buf, len);
	}

	if (act->kind == ZMESH_ACT_STEER) {
		static uint8_t g_steer_tx_buf[256];
		struct zmesh_roam_req_ir req;
		size_t len = 0U;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;
		uint8_t c;

		if (zmesh_mac_is_zero(act->sta_mac) || !zmesh_is_verified_unicast_bssid(act->target_bssid))
			return ZMESH_ERR_INVAL;
		memset(&req, 0, sizeof(req));
		memcpy(req.sta_mac, act->sta_mac, 6U);
		memcpy(req.src_bssid, act->src_bssid, 6U);
		memcpy(req.dst_bssid, act->target_bssid, 6U);
		req.dst_channel    = act->channel ? act->channel : 36U;
		req.disassoc_timer = act->disassoc_timer;
		req.steer_flags    = act->steer_flags;
		req.cand_count     = (act->cand_count > ZMESH_MAX_BTM_CANDS) ?
				     ZMESH_MAX_BTM_CANDS : act->cand_count;
		for (c = 0U; c < req.cand_count; ++c) {
			(void)snprintf(req.cand_nr_hex[c], sizeof(req.cand_nr_hex[c]),
				       "%s", act->cand_nr_hex[c]);
		}
		if (zmesh_ext_encode_roam_cmdu(mid, &req, g_steer_tx_buf,
					       sizeof(g_steer_tx_buf), &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, g_steer_tx_buf, len);
	}

	if (act->kind == ZMESH_ACT_SYNC_FT) {
		uint8_t buf[96];
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		struct zmesh_ext_ft_config_msg ftm;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		memset(&ftm, 0, sizeof(ftm));
		ftm.enable   = act->ft_enable;
		ftm.mdid     = act->mdid ? act->mdid : 0x5A4DU;
		ftm.ft_flags = 0U; /* ft_over_ds = 0 */

		zmesh_cmdu_init(&w, buf, sizeof(buf), ZMESH_CMDU_VENDOR_SPECIFIC,
				mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_ext_put_ft_config(&w, &ftm, 0U) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		if (zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, buf, len);
	}

	if (act->kind == ZMESH_ACT_TXPOWER) {
		static uint8_t g_tpow_tx_buf[64];
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		struct zmesh_ext_radio_cfg_msg rmsg;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		if (act->band > 2U)
			return ZMESH_ERR_INVAL;
		memset(&rmsg, 0, sizeof(rmsg));
		rmsg.band_bit  = act->band;
		rmsg.mask      = ZMESH_EXT_RCFG_HAS_POWER;
		if (act->txpower_dbm >= 1 && act->txpower_dbm <= 30) {
			rmsg.power_dbm = (uint8_t)act->txpower_dbm;
		} else if (strcmp(act->power_level, "high") == 0) {
			rmsg.power_dbm = 30U;
		} else if (strcmp(act->power_level, "middle") == 0) {
			rmsg.power_dbm = 20U;
		} else if (strcmp(act->power_level, "low") == 0) {
			rmsg.power_dbm = 10U;
		} else {
			rmsg.power_dbm = 0U; /* remove option -> follow driver auto */
		}

		zmesh_cmdu_init(&w, g_tpow_tx_buf, sizeof(g_tpow_tx_buf),
				ZMESH_CMDU_VENDOR_SPECIFIC, mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_ext_put_radio_cfg(&w, &rmsg, 0U) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		if (zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, g_tpow_tx_buf, len);
	}

	if (act->kind == ZMESH_ACT_RADIO_CFG) {
		static uint8_t g_rcfg_tx_buf[64];
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		struct zmesh_ext_radio_cfg_msg rmsg;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		if (act->band > 2U)
			return ZMESH_ERR_INVAL;
		memset(&rmsg, 0, sizeof(rmsg));
		rmsg.band_bit = act->band;
		if (act->channel_set || act->channel > 0U) {
			rmsg.mask   |= ZMESH_EXT_RCFG_HAS_CHANNEL;
			rmsg.channel = act->channel;
		}
		if (act->htmode[0]) {
			size_t hlen = strlen(act->htmode);
			if (hlen > 15U)
				hlen = 15U;
			rmsg.mask       |= ZMESH_EXT_RCFG_HAS_HTMODE;
			rmsg.htmode_len  = (uint8_t)hlen;
			memcpy(rmsg.htmode, act->htmode, hlen);
		}
		if (act->disabled_set) {
			rmsg.mask         |= ZMESH_EXT_RCFG_HAS_DISABLED;
			rmsg.disabled      = act->disabled ? 1U : 0U;
		}
		if (rmsg.mask == 0U)
			return ZMESH_ERR_INVAL;

		zmesh_cmdu_init(&w, g_rcfg_tx_buf, sizeof(g_rcfg_tx_buf),
				ZMESH_CMDU_VENDOR_SPECIFIC, mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_ext_put_radio_cfg(&w, &rmsg, 0U) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		if (zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, g_rcfg_tx_buf, len);
	}

	/*
	 * Kick / Block / Unblock ride the standard EasyMesh
	 * CLIENT_ASSOC_CTRL (0x8016 + TLV 0x9D): bssid(6) + ctrl(1) +
	 * valid_sec(2, BE) + nsta(1) + sta macs. ctrl: 0=block, 1=unblock.
	 * valid_sec=0 lets the agent apply its 30 s default. A non-zero
	 * bssid pins the action to a specific radio on multi-band nodes.
	 */
	if (act->kind == ZMESH_ACT_LED_ON || act->kind == ZMESH_ACT_LED_OFF ||
	    act->kind == ZMESH_ACT_LOCATE) {
		uint8_t buf[64];
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;
		uint8_t mode = (act->kind == ZMESH_ACT_LED_ON) ? 1U :
			       ((act->kind == ZMESH_ACT_LED_OFF) ? 0U : 2U);
		uint16_t secs = (act->kind == ZMESH_ACT_LOCATE) ? 8U : 0U;

		zmesh_cmdu_init(&w, buf, sizeof(buf), ZMESH_CMDU_VENDOR_SPECIFIC,
				mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_ext_put_led_ctrl(&w, mode, secs, 0U) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		if (zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		{
			zmesh_err_t rc = (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
								 ZMESH_ETH_P_1905, buf, len);
			if (rc == ZMESH_OK && (act->kind == ZMESH_ACT_LED_ON || act->kind == ZMESH_ACT_LED_OFF))
				target->light_state = (act->kind == ZMESH_ACT_LED_ON) ? 1 : 0;
			return rc;
		}
	}

	if (act->kind == ZMESH_ACT_REBOOT) {
		uint8_t buf[64];
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		zmesh_cmdu_init(&w, buf, sizeof(buf), ZMESH_CMDU_VENDOR_SPECIFIC,
				mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_ext_put_node_reboot(&w, 1U, 0U) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		if (zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, buf, len);
	}

	if (act->kind == ZMESH_ACT_KICK || act->kind == ZMESH_ACT_BLOCK ||
	    act->kind == ZMESH_ACT_UNBLOCK) {
		static uint8_t g_ac_ctrl_tx_buf[64];
		uint8_t ac_tlv[16];
		uint16_t valid_sec = 0U;
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		if (zmesh_mac_is_zero(act->sta_mac))
			return ZMESH_ERR_INVAL;
		memset(ac_tlv, 0, sizeof(ac_tlv));
		/* Leave bssid all-zero ("any radio" per spec §3.3) unless
		 * src_bssid was explicitly provided, so 5G STAs are not
		 * mis-targeted to radios[0] (typically 2.4G). */
		if (!zmesh_mac_is_zero(act->src_bssid))
			memcpy(ac_tlv, act->src_bssid, 6U);
		ac_tlv[6] = (act->kind == ZMESH_ACT_UNBLOCK) ? 0x01U : 0x00U;
		if (act->kind == ZMESH_ACT_KICK)
			valid_sec = act->disassoc_timer > 0U ? act->disassoc_timer : 1U;
		else if (act->kind == ZMESH_ACT_BLOCK)
			valid_sec = act->disassoc_timer; /* 0 = agent default (30 s) */
		ac_tlv[7] = (uint8_t)((valid_sec >> 8) & 0xFFU);
		ac_tlv[8] = (uint8_t)(valid_sec & 0xFFU);
		ac_tlv[9] = 0x01U; /* nsta */
		memcpy(ac_tlv + 10, act->sta_mac, 6U);

		zmesh_cmdu_init(&w, g_ac_ctrl_tx_buf, sizeof(g_ac_ctrl_tx_buf),
				ZMESH_CMDU_CLIENT_ASSOC_CTRL, mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_cmdu_put_tlv(&w, ZMESH_TLV_CLIENT_ASSOC_CTRL,
				       ac_tlv, (uint16_t)sizeof(ac_tlv)) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		if (zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, g_ac_ctrl_tx_buf, len);
	}

	return ZMESH_ERR_UNSUPPORTED;
}

static const struct zmesh_proto_ops g_zmesh_ext_ops = {
	.match_frame  = zmesh_ext_match,
	.decode_to_ir = zmesh_ext_decode,
	.lower_intent = zmesh_ext_lower_intent,
	.lower_roam   = zmesh_ext_lower_roam,
	.exec_action  = zmesh_ext_exec_action
};

static const struct zmesh_mod_desc g_zmesh_ext_desc = {
	.abi_version = ZMESH_MOD_ABI_VERSION,
	.struct_size = sizeof(struct zmesh_mod_desc),
	.kind        = ZMESH_MOD_KIND_PROTOCOL,
	.id          = "zmesh_ext",
	.name        = "ZMesh-Ext v1 (zmesh-agent Bridge)",
	.version     = "1.0.0",
	.vendor      = "ZMesh",
	.ethertype   = ZMESH_ETH_P_1905,
	.oui         = { ZMESH_EXT_OUI_0, ZMESH_EXT_OUI_1, ZMESH_EXT_OUI_2 },
	.has_oui     = true,
	.caps        = ZMESH_MOD_CAP_EASYMESH | ZMESH_MOD_CAP_ZMESH_EXT |
		       ZMESH_MOD_CAP_ROAM_BTM | ZMESH_MOD_CAP_EXPERIMENTAL,
	.proto_ops   = &g_zmesh_ext_ops
};

#ifdef ZMESH_MOD_BUILTIN
const struct zmesh_mod_desc *zmesh_mod_zmesh_ext_desc(void)
{
	return &g_zmesh_ext_desc;
}
#else
const struct zmesh_mod_desc *zmesh_mod_get_desc(void)
{
	return &g_zmesh_ext_desc;
}
#endif
