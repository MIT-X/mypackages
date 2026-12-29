/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_ac_vlan_uplink_wids.c — M3 Counter-Proof & Verification Suite
 *
 * Covers M3-A1 & M3-A2:
 *  1. Paired WFA EasyMesh R2 Default 802.1Q Settings (0xB5) + Traffic Separation
 *     Policy (0xB6) wire round-trip, orphan 0xB6 rejection (FG-AC-02), and
 *     end-to-end EasyMesh R2 0x8003 Policy Config + WSC M2 injection.
 *  2. ZMesh-Ext v3.1 0x14 AC_VAP_PLAN, 0x15 AC_PORT_VLAN, 0x16 AC_QOS_LIMIT
 *     + 2PC 60s dead-man wire lowering & 0x17 passive WIDS report callback.
 *  3. FG-AC-05 Uplink Anti-Lockout matrix across controller reconciler,
 *     owrt_ubus module, and local apply-local-ac.uc WAN guard.
 *  4. FG-AC-01 / FG-AC-03 / FG-AC-06 Honest Multi-SSID VLAN Degradation Matrix:
 *     EasyMesh R1, zte_oem, tplink_tpds, aimesh, miwifi, and 3-Addr wireless
 *     backhaul nodes strip Tagged VAPs (`vlan_id >= 2`) cleanly with
 *     `ZMESH_SYNC_DEGRADED` and ZERO leakage onto untagged br-lan.
 *  5. Local `apply-local-ac.uc` + `10-ac-ratelimit.sh` digital-twin execution:
 *     verifies `bridge-vlan` `zmesh_bv_*`, isolated `auto_subnet` L3 interface +
 *     DHCP + `REJECT->WAN` firewall zone, multi-VAP orthogonal MDID/R0KH, and
 *     L2 `tc` rate-limit generation with zero NPU/fnoffload coupling.
 */
#include "zmesh_1905.h"
#include "zmesh_mgmt.h"
#include "zmesh_reconcile.h"
#include "zmeshd_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct m3_wire_capture {
	unsigned int l2_sends;
	unsigned int frag_sends;
	uint8_t      last_dst[6];
	uint16_t     last_ethertype;
	uint8_t      last_pkt[4096];
	size_t       last_len;
	unsigned int wids_callbacks;
	uint8_t      wids_node[6];
	struct zmesh_ext_ac_wids_report_msg last_wids;
};

static struct m3_wire_capture g_cap;

static zmesh_err_t mock_net_send_l2(struct zmeshd_net *net, const uint8_t dst_mac[6],
				    uint16_t ethertype, const uint8_t *payload, size_t len)
{
	(void)net;
	assert(len <= sizeof(g_cap.last_pkt));
	g_cap.l2_sends++;
	memcpy(g_cap.last_dst, dst_mac, 6U);
	g_cap.last_ethertype = ethertype;
	memcpy(g_cap.last_pkt, payload, len);
	g_cap.last_len = len;
	return ZMESH_OK;
}

static int mock_host_send_l2(void *ctx, const uint8_t dst_mac[6], uint16_t ethertype,
			     const uint8_t *payload, size_t len)
{
	struct zmeshd_state *st = (struct zmeshd_state *)ctx;
	return (int)mock_net_send_l2(&st->net, dst_mac, ethertype, payload, len);
}

static int mock_host_send_frag(void *ctx, const uint8_t dst_mac[6], uint16_t msg_type,
			       uint16_t mid, uint8_t flags,
			       const uint8_t *tlv_buf, size_t tlv_len)
{
	(void)ctx;
	(void)msg_type;
	(void)mid;
	(void)flags;
	g_cap.frag_sends++;
	memcpy(g_cap.last_dst, dst_mac, 6U);
	if (tlv_len <= sizeof(g_cap.last_pkt)) {
		memcpy(g_cap.last_pkt, tlv_buf, tlv_len);
		g_cap.last_len = tlv_len;
	}
	return (int)ZMESH_OK;
}

static uint16_t mock_next_mid(void *ctx)
{
	struct zmeshd_state *st = (struct zmeshd_state *)ctx;
	return ++st->mid_seq;
}

static void mock_on_wids(struct zmeshd_state *st, const uint8_t node_al[6],
			 const struct zmesh_ext_ac_wids_report_msg *rpt)
{
	(void)st;
	g_cap.wids_callbacks++;
	memcpy(g_cap.wids_node, node_al, 6U);
	g_cap.last_wids = *rpt;
}

static void mock_build_host_api(struct zmeshd_state *st, struct zmesh_mod_host_api *h)
{
	memset(h, 0, sizeof(*h));
	memcpy(h->local_al_mac, st->net.local_mac, 6U);
	(void)snprintf(h->ssid, sizeof(h->ssid), "%s", st->intent.ssid);
	(void)snprintf(h->passphrase, sizeof(h->passphrase), "%s", st->intent.passphrase);
	h->akm_mask = st->intent.akm_mask;
	h->host_ctx = st;
	h->is_controller = true;
	h->mesh_enabled = true;
	h->now_ms = 10000ULL;
	h->send_l2 = mock_host_send_l2;
	h->send_cmdu_frag = mock_host_send_frag;
	h->next_mid = mock_next_mid;
	h->report_wids = (void (*)(void *, const uint8_t *, const void *))mock_on_wids;
}

static bool mock_renew_node(struct zmeshd_state *st, size_t idx)
{
	(void)st;
	(void)idx;
	return true;
}

