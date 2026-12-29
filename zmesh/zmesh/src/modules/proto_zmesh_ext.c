/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * proto_zmesh_ext.c — Optional ZMesh-Ext v1 Translator Module (OUI 02:5A:4D)
 *
 * Provides enhanced ZMesh-Ext v1/v1.2/v3.1 wire translation for fxfall/zmesh-agent
 * peers (OpenWrt, ZWRT, QWRT, Xiaomi MiWiFi) on top of standard IEEE 1905.1a /
 * EasyMesh R2. Can be completely omitted in pure-OEM pruned builds.
 */
#include "zmesh_1905.h"
#include "zmesh_mod_abi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t g_ext_mid = 500U;
static uint32_t g_ext_tx_seq = 1000U;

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
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_FT_CONFIG, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_RADIO_STATE, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_NODE_CTRL, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_RADIO_CFG, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_BSTA_CFG, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_LED_CTRL, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_NODE_TELEM, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_AC_VAP_PLAN, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_AC_PORT_VLAN, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_AC_QOS_LIMIT, NULL, NULL) ||
		    zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_AC_WIDS_RPT, NULL, NULL))
			return 96;
	}
	if (rx->has_oui && memcmp(rx->oui, ZMESH_EXT_OUI, 3U) == 0 &&
	    rx->payload && rx->payload_len >= ZMESH_EXT_HDR_LEN &&
	    rx->payload[3] == ZMESH_EXT_MAGIC && rx->payload[4] == ZMESH_EXT_VERSION)
		return 96;
	return 0;
}