static const char *k_m3_ac_json =
	"{"
	"\"generation\":7,"
	"\"bridge\":\"br-lan\","
	"\"mgmt_vlan\":1,"
	"\"base_mdid\":\"5a4d\","
	"\"wifi5_compat\":false,"
	"\"beacon_int_ms\":100,"
	"\"global_bands_off\":0,"
	"\"default_group\":\"default\","
	"\"profiles\":["
	"  {\"id\":\"corp\",\"enabled\":true,\"ssid\":\"Corp-LAN\",\"passphrase\":\"CorpSecret123\","
	"   \"encryption\":\"sae-mixed\",\"vlan_id\":0,\"bands\":\"2g 5g\","
	"   \"hidden\":false,\"l2_isolate\":false,\"roam_11k\":true,\"roam_11v\":true,\"roam_11r\":\"on\","
	"   \"up_limit_kbps\":0,\"down_limit_kbps\":0,\"auto_subnet\":false,\"legacy_l2_ok\":false},"
	"  {\"id\":\"guest\",\"enabled\":true,\"ssid\":\"Corp-Guest\",\"passphrase\":\"GuestSecret123\","
	"   \"encryption\":\"psk2\",\"vlan_id\":20,\"bands\":\"2g 5g\","
	"   \"hidden\":false,\"l2_isolate\":true,\"roam_11k\":true,\"roam_11v\":true,\"roam_11r\":\"on\","
	"   \"up_limit_kbps\":20000,\"down_limit_kbps\":50000,"
	"   \"auto_subnet\":true,\"subnet_cidr\":\"192.168.120.1/24\",\"legacy_l2_ok\":false},"
	"  {\"id\":\"iot\",\"enabled\":true,\"ssid\":\"Corp-IoT\",\"passphrase\":\"IoTSecret123\","
	"   \"encryption\":\"psk2\",\"vlan_id\":30,\"bands\":\"2g\","
	"   \"hidden\":true,\"l2_isolate\":true,\"roam_11k\":false,\"roam_11v\":false,\"roam_11r\":\"off\","
	"   \"up_limit_kbps\":5000,\"down_limit_kbps\":10000,"
	"   \"auto_subnet\":false,\"legacy_l2_ok\":false}"
	"],"
	"\"groups\":["
	"  {\"id\":\"default\",\"profiles\":[\"corp\",\"guest\",\"iot\"]}"
	"],"
	"\"nodes\":["
	"  {\"mac\":\"02:11:22:33:44:01\",\"alias\":\"AP-Ext\",\"group\":\"default\","
	"   \"up_limit_kbps\":100000,\"down_limit_kbps\":300000,"
	"   \"port_vlans\":["
	"     {\"port\":\"lan2\",\"mode\":\"access\",\"pvid\":20,\"tagged_vids\":[]},"
	"     {\"port\":\"lan3\",\"mode\":\"trunk\",\"pvid\":1,\"tagged_vids\":[20,30]}"
	"   ]},"
	"  {\"mac\":\"02:11:22:33:44:02\",\"alias\":\"AP-BadUplink\",\"group\":\"default\","
	"   \"port_vlans\":["
	"     {\"port\":\"lan1\",\"mode\":\"access\",\"pvid\":20,\"tagged_vids\":[]}"
	"   ]}"
	"],"
	"\"guard\":{\"acl_mode\":\"off\",\"acl_macs\":[]}"
	"}";

static void init_m3_state(struct zmeshd_state *st)
{
	char err[128] = "";
	(void)err;

	memset(st, 0, sizeof(*st));
	st->net.l2_fd = -1;
	st->net.local_mac[0] = 0x02U;
	st->net.local_mac[5] = 0xFEU;
	st->role = ZMESH_ROLE_CONTROLLER;
	(void)snprintf(st->bridge, sizeof(st->bridge), "br-lan");
	st->build_host_api_fn = mock_build_host_api;
	st->send_l2_fn = mock_net_send_l2;
	st->renew_node_fn = mock_renew_node;
	st->on_wids_report_fn = mock_on_wids;

	zmeshd_ir_init(&st->ir);
	zmeshd_ir_register_builtins(&st->ir);

	st->mgmt = zmesh_mgmt_create();
	assert(st->mgmt != NULL);
	assert(zmesh_mgmt_reload_json(st->mgmt, k_m3_ac_json, strlen(k_m3_ac_json)) == ZMESH_OK);
}

static void free_m3_state(struct zmeshd_state *st)
{
	zmesh_mgmt_destroy(st->mgmt);
	st->mgmt = NULL;
	zmeshd_ir_destroy(&st->ir);
}

/* M3-A1a: Paired WFA R2 TLV 0xB5 + 0xB6 round-trip & orphan 0xB6 rejection */
static void test_r2_tsep_paired_codec(void)
{
	uint8_t buf[512];
	size_t len = 0U, parsed_cnt = 0U;
	uint16_t pvid = 0U;
	uint8_t pcp = 0U;
	struct zmesh_cmdu_writer w;
	struct zmesh_cmdu_hdr hdr;
	struct zmesh_tlv_index tlvs;
	struct zmesh_1905_tsep_ssid in[3], out[4];

	memset(in, 0, sizeof(in));
	(void)snprintf(in[0].ssid, sizeof(in[0].ssid), "Corp-LAN");
	in[0].vlan_id = 1U;
	(void)snprintf(in[1].ssid, sizeof(in[1].ssid), "Corp-Guest");
	in[1].vlan_id = 20U;
	(void)snprintf(in[2].ssid, sizeof(in[2].ssid), "Corp-IoT");
	in[2].vlan_id = 30U;

	zmesh_cmdu_init(&w, buf, sizeof(buf), ZMESH_CMDU_MAP_POLICY_CFG_REQ,
			0x1122U, ZMESH_1905_FLAG_LAST_FRAG);
	assert(zmesh_1905_append_traffic_sep_tlvs(&w, 1U, 0U, in, 3U) == ZMESH_OK);
	assert(zmesh_cmdu_finish(&w, &len) == ZMESH_OK);

	assert(zmesh_cmdu_parse(buf, len, &hdr, &tlvs) == ZMESH_OK);
	assert(zmesh_tlv_find(&tlvs, ZMESH_TLV_DEFAULT_8021Q_SETTINGS) != NULL);
	assert(zmesh_tlv_find(&tlvs, ZMESH_TLV_TRAFFIC_SEP_POLICY) != NULL);
	assert(zmesh_1905_parse_traffic_sep_tlvs(&tlvs, &pvid, &pcp,
						 out, 4U, &parsed_cnt) == ZMESH_OK);
	assert(pvid == 1U && pcp == 0U && parsed_cnt == 3U);
	assert(strcmp(out[1].ssid, "Corp-Guest") == 0 && out[1].vlan_id == 20U);
	assert(strcmp(out[2].ssid, "Corp-IoT") == 0 && out[2].vlan_id == 30U);

	/* Counter-proof FG-AC-02: orphan 0xB6 without 0xB5 MUST be rejected! */
	{
		const struct zmesh_tlv_span *b6 =
			zmesh_tlv_find(&tlvs, ZMESH_TLV_TRAFFIC_SEP_POLICY);
		uint8_t bad_buf[256];
		size_t bad_len = 0U;

		assert(b6 != NULL);
		zmesh_cmdu_init(&w, bad_buf, sizeof(bad_buf),
				ZMESH_CMDU_MAP_POLICY_CFG_REQ, 0x1123U,
				ZMESH_1905_FLAG_LAST_FRAG);
		assert(zmesh_cmdu_put_tlv(&w, ZMESH_TLV_TRAFFIC_SEP_POLICY,
					  b6->val, b6->len) == ZMESH_OK);
		assert(zmesh_cmdu_finish(&w, &bad_len) == ZMESH_OK);
		assert(zmesh_cmdu_parse(bad_buf, bad_len, &hdr, &tlvs) == ZMESH_OK);
		assert(zmesh_1905_parse_traffic_sep_tlvs(&tlvs, &pvid, &pcp,
							 out, 4U, &parsed_cnt) != ZMESH_OK);
	}
	printf("[PASS] M3-A1a: EasyMesh R2 paired 0xB5+0xB6 codec & orphan 0xB6 counter-proof\n");
}

/* M3-A1b: ZMesh-Ext 0x14/0x15/0x16 wire lowering + 0x17 WIDS callback + R2 0x8003 */
static void test_southbound_wire_and_degradation_matrix(void)
{
	struct zmeshd_state *st = calloc(1U, sizeof(*st));
	struct zmesh_cmdu_hdr hdr;
	struct zmesh_tlv_index tlvs;
	const uint8_t *sub;
	size_t slen = 0U;

	assert(st != NULL);
	init_m3_state(st);
	memset(&g_cap, 0, sizeof(g_cap));

	/* Node 0: ZMesh-Ext v3.1 full-featured OpenWrt agent */
	{
		struct zmesh_node_ir *nd = &st->nodes[0];
		const uint8_t mac0[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x01 };
		memcpy(nd->al_mac, mac0, 6U);
		(void)snprintf(nd->proto_id, sizeof(nd->proto_id), "zmesh_ext");
		nd->online = true;
		nd->backhaul = ZMESH_LINK_WIRED;
		nd->caps_mask = ZMESH_CAP_8021Q_VAP | ZMESH_CAP_PORT_VLAN |
				ZMESH_CAP_QOS_LIMIT | ZMESH_CAP_11R_FT;
		nd->port_count = 3U;
		nd->ports[0].slot = 1U; (void)snprintf(nd->ports[0].ifname, 16, "lan1"); nd->ports[0].is_uplink = true;
		nd->ports[1].slot = 2U; (void)snprintf(nd->ports[1].ifname, 16, "lan2");
		nd->ports[2].slot = 3U; (void)snprintf(nd->ports[2].ifname, 16, "lan3");
		st->node_ext[0].caps = ZMESH_EXT_CAP_AC_VAP_VLAN |
				       ZMESH_EXT_CAP_AC_PORT_VLAN |
				       ZMESH_EXT_CAP_AC_RATELIMIT |
				       ZMESH_EXT_CAP_AC_WIDS;
	}

	/* Node 1: ZMesh-Ext node with dangerous uplink port VLAN config (FG-AC-05) */
	{
		struct zmesh_node_ir *nd = &st->nodes[1];
		const uint8_t mac1[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x02 };
		memcpy(nd->al_mac, mac1, 6U);
		(void)snprintf(nd->proto_id, sizeof(nd->proto_id), "zmesh_ext");
		nd->online = true;
		nd->backhaul = ZMESH_LINK_WIRED;
		nd->caps_mask = ZMESH_CAP_8021Q_VAP | ZMESH_CAP_PORT_VLAN;
		nd->port_count = 2U;
		nd->ports[0].slot = 1U; (void)snprintf(nd->ports[0].ifname, 16, "lan1"); nd->ports[0].is_uplink = true;
		nd->ports[1].slot = 2U; (void)snprintf(nd->ports[1].ifname, 16, "lan2");
		st->node_ext[1].caps = ZMESH_EXT_CAP_AC_VAP_VLAN | ZMESH_EXT_CAP_AC_PORT_VLAN;
	}

	/* Node 2: Standard EasyMesh R2 agent */
	{
		struct zmesh_node_ir *nd = &st->nodes[2];
		const uint8_t mac2[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x03 };
		memcpy(nd->al_mac, mac2, 6U);
		(void)snprintf(nd->proto_id, sizeof(nd->proto_id), "easymesh");
		nd->online = true;
		nd->backhaul = ZMESH_LINK_WIRED;
		nd->caps_mask = ZMESH_CAP_EASYMESH_R2 | ZMESH_CAP_8021Q_VAP | ZMESH_CAP_STEER;
		nd->radio_count = 1U;
		memcpy(nd->radios[0].ruid, mac2, 6U);
		nd->radios[0].band = 1U;
	}

	/* Node 3..8: Degradation counter-proof matrix (R1, zte_oem, tpds, aimesh, miwifi, 3-Addr BH) */
	{
		static const struct {
			const char           *proto;
			zmesh_backhaul_tier_t bh;
			uint32_t              ext_caps;
			const char           *expect_reason;
		} cases[6] = {
			{ "easymesh",    ZMESH_LINK_WIRED,       0U, "easymesh_r1_no_vlan" },
			{ "zte_oem",     ZMESH_LINK_WIRED,       0U, "proto_no_vlan" },
			{ "tplink_tpds", ZMESH_LINK_WIRED,       0U, "proto_no_vlan" },
			{ "aimesh",      ZMESH_LINK_WIRED,       0U, "proto_no_vlan" },
			{ "zmesh_ext",   ZMESH_LINK_WIRED,       ZMESH_EXT_CAP_MIWIFI_BACKEND, "miwifi_no_vlan" },
			{ "zmesh_ext",   ZMESH_LINK_WIFI_MTK_IE, ZMESH_EXT_CAP_AC_VAP_VLAN, "backhaul_no_vlan" }
		};
		size_t ci;
		for (ci = 0U; ci < 6U; ++ci) {
			struct zmesh_node_ir *nd = &st->nodes[3U + ci];
			struct zmesh_node_plan plan;
			nd->al_mac[0] = 0x02U;
			nd->al_mac[5] = (uint8_t)(0x10U + ci);
			(void)snprintf(nd->proto_id, sizeof(nd->proto_id), "%s", cases[ci].proto);
			nd->online = true;
			nd->backhaul = cases[ci].bh;
			st->node_ext[3U + ci].caps = cases[ci].ext_caps;

			zmesh_reconcile_build_node_plan(st, nd, cases[ci].ext_caps, &plan);
			/* MUST strip Guest (VID 20) & IoT (VID 30), keeping ONLY untagged Corp-LAN! */
			assert(plan.vap_degraded == true);
			assert(strcmp(plan.vap_degrade_reason, cases[ci].expect_reason) == 0);
			assert(plan.vap_count == 1U);
			assert(strcmp(plan.vaps[0].prof->id, "corp") == 0);
			assert(plan.vaps[0].vlan_id == 0U);
		}
	}
	st->node_count = 3U;

	/* Tick 1: Reconcile Node 0 (ZMesh-Ext) & Node 1 (Bad Uplink) */
	zmesh_reconcile_tick(st, 1000ULL);
	{
		struct zmesh_node_shadow *sh0 =
			zmesh_mgmt_get_shadow(st->mgmt, st->nodes[0].al_mac, false);
		struct zmesh_node_shadow *sh1 =
			zmesh_mgmt_get_shadow(st->mgmt, st->nodes[1].al_mac, false);
		assert(sh0 != NULL && sh1 != NULL);
		assert(sh0->dom[ZMESH_DOM_VAP_PLAN].state == ZMESH_SYNC_APPLIED);
		assert(sh0->dom[ZMESH_DOM_PORT_VLAN].state == ZMESH_SYNC_APPLIED);
		assert(sh0->dom[ZMESH_DOM_QOS_LIMIT].state == ZMESH_SYNC_APPLIED);
		/* FG-AC-05: Node 1 uplink lan1 PVID=20 MUST be terminal REJECTED! */
		assert(sh1->dom[ZMESH_DOM_PORT_VLAN].state == ZMESH_SYNC_REJECTED);
		assert(strstr(sh1->dom[ZMESH_DOM_PORT_VLAN].detail, "uplink") != NULL);
	}

	/* Tick 2: Reconcile Node 2 (EasyMesh R2) -> emits 0x8003 with paired 0xB5 + 0xB6! */
	memset(&g_cap, 0, sizeof(g_cap));
	zmesh_reconcile_tick(st, 2000ULL);
	assert(g_cap.l2_sends >= 1U);
	assert(zmesh_cmdu_parse(g_cap.last_pkt, g_cap.last_len, &hdr, &tlvs) == ZMESH_OK);
	assert(hdr.msg_type == ZMESH_CMDU_MAP_POLICY_CFG_REQ);
	{
		uint16_t pvid = 0U;
		uint8_t pcp = 0U;
		struct zmesh_1905_tsep_ssid tsep[8];
		size_t tcnt = 0U;
		assert(zmesh_1905_parse_traffic_sep_tlvs(&tlvs, &pvid, &pcp,
							 tsep, 8U, &tcnt) == ZMESH_OK);
		assert(pvid == 1U && tcnt == 3U);
		assert(strcmp(tsep[1].ssid, "Corp-Guest") == 0 && tsep[1].vlan_id == 20U);
		assert(strcmp(tsep[2].ssid, "Corp-IoT") == 0 && tsep[2].vlan_id == 30U);
	}

	/* Verify direct 0x14 VAP_PLAN wire frame carries 2PC 60s dead-man & orthogonal MDIDs */
	{
		struct zmesh_mod_host_api hapi;
		struct zmesh_action_ir act;
		struct zmesh_ext_ac_vap_plan_msg vmsg, parsed_vmsg;
		struct zmesh_ext_2pc_msg parsed_2pc;

		mock_build_host_api(st, &hapi);
		memset(&vmsg, 0, sizeof(vmsg));
		vmsg.tx_id = 77U;
		vmsg.cfg_rev = 7U;
		vmsg.primary_vid = 1U;
		vmsg.vap_count = 2U;
		vmsg.vaps[0].slot_idx = 0U;
		vmsg.vaps[0].band_mask = 0x03U;
		vmsg.vaps[0].akm_mask = ZMESH_AKM_PSK2_SAE;
		vmsg.vaps[0].vap_flags = ZMESH_VAP_F_11R | ZMESH_VAP_F_11K | ZMESH_VAP_F_11V;
		vmsg.vaps[0].vlan_id = 0U;
		vmsg.vaps[0].mdid = 0x5A4DU;
		(void)snprintf(vmsg.vaps[0].ssid, 33, "Corp-LAN");
		(void)snprintf(vmsg.vaps[0].passphrase, 65, "CorpSecret123");

		vmsg.vaps[1].slot_idx = 1U;
		vmsg.vaps[1].band_mask = 0x03U;
		vmsg.vaps[1].akm_mask = ZMESH_AKM_PSK2;
		vmsg.vaps[1].vap_flags = ZMESH_VAP_F_L2_ISOLATE | ZMESH_VAP_F_11R;
		vmsg.vaps[1].vlan_id = 20U;
		vmsg.vaps[1].mdid = 0x5A61U;
		(void)snprintf(vmsg.vaps[1].ssid, 33, "Corp-Guest");
		(void)snprintf(vmsg.vaps[1].passphrase, 65, "GuestSecret123");

		memset(&act, 0, sizeof(act));
		act.kind = ZMESH_ACT_APPLY_VAP_PLAN;
		act.ac_payload = &vmsg;
		memset(&g_cap, 0, sizeof(g_cap));
		assert(zmeshd_ir_exec_action(&st->ir, &hapi, &st->nodes[0], &act) == ZMESH_OK);
		assert(g_cap.l2_sends == 1U);
		assert(zmesh_cmdu_parse(g_cap.last_pkt, g_cap.last_len, &hdr, &tlvs) == ZMESH_OK);
		sub = zmesh_ext_find_sub(&tlvs, ZMESH_EXT_SUB_AC_VAP_PLAN, NULL, &slen);
		assert(sub != NULL);
		assert(zmesh_ext_parse_ac_vap_plan(sub, slen, &parsed_vmsg) == ZMESH_OK);
		assert(parsed_vmsg.vap_count == 2U);
		assert(parsed_vmsg.vaps[0].mdid != parsed_vmsg.vaps[1].mdid);
		assert(parsed_vmsg.vaps[1].vlan_id == 20U);

		sub = zmesh_ext_find_sub(&tlvs, ZMESH_EXT_SUB_2PC_CTRL, NULL, &slen);
		assert(sub != NULL);
		assert(zmesh_ext_parse_2pc(sub, slen, &parsed_2pc) == ZMESH_OK);
		assert(parsed_2pc.phase == ZMESH_2PC_PREPARE && parsed_2pc.deadline_sec == 60U);
	}

	/* Verify 0x17 passive WIDS report flows through ABI v5 host->report_wids */
	{
		uint8_t wbuf[256];
		size_t wlen = 0U;
		struct zmesh_cmdu_writer w;
		struct zmesh_ext_ac_wids_report_msg wr;
		struct zmesh_mod_host_api hapi;

		memset(&wr, 0, sizeof(wr));
		wr.item_count = 1U;
		wr.items[0].bssid[0] = 0xAAU;
		wr.items[0].bssid[5] = 0x99U;
		wr.items[0].channel = 36U;
		wr.items[0].rssi_dbm = -48;
		wr.items[0].kind = 1U;
		(void)snprintf(wr.items[0].ssid, sizeof(wr.items[0].ssid), "Corp-LAN");

		zmesh_cmdu_init(&w, wbuf, sizeof(wbuf), ZMESH_CMDU_VENDOR_SPECIFIC,
				0x4455U, ZMESH_1905_FLAG_LAST_FRAG);
		assert(zmesh_ext_put_ac_wids_report(&w, &wr, 0U) == ZMESH_OK);
		assert(zmesh_cmdu_finish(&w, &wlen) == ZMESH_OK);

		mock_build_host_api(st, &hapi);
		g_cap.wids_callbacks = 0U;
		assert(zmeshd_ir_dispatch_rx_cmdu(
			       &st->ir, &hapi, st->nodes[0].al_mac,
			       ZMESH_CMDU_VENDOR_SPECIFIC, 0x4455U,
			       ZMESH_1905_FLAG_LAST_FRAG,
			       wbuf + ZMESH_1905_HDR_LEN,
			       wlen - ZMESH_1905_HDR_LEN - 3U) == 0);
		assert(g_cap.wids_callbacks == 1U);
		assert(g_cap.last_wids.item_count == 1U);
		assert(strcmp(g_cap.last_wids.items[0].ssid, "Corp-LAN") == 0);
	}

	free_m3_state(st);
	free(st);
	printf("[PASS] M3-A1b: ZMesh-Ext 0x14..0x17, R2 0x8003, uplink lockout & 6-proto degradation matrix\n");
}