static void apply_ext_caps_to_node(uint32_t bm, struct zmesh_node_ir *nd)
{
	nd->ext_caps = bm;
	if ((bm & ZMESH_EXT_CAP_RADIO_CFG) != 0U)
		nd->caps_mask |= ZMESH_CAP_RADIO_OVERRIDE;
	if ((bm & ZMESH_EXT_CAP_NODE_TAKEOVER) != 0U)
		nd->caps_mask |= (ZMESH_CAP_LED | ZMESH_CAP_REBOOT |
				  ZMESH_CAP_LOCATE | ZMESH_CAP_KICK);
	if ((bm & ZMESH_EXT_CAP_LED) != 0U)
		nd->caps_mask |= ZMESH_CAP_LED;
	if ((bm & ZMESH_EXT_CAP_LED_STATE_VALID) != 0U)
		nd->light_state = ((bm & ZMESH_EXT_CAP_LED_STATE_ON) != 0U) ? 1 : 0;
	if ((bm & ZMESH_EXT_CAP_LOCATE) != 0U)
		nd->caps_mask |= ZMESH_CAP_LOCATE;
	if ((bm & ZMESH_EXT_CAP_REBOOT) != 0U)
		nd->caps_mask |= ZMESH_CAP_REBOOT;
	if ((bm & ZMESH_EXT_CAP_FW_UPGRADE) != 0U)
		nd->caps_mask |= ZMESH_CAP_UPGRADE;
	if ((bm & ZMESH_EXT_CAP_AC_VAP_VLAN) != 0U)
		nd->caps_mask |= ZMESH_CAP_8021Q_VAP;
	if ((bm & ZMESH_EXT_CAP_AC_PORT_VLAN) != 0U)
		nd->caps_mask |= ZMESH_CAP_PORT_VLAN;
	if ((bm & ZMESH_EXT_CAP_AC_RATELIMIT) != 0U)
		nd->caps_mask |= ZMESH_CAP_QOS_LIMIT;
	if ((bm & ZMESH_EXT_CAP_AC_WIDS) != 0U)
		nd->caps_mask |= ZMESH_CAP_WIDS_PASSIVE;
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
	struct zmesh_ext_node_telem_msg nt;

	if (!rx || !ev)
		return ZMESH_ERR_INVAL;
	memset(ev, 0, sizeof(*ev));
	memcpy(ev->src_mac, rx->src_mac, 6U);
	memcpy(ev->node.al_mac, rx->src_mac, 6U);
	ev->node.role = ZMESH_ROLE_AGENT;
	ev->node.ssh_managed = true;
	ev->node.online = true;
	ev->node.caps_mask |= (ZMESH_CAP_STEER | ZMESH_CAP_11R_FT);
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
			if (tel.link_tier <= (uint8_t)ZMESH_LINK_80211S)
				ev->node.link_tier = (uint8_t)(tel.link_tier + 1U);
		}

		p = zmesh_ext_find_sub(rx->tlvs, ZMESH_EXT_SUB_NODE_TELEM, NULL, &plen);
		if (p && zmesh_ext_parse_node_telem(p, plen, &nt) == ZMESH_OK) {
			if (nt.fw_ver[0])
				(void)snprintf(ev->node.fw_ver, sizeof(ev->node.fw_ver),
					       "%s", nt.fw_ver);
			if (nt.hw_ver[0])
				(void)snprintf(ev->node.hw_ver, sizeof(ev->node.hw_ver),
					       "%s", nt.hw_ver);
			if (nt.mgmt_ipv4[0])
				(void)snprintf(ev->node.mgmt_ip, sizeof(ev->node.mgmt_ip),
					       "%s", nt.mgmt_ipv4);
			if (nt.led_state >= 0)
				ev->node.light_state = (nt.led_state > 0) ? 1 : 0;
			if (nt.bsta_connected && nt.bsta_rssi_dbm < 0)
				ev->node.link_rssi_dbm = nt.bsta_rssi_dbm;
			if (nt.caps_mask != 0U)
				ev->node.caps_mask |= nt.caps_mask;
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
			apply_ext_caps_to_node(caps.caps_bitmap, &ev->node);
			if (caps.fw_ver[0])
				(void)snprintf(ev->node.fw_ver, sizeof(ev->node.fw_ver),
					       "%.31s", caps.fw_ver);
			ev->kind = (rx->msg_type == ZMESH_CMDU_TOPO_RESPONSE) ?
				   ZMESH_IR_EV_TOPO_UPDATE : ZMESH_IR_EV_NODE_SEEN;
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
	(void)zmesh_ext_put_intent(&w, intent, ZMESH_EXT_FLAG_ACK_REQ);
	{
		struct zmesh_ext_ft_config_msg ftm;
		memset(&ftm, 0, sizeof(ftm));
		ftm.enable   = intent->roam_11r;
		ftm.mdid     = intent->mdid ? intent->mdid : 0x5A4DU;
		ftm.ft_flags = 0U;
		(void)zmesh_ext_put_ft_config(&w, &ftm, 0U);
	}
	(void)zmesh_ext_put_2pc(&w, &tpc, ZMESH_EXT_FLAG_ACK_REQ);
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

static int8_t power_level_to_dbm(const char *lvl, int8_t explicit_dbm)
{
	if (explicit_dbm > 0)
		return explicit_dbm;
	if (!lvl || !lvl[0])
		return 0;
	if (strcmp(lvl, "high") == 0 || strcmp(lvl, "0") == 0)
		return 23;
	if (strcmp(lvl, "middle") == 0 || strcmp(lvl, "1") == 0)
		return 18;
	if (strcmp(lvl, "low") == 0 || strcmp(lvl, "2") == 0)
		return 14;
	return (int8_t)atoi(lvl);
}

static zmesh_err_t zmesh_ext_exec_action(const struct zmesh_mod_host_api *host,
					 struct zmesh_node_ir *target,
					 const struct zmesh_action_ir *act)
{
	if (!host || !target || !act || !host->send_l2)
		return ZMESH_ERR_INVAL;
	if (strcmp(target->proto_id, "zmesh_ext") != 0)
		return ZMESH_ERR_UNSUPPORTED;

	if (act->kind == ZMESH_ACT_LED_ON ||
	    act->kind == ZMESH_ACT_LED_OFF ||
	    act->kind == ZMESH_ACT_LOCATE) {
		uint8_t buf[96];
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;
		bool legacy_os = (target->ext_caps != 0U &&
				  (target->ext_caps & ZMESH_EXT_CAP_NODE_TAKEOVER) == 0U);

		zmesh_cmdu_init(&w, buf, sizeof(buf), ZMESH_CMDU_VENDOR_SPECIFIC,
				mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (legacy_os) {
			uint8_t mode = (act->kind == ZMESH_ACT_LED_ON) ? 1U :
				       ((act->kind == ZMESH_ACT_LED_OFF) ? 0U : 2U);
			uint16_t secs = (act->kind == ZMESH_ACT_LOCATE) ? 8U : 0U;

			if (act->kind == ZMESH_ACT_LED_OFF)
				target->light_state = 0;
			else if (act->kind == ZMESH_ACT_LED_ON)
				target->light_state = 1;
			if (zmesh_ext_put_led_ctrl(&w, mode, secs, 0U) != ZMESH_OK ||
			    zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
				return ZMESH_ERR_NOSPC;
		} else {
			struct zmesh_ext_led_ctrl_msg lcm;

			memset(&lcm, 0, sizeof(lcm));
			if (act->kind == ZMESH_ACT_LED_OFF) {
				lcm.mode = ZMESH_NODE_CMD_LED_OFF;
				target->light_state = 0;
			} else if (act->kind == ZMESH_ACT_LOCATE) {
				lcm.mode = ZMESH_NODE_CMD_LOCATE;
				lcm.duration_sec = 30U;
			} else {
				lcm.mode = ZMESH_NODE_CMD_LED_ON;
				target->light_state = 1;
			}
			if (zmesh_ext_put_led_ctrl_v2(&w, &lcm, 0U) != ZMESH_OK ||
			    zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
				return ZMESH_ERR_NOSPC;
		}
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, buf, len);
	}

	if (act->kind == ZMESH_ACT_REBOOT ||
	    act->kind == ZMESH_ACT_UNBIND ||
	    act->kind == ZMESH_ACT_ADOPT) {
		static uint8_t g_nctrl_buf[256];
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;
		bool legacy_os = (act->kind == ZMESH_ACT_REBOOT &&
				  target->ext_caps != 0U &&
				  (target->ext_caps & ZMESH_EXT_CAP_NODE_TAKEOVER) == 0U);

		zmesh_cmdu_init(&w, g_nctrl_buf, sizeof(g_nctrl_buf),
				ZMESH_CMDU_VENDOR_SPECIFIC, mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (legacy_os) {
			if (zmesh_ext_put_node_reboot(&w, 0U, 0U) != ZMESH_OK ||
			    zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
				return ZMESH_ERR_NOSPC;
		} else {
			struct zmesh_ext_node_ctrl_msg ncm;

			memset(&ncm, 0, sizeof(ncm));
			ncm.tx_id = ++g_ext_tx_seq;
			if (act->kind == ZMESH_ACT_REBOOT) {
				ncm.cmd = ZMESH_NODE_CMD_REBOOT;
			} else if (act->kind == ZMESH_ACT_UNBIND) {
				ncm.cmd = ZMESH_NODE_CMD_UNBIND_RESTORE;
			} else {
				ncm.cmd = ZMESH_NODE_CMD_ADOPT_WAN;
				ncm.deadman_sec = 60U;
				(void)snprintf(ncm.arg1, sizeof(ncm.arg1), "eth0");
			}
			if (zmesh_ext_put_node_ctrl(&w, &ncm, ZMESH_EXT_FLAG_ACK_REQ) != ZMESH_OK ||
			    zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
				return ZMESH_ERR_NOSPC;
		}
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, g_nctrl_buf, len);
	}

	if (act->kind == ZMESH_ACT_RADIO_CFG || act->kind == ZMESH_ACT_TXPOWER) {
		uint8_t buf[128];
		size_t len = 0U;
		struct zmesh_cmdu_writer w;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;
		bool legacy_os = (target->ext_caps != 0U &&
				  (target->ext_caps & ZMESH_EXT_CAP_NODE_TAKEOVER) == 0U);

		zmesh_cmdu_init(&w, buf, sizeof(buf), ZMESH_CMDU_VENDOR_SPECIFIC,
				mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (legacy_os) {
			struct zmesh_ext_radio_cfg_msg rmsg;
			int8_t dbm = power_level_to_dbm(act->power_level, act->txpower_dbm);

			memset(&rmsg, 0, sizeof(rmsg));
			rmsg.band_bit = (act->band == 0U) ? 0U :
					((act->band == 2U) ? 2U : 1U);
			if (act->kind == ZMESH_ACT_TXPOWER) {
				rmsg.mask = ZMESH_EXT_RCFG_HAS_POWER;
				rmsg.power_dbm = (dbm > 0) ? (uint8_t)dbm : 0U;
			} else {
				if ((act->set & ZMESH_SET_CHANNEL) != 0U) {
					rmsg.mask |= ZMESH_EXT_RCFG_HAS_CHANNEL;
					rmsg.channel = act->channel;
				}
				if ((act->set & ZMESH_SET_HTMODE) != 0U) {
					rmsg.mask |= ZMESH_EXT_RCFG_HAS_HTMODE;
					(void)snprintf(rmsg.htmode, sizeof(rmsg.htmode),
						       "%.15s", act->htmode);
					rmsg.htmode_len = (uint8_t)strlen(rmsg.htmode);
				}
				if ((act->set & (ZMESH_SET_TXPOWER | ZMESH_SET_POWER_LEVEL)) != 0U) {
					rmsg.mask |= ZMESH_EXT_RCFG_HAS_POWER;
					rmsg.power_dbm = (dbm > 0) ? (uint8_t)dbm : 0U;
				}
				if ((act->set & ZMESH_SET_DISABLED) != 0U) {
					rmsg.mask |= ZMESH_EXT_RCFG_HAS_DISABLED;
					rmsg.disabled = act->disabled ? 1U : 0U;
				}
			}
			if (zmesh_ext_put_radio_cfg(&w, &rmsg, 0U) != ZMESH_OK ||
			    zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
				return ZMESH_ERR_NOSPC;
		} else {
			struct zmesh_ext_radio_ctrl_msg rcm;

			memset(&rcm, 0, sizeof(rcm));
			rcm.tx_id       = ++g_ext_tx_seq;
			rcm.band        = act->band;
			rcm.subband     = act->subband;
			rcm.set_mask    = act->set;
			rcm.channel     = (act->kind == ZMESH_ACT_TXPOWER) ? 0U : act->channel;
			rcm.txpower_dbm = power_level_to_dbm(act->power_level, act->txpower_dbm);
			rcm.disabled    = act->disabled;
			if (act->kind == ZMESH_ACT_RADIO_CFG && act->htmode[0])
				(void)snprintf(rcm.htmode, sizeof(rcm.htmode), "%.15s", act->htmode);
			if (zmesh_ext_put_radio_ctrl(&w, &rcm, ZMESH_EXT_FLAG_ACK_REQ) != ZMESH_OK ||
			    zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
				return ZMESH_ERR_NOSPC;
		}
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, buf, len);
	}

	if (act->kind == ZMESH_ACT_KICK ||
	    act->kind == ZMESH_ACT_BLOCK ||
	    act->kind == ZMESH_ACT_UNBLOCK) {
		uint8_t buf[96];
		uint8_t ctrl[16];
		size_t len = 0U, i;
		struct zmesh_cmdu_writer w;
		const uint8_t *bssid = target->al_mac;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		if (zmesh_mac_is_zero(act->sta_mac))
			return ZMESH_ERR_INVAL;
		for (i = 0U; i < target->radio_count && i < ZMESH_MAX_RADIOS; ++i) {
			if (!zmesh_mac_is_zero(target->radios[i].bssid)) {
				bssid = target->radios[i].bssid;
				break;
			}
		}
		memcpy(ctrl, bssid, 6U);
		ctrl[6] = (act->kind == ZMESH_ACT_UNBLOCK) ? 0x01U : 0x02U;
		ctrl[7] = 0x00U;
		ctrl[8] = (act->kind == ZMESH_ACT_KICK) ? 5U : 30U;
		ctrl[9] = 1U;
		memcpy(ctrl + 10U, act->sta_mac, 6U);

		zmesh_cmdu_init(&w, buf, sizeof(buf), ZMESH_CMDU_CLIENT_ASSOC_CTRL,
				mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_cmdu_put_tlv(&w, ZMESH_TLV_CLIENT_ASSOC_CTRL, ctrl, sizeof(ctrl)) != ZMESH_OK ||
		    zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, buf, len);
	}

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
		if (act->channel == 0U)
			return ZMESH_ERR_INVAL;
		req.dst_channel    = act->channel;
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
		ftm.ft_flags = 0U;

		zmesh_cmdu_init(&w, buf, sizeof(buf), ZMESH_CMDU_VENDOR_SPECIFIC,
				mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_ext_put_ft_config(&w, &ftm, 0U) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		if (zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, buf, len);
	}

	if (act->kind == ZMESH_ACT_APPLY_VAP_PLAN) {
		static uint8_t g_ac_vap_buf[2048];
		const struct zmesh_ext_ac_vap_plan_msg *vmsg =
			(const struct zmesh_ext_ac_vap_plan_msg *)act->ac_payload;
		struct zmesh_ext_ac_vap_plan_msg tmp;
		struct zmesh_ext_2pc_msg tpc;
		struct zmesh_cmdu_writer w;
		size_t len = 0U;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		if (!vmsg || vmsg->vap_count > ZMESH_WIRE_MAX_AC_VAPS)
			return ZMESH_ERR_INVAL;
		tmp = *vmsg;
		if (tmp.tx_id == 0U)
			tmp.tx_id = ++g_ext_tx_seq;
		memset(&tpc, 0, sizeof(tpc));
		tpc.tx_id        = tmp.tx_id;
		tpc.phase        = ZMESH_2PC_PREPARE;
		tpc.deadline_sec = 60U;

		zmesh_cmdu_init(&w, g_ac_vap_buf, sizeof(g_ac_vap_buf),
				ZMESH_CMDU_VENDOR_SPECIFIC, mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_ext_put_ac_vap_plan(&w, &tmp, ZMESH_EXT_FLAG_ACK_REQ) != ZMESH_OK ||
		    zmesh_ext_put_2pc(&w, &tpc, ZMESH_EXT_FLAG_ACK_REQ) != ZMESH_OK ||
		    zmesh_cmdu_finish(&w, &len) != ZMESH_OK) {
			zmesh_wipe_secret(&tmp, sizeof(tmp));
			return ZMESH_ERR_NOSPC;
		}
		zmesh_wipe_secret(&tmp, sizeof(tmp));
		if (len > 1470U && host->send_cmdu_frag && len >= ZMESH_1905_HDR_LEN + 3U) {
			zmesh_err_t frc = (zmesh_err_t)host->send_cmdu_frag(
				host->host_ctx, target->al_mac, ZMESH_CMDU_VENDOR_SPECIFIC,
				mid, 0U, g_ac_vap_buf + ZMESH_1905_HDR_LEN,
				len - ZMESH_1905_HDR_LEN - 3U);
			zmesh_wipe_secret(g_ac_vap_buf, len);
			return frc;
		}
		{
			zmesh_err_t lrc = (zmesh_err_t)host->send_l2(
				host->host_ctx, target->al_mac, ZMESH_ETH_P_1905,
				g_ac_vap_buf, len);
			zmesh_wipe_secret(g_ac_vap_buf, len);
			return lrc;
		}
	}

	if (act->kind == ZMESH_ACT_APPLY_PORT_VLAN) {
		static uint8_t g_ac_pv_buf[768];
		const struct zmesh_ext_ac_port_vlan_msg *pmsg =
			(const struct zmesh_ext_ac_port_vlan_msg *)act->ac_payload;
		struct zmesh_ext_ac_port_vlan_msg tmp;
		struct zmesh_ext_2pc_msg tpc;
		struct zmesh_cmdu_writer w;
		size_t len = 0U;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		if (!pmsg || pmsg->port_count > ZMESH_WIRE_MAX_AC_PORTS)
			return ZMESH_ERR_INVAL;
		tmp = *pmsg;
		if (tmp.tx_id == 0U)
			tmp.tx_id = ++g_ext_tx_seq;
		memset(&tpc, 0, sizeof(tpc));
		tpc.tx_id        = tmp.tx_id;
		tpc.phase        = ZMESH_2PC_PREPARE;
		tpc.deadline_sec = 60U;

		zmesh_cmdu_init(&w, g_ac_pv_buf, sizeof(g_ac_pv_buf),
				ZMESH_CMDU_VENDOR_SPECIFIC, mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_ext_put_ac_port_vlan(&w, &tmp, ZMESH_EXT_FLAG_ACK_REQ) != ZMESH_OK ||
		    zmesh_ext_put_2pc(&w, &tpc, ZMESH_EXT_FLAG_ACK_REQ) != ZMESH_OK ||
		    zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, g_ac_pv_buf, len);
	}

	if (act->kind == ZMESH_ACT_APPLY_QOS_LIMIT) {
		uint8_t buf[128];
		const struct zmesh_ext_ac_qos_limit_msg *qmsg =
			(const struct zmesh_ext_ac_qos_limit_msg *)act->ac_payload;
		struct zmesh_ext_ac_qos_limit_msg tmp;
		struct zmesh_cmdu_writer w;
		size_t len = 0U;
		uint16_t mid = host->next_mid ? host->next_mid(host->host_ctx) : g_ext_mid++;

		if (!qmsg)
			return ZMESH_ERR_INVAL;
		tmp = *qmsg;
		if (tmp.tx_id == 0U)
			tmp.tx_id = ++g_ext_tx_seq;

		zmesh_cmdu_init(&w, buf, sizeof(buf),
				ZMESH_CMDU_VENDOR_SPECIFIC, mid, ZMESH_1905_FLAG_LAST_FRAG);
		if (zmesh_ext_put_ac_qos_limit(&w, &tmp, 0U) != ZMESH_OK ||
		    zmesh_cmdu_finish(&w, &len) != ZMESH_OK)
			return ZMESH_ERR_NOSPC;
		return (zmesh_err_t)host->send_l2(host->host_ctx, target->al_mac,
						  ZMESH_ETH_P_1905, buf, len);
	}

	return ZMESH_ERR_UNSUPPORTED;
}

static int zmesh_ext_on_rx_cmdu(const struct zmesh_mod_host_api *host,
				const uint8_t src_mac[6], uint16_t msg_type,
				uint16_t mid, uint8_t flags,
				const uint8_t *tlv_buf, size_t tlv_len)
{
	static struct zmesh_tlv_index g_ext_rx_tlvs;
	static struct zmesh_ext_ac_wids_report_msg g_wids_rpt;
	const struct zmesh_tlv_span *al;
	const uint8_t *p;
	size_t plen = 0U;
	const uint8_t *node_al = src_mac;

	(void)msg_type;
	(void)mid;
	(void)flags;
	if (!host || !host->is_controller || !host->report_wids || !src_mac ||
	    !tlv_buf || tlv_len == 0U)
		return 0;
	if (zmesh_tlv_scan(tlv_buf, tlv_len, &g_ext_rx_tlvs) != ZMESH_OK)
		return 0;
	al = zmesh_tlv_find(&g_ext_rx_tlvs, ZMESH_TLV_AL_MAC);
	if (al && al->len >= 6U)
		node_al = al->val;
	p = zmesh_ext_find_sub(&g_ext_rx_tlvs, ZMESH_EXT_SUB_AC_WIDS_RPT, NULL, &plen);
	if (p && zmesh_ext_parse_ac_wids_report(p, plen, &g_wids_rpt) == ZMESH_OK)
		host->report_wids(host->host_ctx, node_al, &g_wids_rpt);
	return 0; /* Continue normal Canonical IR translation */
}

static const struct zmesh_proto_ops g_zmesh_ext_ops = {
	.match_frame  = zmesh_ext_match,
	.decode_to_ir = zmesh_ext_decode,
	.lower_intent = zmesh_ext_lower_intent,
	.lower_roam   = zmesh_ext_lower_roam,
	.on_rx_cmdu   = zmesh_ext_on_rx_cmdu,
	.exec_action  = zmesh_ext_exec_action
};

static const struct zmesh_mod_desc g_zmesh_ext_desc = {
	.abi_version = ZMESH_MOD_ABI_VERSION,
	.struct_size = sizeof(struct zmesh_mod_desc),
	.kind        = ZMESH_MOD_KIND_PROTOCOL,
	.id          = "zmesh_ext",
	.name        = "ZMesh-Ext v1 (zmesh-agent Bridge)",
	.version     = "1.2.0",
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