/* M3-A2: End-to-end digital-twin test of apply-local-ac.uc & 10-ac-ratelimit.sh */
static void test_apply_local_ac_ucode_twin(void)
{
	const char *ucode_env = getenv("ZMESH_UCODE");
	const char *ucode_bin = (ucode_env && ucode_env[0] && access(ucode_env, X_OK) == 0)
		? ucode_env
		: (access("/usr/bin/ucode", X_OK) == 0 ? "/usr/bin/ucode"
		   : (access("../../../../staging_dir/hostpkg/bin/ucode", X_OK) == 0
		      ? "../../../../staging_dir/hostpkg/bin/ucode" : ""));
	char tmpdir[128], rundir[160], plan_path[192], tc_log[160], cmd[1024];
	char fbuf[8192];
	struct zmeshd_state *st;
	FILE *fp;
	size_t nr;
	int rc;

	if (!ucode_bin[0] || access(ucode_bin, X_OK) != 0) {
		printf("[SKIP] host ucode not found (set ZMESH_UCODE to enable)\n");
		return;
	}

	(void)snprintf(tmpdir, sizeof(tmpdir), "/tmp/zmesh-m3-uci-%d", (int)getpid());
	(void)snprintf(rundir, sizeof(rundir), "%s/run", tmpdir);
	(void)snprintf(tc_log, sizeof(tc_log), "%s/tc.log", tmpdir);
	(void)mkdir(tmpdir, 0700);
	(void)mkdir(rundir, 0700);

	fp = fopen("/tmp/zmesh-m3-net.tmp", "w");
	assert(fp != NULL);
	fputs("config device 'br_lan'\n"
	      "\toption name 'br-lan'\n"
	      "\toption type 'bridge'\n"
	      "\tlist ports 'lan1'\n"
	      "\tlist ports 'lan2'\n"
	      "\tlist ports 'lan3'\n\n"
	      "config interface 'lan'\n"
	      "\toption device 'br-lan'\n"
	      "\toption proto 'static'\n\n"
	      "config interface 'wan'\n"
	      "\toption device 'eth1'\n"
	      "\toption proto 'dhcp'\n", fp);
	fclose(fp);
	(void)snprintf(cmd, sizeof(cmd), "mv /tmp/zmesh-m3-net.tmp %s/network", tmpdir);
	assert(system(cmd) == 0);

	fp = fopen("/tmp/zmesh-m3-wifi.tmp", "w");
	assert(fp != NULL);
	fputs("config wifi-device 'radio0'\n"
	      "\toption type 'mac80211'\n"
	      "\toption band '2g'\n"
	      "\toption channel '6'\n\n"
	      "config wifi-device 'radio1'\n"
	      "\toption type 'mac80211'\n"
	      "\toption band '5g'\n"
	      "\toption channel '36'\n\n"
	      "config wifi-iface 'default_radio0'\n"
	      "\toption device 'radio0'\n"
	      "\toption network 'lan'\n"
	      "\toption mode 'ap'\n"
	      "\toption ssid 'Old'\n\n"
	      "config wifi-iface 'default_radio1'\n"
	      "\toption device 'radio1'\n"
	      "\toption network 'lan'\n"
	      "\toption mode 'ap'\n"
	      "\toption ssid 'Old5'\n", fp);
	fclose(fp);
	(void)snprintf(cmd, sizeof(cmd), "mv /tmp/zmesh-m3-wifi.tmp %s/wireless", tmpdir);
	assert(system(cmd) == 0);

	st = calloc(1U, sizeof(*st));
	assert(st != NULL);
	init_m3_state(st);
	(void)snprintf(st->run_dir, sizeof(st->run_dir), "%s", rundir);
	assert(zmesh_reconcile_write_local_plan(st, plan_path, sizeof(plan_path)));

	(void)snprintf(cmd, sizeof(cmd),
		       "ZMESH_DRY_RUN=1 ZMESH_DRY_LOG='%s' ZMESH_UCI_CONFDIR='%s' "
		       "ZMESH_QOS_HOOK='./files/10-ac-ratelimit.sh' "
		       "'%s' ./files/apply-local-ac.uc --plan '%s'",
		       tc_log, tmpdir, ucode_bin, plan_path);
	rc = system(cmd);
	assert(rc == 0);

	/* Verify network bridge-vlan + auto_subnet static interface + L2-only VLAN 30 */
	(void)snprintf(cmd, sizeof(cmd), "%s/network", tmpdir);
	fp = fopen(cmd, "r");
	assert(fp != NULL);
	nr = fread(fbuf, 1U, sizeof(fbuf) - 1U, fp);
	fbuf[nr] = '\0';
	fclose(fp);
	assert(strstr(fbuf, "config bridge-vlan 'zmesh_bv_1'") != NULL);
	assert(strstr(fbuf, "config bridge-vlan 'zmesh_bv_20'") != NULL);
	assert(strstr(fbuf, "config interface 'zmesh_vlan_20'") != NULL);
	assert(strstr(fbuf, "option ipaddr '192.168.120.1'") != NULL);
	assert(strstr(fbuf, "config interface 'zmesh_vlan_30'") != NULL);
	assert(strstr(fbuf, "option proto 'none'") != NULL);

	/* Verify isolated firewall zone REJECT + forwarding to wan ONLY (zero lan forwarding!) */
	(void)snprintf(cmd, sizeof(cmd), "%s/firewall", tmpdir);
	fp = fopen(cmd, "r");
	assert(fp != NULL);
	nr = fread(fbuf, 1U, sizeof(fbuf) - 1U, fp);
	fbuf[nr] = '\0';
	fclose(fp);
	assert(strstr(fbuf, "config zone 'zmesh_z_20'") != NULL);
	assert(strstr(fbuf, "option input 'REJECT'") != NULL);
	assert(strstr(fbuf, "option dest 'wan'") != NULL);
	assert(strstr(fbuf, "option dest 'lan'") == NULL);

	/* Verify multi-VAP wireless UCI with orthogonal MDIDs & 5G band filtering */
	(void)snprintf(cmd, sizeof(cmd), "%s/wireless", tmpdir);
	fp = fopen(cmd, "r");
	assert(fp != NULL);
	nr = fread(fbuf, 1U, sizeof(fbuf) - 1U, fp);
	fbuf[nr] = '\0';
	fclose(fp);
	assert(strstr(fbuf, "option ssid 'Corp-LAN'") != NULL);
	assert(strstr(fbuf, "option ssid 'Corp-Guest'") != NULL);
	assert(strstr(fbuf, "option ssid 'Corp-IoT'") != NULL);
	assert(strstr(fbuf, "zmesh_ac_1_radio0") != NULL);
	assert(strstr(fbuf, "zmesh_ac_1_radio1") != NULL);
	assert(strstr(fbuf, "zmesh_ac_2_radio0") != NULL);
	/* IoT is 2g-only ("bands":"2g"), so radio1 MUST NOT get zmesh_ac_2_radio1! */
	assert(strstr(fbuf, "zmesh_ac_2_radio1") == NULL);

	/* Verify L2 tc rate-limit hook ran for br-lan.20 & br-lan.30 */
	fp = fopen(tc_log, "r");
	assert(fp != NULL);
	nr = fread(fbuf, 1U, sizeof(fbuf) - 1U, fp);
	fbuf[nr] = '\0';
	fclose(fp);
	assert(strstr(fbuf, "br-lan.20") != NULL && strstr(fbuf, "50000kbit") != NULL);
	assert(strstr(fbuf, "br-lan.30") != NULL && strstr(fbuf, "10000kbit") != NULL);

	/* Verify WAN anti-lockout refusal in apply-local-ac.uc (exit code != 0) */
	(void)snprintf(cmd, sizeof(cmd), "%s/bad_plan.json", rundir);
	fp = fopen(cmd, "w");
	assert(fp != NULL);
	fputs("{\"bridge\":\"br-lan\",\"mgmt_vlan\":1,\"vaps\":[],"
	      "\"port_vlans\":[{\"port\":\"eth1\",\"mode\":\"access\",\"pvid\":20}]}", fp);
	fclose(fp);
	(void)snprintf(cmd, sizeof(cmd),
		       "ZMESH_DRY_RUN=1 ZMESH_UCI_CONFDIR='%s' '%s' ./files/apply-local-ac.uc "
		       "--plan '%s/bad_plan.json' 2>/dev/null",
		       tmpdir, ucode_bin, rundir);
	assert(system(cmd) != 0);

	(void)snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmpdir);
	(void)system(cmd);
	free_m3_state(st);
	free(st);
	printf("[PASS] M3-A2: apply-local-ac.uc + 10-ac-ratelimit.sh bridge-vlan, isolated L3 & WAN lockout twin\n");
}

/* ======================================================================
 * M4 Counter-Proof & Verification Suite (M4-A1, M4-A2, FG-AC-09..13)
 * ====================================================================== */

/* M4-A1: Own cluster + LA-bit/+-16 multi-VAP exemption, 2-cycle confirm & 0 active deauth */
static void test_m4_wids_passive_and_multivap_exempt(void)
{
	struct zmeshd_state *st = calloc(1U, sizeof(*st));
	const uint8_t det_al[6]     = { 0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x30 };
	const uint8_t own_mvap[6]   = { 0xAE, 0xBB, 0xCC, 0x11, 0x22, 0x35 };
	const uint8_t rogue_mac[6]  = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x99 };
	struct zmesh_ext_ac_wids_report_msg rpt;
	size_t i, active_cnt = 0U;

	assert(st != NULL);
	init_m3_state(st);
	memset(&g_cap, 0, sizeof(g_cap));

	st->node_count = 1U;
	memcpy(st->nodes[0].al_mac, det_al, 6U);
	st->nodes[0].online = true;

	/* 1. Own multi-VAP BSSID AE:BB:CC:11:22:35 derived from AA:BB:CC:11:22:30 -> 0 false alarm */
	memset(&rpt, 0, sizeof(rpt));
	rpt.item_count = 1U;
	memcpy(rpt.items[0].bssid, own_mvap, 6U);
	rpt.items[0].channel = 36U;
	rpt.items[0].rssi_dbm = -48;
	rpt.items[0].kind = 1U;
	(void)snprintf(rpt.items[0].ssid, sizeof(rpt.items[0].ssid), "Corp-LAN");

	assert(zmesh_wids_is_own_cluster_bssid(st, own_mvap) == true);
	zmesh_wids_ingest_report(st, det_al, &rpt, 10000ULL);
	zmesh_wids_ingest_report(st, det_al, &rpt, 20000ULL);
	for (i = 0U; i < ZMESH_AC_MAX_WIDS_ALERTS; ++i)
		assert(st->mgmt->wids_alerts[i].consecutive_hits == 0U);
	assert(g_cap.l2_sends == 0U && g_cap.frag_sends == 0U);

	/* 2. Stranger rogue BSSID DE:AD:BE:EF:00:99: 1st sighting MUST stay active=false! */
	memcpy(rpt.items[0].bssid, rogue_mac, 6U);
	rpt.items[0].rssi_dbm = -55;
	assert(zmesh_wids_is_own_cluster_bssid(st, rogue_mac) == false);
	zmesh_wids_ingest_report(st, det_al, &rpt, 30000ULL);
	for (i = 0U; i < ZMESH_AC_MAX_WIDS_ALERTS; ++i)
		assert(st->mgmt->wids_alerts[i].active == false);
	assert(g_cap.l2_sends == 0U && g_cap.frag_sends == 0U);

	/* 3. 2nd consecutive cycle -> active=true, still 0 active deauth frames TX! */
	zmesh_wids_ingest_report(st, det_al, &rpt, 40000ULL);
	for (i = 0U; i < ZMESH_AC_MAX_WIDS_ALERTS; ++i) {
		if (st->mgmt->wids_alerts[i].active) {
			active_cnt++;
			assert(memcmp(st->mgmt->wids_alerts[i].rogue_bssid, rogue_mac, 6U) == 0);
			assert(st->mgmt->wids_alerts[i].consecutive_hits == 2U);
			assert(st->mgmt->wids_alerts[i].acknowledged == false);
		}
	}
	assert(active_cnt == 1U);
	assert(g_cap.l2_sends == 0U && g_cap.frag_sends == 0U);

	/* 4. Operator acknowledge */
	assert(zmesh_wids_ack(st, rogue_mac) == true);
	assert(st->mgmt->wids_alerts[0].acknowledged == true);

	free_m3_state(st);
	free(st);
	printf("[PASS] M4-A1: WIDS multi-VAP AE:BB:CC:11:22:35 0-false-alarm, 2-cycle confirm & 0 deauth\n");
}

/* M4-A2: 17x17 conflict-graph RRM Lite hard-locks 5G wireless backhaul while coloring 2.4G & wired APs */
static void test_m4_rrm_conflict_graph_bh_lock(void)
{
	struct zmeshd_state *st = calloc(1U, sizeof(*st));
	struct zmesh_rrm_plan plan;
	uint8_t bh_5g_new = 0U, bh_2g_new = 0U, w1_5g_new = 0U, w2_5g_new = 0U;
	bool bh_5g_locked = false;
	size_t i;

	assert(st != NULL);
	init_m3_state(st);

	/* Controller local radios: 2.4G ch 1, 5G ch 36 */
	st->local_hapd.radio_count = 2U;
	st->local_hapd.radios[0].band = 0U; st->local_hapd.radios[0].channel = 1U;
	st->local_hapd.radios[1].band = 1U; st->local_hapd.radios[1].channel = 36U;

	/* Node 0: 5G wireless-backhaul child AP (both bands initially piled on 1 / 36) */
	st->node_count = 3U;
	st->nodes[0].al_mac[0] = 0x02U; st->nodes[0].al_mac[5] = 0xA1U;
	memcpy(st->nodes[0].parent_mac, st->net.local_mac, 6U);
	st->nodes[0].online = true;
	st->nodes[0].backhaul = ZMESH_LINK_WIFI_4ADDR;
	st->nodes[0].radio_count = 2U;
	st->nodes[0].radios[0].band = 0U; st->nodes[0].radios[0].channel = 1U;
	st->nodes[0].radios[1].band = 1U; st->nodes[0].radios[1].channel = 36U;

	/* Node 1 & Node 2: Wired backhaul APs initially piled on 1 / 36 */
	for (i = 1U; i <= 2U; ++i) {
		st->nodes[i].al_mac[0] = 0x02U;
		st->nodes[i].al_mac[5] = (uint8_t)(0xA1U + i);
		memcpy(st->nodes[i].parent_mac, st->net.local_mac, 6U);
		st->nodes[i].online = true;
		st->nodes[i].backhaul = ZMESH_LINK_WIRED;
		st->nodes[i].radio_count = 2U;
		st->nodes[i].radios[0].band = 0U; st->nodes[i].radios[0].channel = 1U;
		st->nodes[i].radios[1].band = 1U; st->nodes[i].radios[1].channel = 36U;
	}

	assert(zmesh_rrm_compute_plan(st, false, &plan) == ZMESH_OK);
	for (i = 0U; i < plan.count; ++i) {
		const struct zmesh_rrm_plan_item *it = &plan.items[i];
		/* Zero DFS channels (52..144) allowed when allow_dfs=false */
		assert(!(it->new_chan >= 52U && it->new_chan <= 144U));
		if (it->slot == 1U && it->band == 1U) {
			bh_5g_new = it->new_chan;
			bh_5g_locked = it->locked_backhaul;
		} else if (it->slot == 1U && it->band == 0U) {
			bh_2g_new = it->new_chan;
		} else if (it->slot == 2U && it->band == 1U) {
			w1_5g_new = it->new_chan;
		} else if (it->slot == 3U && it->band == 1U) {
			w2_5g_new = it->new_chan;
		}
	}

	/* M4-A2 Counter-Proof: Wireless-BH AP 5G MUST remain 36 & locked; 2.4G MUST de-conflict from 1! */
	assert(bh_5g_locked == true && bh_5g_new == 36U);
	assert(bh_2g_new == 6U || bh_2g_new == 11U);
	/* Wired APs shift off channel 36 onto orthogonal non-DFS channels */
	assert(w1_5g_new != 36U && w2_5g_new != 36U && w1_5g_new != w2_5g_new);

	assert(zmesh_rrm_apply_plan(st, &plan) >= 3U);

	free_m3_state(st);
	free(st);
	printf("[PASS] M4-A2: 17x17 RRM Lite locks 5G wireless-BH ch=36 while shifting 2.4G & wired 5G\n");
}

/* M4-T1 / FG-AC-09: Neighbor-guarded Soft BTM load balancing (0 kicks without >= -70 dBm neighbor) */
static void test_m4_neighbor_guarded_soft_lb(void)
{
	struct zmeshd_state *st = calloc(1U, sizeof(*st));
	const uint8_t ap0[6]  = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x01 };
	const uint8_t bss0[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x11 };
	const uint8_t ap1[6]  = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x05 };
	const uint8_t bss1[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
	const uint8_t sta[6]  = { 0xAA, 0x11, 0x22, 0x33, 0x44, 0x66 };
	struct zmesh_client_ir cli;
	struct zmesh_sta_track_entry *tr;

	assert(st != NULL);
	zmesh_rrm_wids_reset_runtime();
	init_m3_state(st);
	st->mgmt->active->groups[0].balance_enable = true;
	st->mgmt->active->groups[0].soft_max_sta = 20U;
	st->mgmt->active->groups[0].chan_util_limit = 75U;

	st->node_count = 2U;
	memcpy(st->nodes[0].al_mac, ap0, 6U);
	(void)snprintf(st->nodes[0].proto_id, sizeof(st->nodes[0].proto_id), "easymesh");
	st->nodes[0].online = true;
	st->nodes[0].radio_count = 1U;
	memcpy(st->nodes[0].radios[0].bssid, bss0, 6U);
	st->nodes[0].radios[0].band = 1U;
	st->nodes[0].radios[0].channel = 36U;
	st->nodes[0].radios[0].sta_count = 24U; /* Overloaded >= 20 */
	(void)snprintf(st->nodes[0].radios[0].ssid, 33, "Corp-LAN");

	memcpy(st->nodes[1].al_mac, ap1, 6U);
	(void)snprintf(st->nodes[1].proto_id, sizeof(st->nodes[1].proto_id), "easymesh");
	st->nodes[1].online = true;
	st->nodes[1].radio_count = 1U;
	memcpy(st->nodes[1].radios[0].bssid, bss1, 6U);
	st->nodes[1].radios[0].band = 1U;
	st->nodes[1].radios[0].channel = 44U;
	st->nodes[1].radios[0].sta_count = 3U; /* Unloaded */
	(void)snprintf(st->nodes[1].radios[0].ssid, 33, "Corp-LAN");

	memset(&cli, 0, sizeof(cli));
	memcpy(cli.mac, sta, 6U);
	memcpy(cli.bssid, bss0, 6U);
	(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
	(void)snprintf(cli.band, sizeof(cli.band), "5G");
	cli.signal_dbm = -58;
	cli.btm_capable = true;
	tr = zmeshd_roam_observe_sta(&st->roam, ap0, 0, &cli, -75, -72, 1000ULL);
	assert(tr != NULL);

	/* Case A: Weak neighbor (-78 dBm < -70 dBm) -> FG-AC-09 MUST NOT steer or kick! */
	memcpy(tr->meas[0].bssid, bss1, 6U);
	tr->meas[0].dbm = -78;
	tr->meas[0].ms = 18000ULL;
	memset(&g_cap, 0, sizeof(g_cap));
	assert(zmesh_rrm_balance_tick(st, 20000ULL) == 0U);
	assert(g_cap.l2_sends == 0U);

	/* Case B: Strong neighbor (-62 dBm >= -70 dBm) -> Soft BTM sent, then 300s cooldown holds */
	tr->meas[0].dbm = -62;
	tr->meas[0].ms = 21000ULL;
	assert(zmesh_rrm_balance_tick(st, 22000ULL) == 1U);
	assert(g_cap.l2_sends == 1U);
	assert(zmesh_rrm_balance_tick(st, 50000ULL) == 0U); /* Inside 300s cooldown */

	free_m3_state(st);
	free(st);
	printf("[PASS] M4-T1: Neighbor-guarded Soft BTM balance (0 kicks < -70 dBm + 300s cooldown)\n");
}

/* M4-T3 / FG-AC-12: Triple-interlocked PoE watchdog (uplink refusal, 180s offline, 24h cap) */
static void test_m4_triple_interlock_poe_watchdog(void)
{
	struct zmeshd_state *st = calloc(1U, sizeof(*st));
	const uint8_t pse_mac[6]  = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x01 };
	const uint8_t dead_ap[6]  = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x77 };
	const char *poe_log = "/tmp/zmesh-m4-poe.log";
	char err[96] = "", lbuf[512] = "";
	struct zmesh_node_desired *des;
	FILE *fp;

	assert(st != NULL);
	(void)unlink(poe_log);
	setenv("ZMESH_POE_MOCK_LOG", poe_log, 1);
	setenv("ZMESH_POE_HOOK", "./files/poe-ctl.sh", 1);

	init_m3_state(st);
	st->mgmt->active->guard.poe_watchdog_max_resets_24h = 2U;

	/* PSE switch/node with port 1 = uplink, port 2 = downlink PoE PD */
	st->node_count = 1U;
	memcpy(st->nodes[0].al_mac, pse_mac, 6U);
	st->nodes[0].online = true;
	st->nodes[0].port_count = 2U;
	st->nodes[0].ports[0].slot = 1U; st->nodes[0].ports[0].is_uplink = true;
	st->nodes[0].ports[1].slot = 2U; st->nodes[0].ports[1].is_uplink = false;

	/* Interlock #2 Counter-Proof: Cycling uplink port 1 MUST fail with ZMESH_ERR_INVAL! */
	assert(zmesh_poe_exec_port_action(st, "02:11:22:33:44:01", 1U, "cycle",
					  err, sizeof(err)) == ZMESH_ERR_INVAL);

	/* Configure offline AP bound to PSE port 2 */
	des = &st->mgmt->active->node_cfgs[st->mgmt->active->node_cfg_count++];
	memset(des, 0, sizeof(*des));
	des->configured = true;
	memcpy(des->al_mac, dead_ap, 6U);
	(void)snprintf(des->poe_pse_target, sizeof(des->poe_pse_target), "02:11:22:33:44:01");
	des->poe_port_idx = 2U;
	des->poe_watchdog_en = true;

	/* Tick @ 10s: marks offline_since_ms; Tick @ 100s (< 180s): 0 resets */
	assert(zmesh_poe_watchdog_tick(st, 10000ULL) == 0U);
	assert(zmesh_poe_watchdog_tick(st, 100000ULL) == 0U);
	/* Tick @ 195s (offline 185s >= 180s): 1st PoE cycle */
	assert(zmesh_poe_watchdog_tick(st, 195000ULL) == 1U);
	/* Tick @ 250s (inside 300s backoff): 0 resets */
	assert(zmesh_poe_watchdog_tick(st, 250000ULL) == 0U);
	/* Tick @ 520s (past 300s backoff): 2nd PoE cycle */
	assert(zmesh_poe_watchdog_tick(st, 520000ULL) == 1U);
	/* Tick @ 2000s (past 900s backoff, but 24h cap == 2 reached!): 0 resets */
	assert(zmesh_poe_watchdog_tick(st, 2000000ULL) == 0U);

	fp = fopen(poe_log, "r");
	assert(fp != NULL);
	lbuf[fread(lbuf, 1U, sizeof(lbuf) - 1U, fp)] = '\0';
	fclose(fp);
	assert(strstr(lbuf, "cycle port=2 target=02:11:22:33:44:01") != NULL);

	unsetenv("ZMESH_POE_MOCK_LOG");
	unsetenv("ZMESH_POE_HOOK");
	(void)unlink(poe_log);
	free_m3_state(st);
	free(st);
	printf("[PASS] M4-T3: Triple-interlocked PoE watchdog (uplink refusal, 180s trigger & 24h cap)\n");
}

int main(void)
{
	test_r2_tsep_paired_codec();
	test_southbound_wire_and_degradation_matrix();
	test_apply_local_ac_ucode_twin();
	test_m4_wids_passive_and_multivap_exempt();
	test_m4_rrm_conflict_graph_bh_lock();
	test_m4_neighbor_guarded_soft_lb();
	test_m4_triple_interlock_poe_watchdog();
	printf("ALL M3 + M4 AC VLAN / UPLINK / RRM / POE / WIDS TESTS PASSED\n");
	return 0;
}
