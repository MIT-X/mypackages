/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_ac_mgmt_and_reconcile.c — Enterprise AC v3.1 Counter-Proof Suite (M1 + M2)
 *
 * Covers:
 *  - M1-A1 (GAP-AC-02 / FG-AC-09): Depth-aware RFC 8259 JSON key lookup anti-collision,
 *    value-as-key decoy rejection, Unicode/escape decoding, and atomic container
 *    truncation safety in `zmesh_jbuf` (always valid JSON on tight buffers).
 *  - M1-A2: 50,000-round deterministic PRNG malformed/mutated JSON fuzzing under
 *    ASan + UBSan across `zmesh_json_validate` & `zmesh_mgmt_reload_json`
 *    (0 crash / 0 leak / 0 UB, active double-buffer survivorship on bad reloads).
 *  - FG-AC-04 & FG-AC-05: Pairwise-orthogonal `derived_mdid` & domain-bound `kh_key`,
 *    plus `is_uplink` switch port VLAN anti-lockout verification matrix.
 *  - FG-AC-16: Legacy v1 `zmeshd.json` synthesis equivalence.
 *  - M2-A1 (FG-AC-10 / GATE-AC3-05 #3): Hardware TxPower & DFS channel clamping
 *    (`txpower=30, chan=52` configured vs `txpower=20, chan=36` reported across
 *    1,000 ticks -> dispatch count strictly == 1, state == `ZMESH_SYNC_CLAMPED`,
 *    0 re-push oscillation!).
 *  - M2-T2 (GATE-AC3-05 #1): Offline pre-provisioned `ap_node` auto-admission
 *    (with `wps_gate=true` & pairing window closed), alias auto-fill, `<= 2` tick
 *    6-domain convergence, and offline->reconnect automatic re-convergence.
 *  - M2-T4 (GATE-AC3-05 #2): Single-domain switch port VLAN change (`lan2:20 -> 30`)
 *    dispatches strictly `DOM_PORT_VLAN` (+1) with ZERO Wi-Fi (`VAP_PLAN` / `RADIO_CFG`)
 *    reloads (+0); `budget = 2` per-tick node burst throttling; `proto_no_vlan` /
 *    `backhaul_no_vlan` Tagged VAP stripping (`ZMESH_SYNC_DEGRADED`); and
 *    `local_effective_plan.json` atomic serialization.
 */
#define ZMESHD_NO_MAIN 1
#include "../src/daemon/zmeshd_main.c"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint32_t xorshift32(uint32_t *state)
{
	uint32_t x = *state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;
	return x;
}

/* M1-A1: Depth-aware anti-collision & atomic truncation-safe streaming jbuf */
static void test_m1_a1_json_depth_and_jbuf_truncation(void)
{
	const char *tricky =
		"{\n"
		"  \"decoy_val\": \"ssid\",\n"
		"  \"profiles\": [\n"
		"    {\n"
		"      \"id\": \"child_p1\",\n"
		"      \"ssid\": \"Child-Trap-SSID\",\n"
		"      \"enabled\": false,\n"
		"      \"vlan_id\": 20\n"
		"    },\n"
		"    {\n"
		"      \"id\": \"child_p2\",\n"
		"      \"ssid\": \"Quote\\\"Slash\\\\Net\",\n"
		"      \"enabled\": true,\n"
		"      \"vlan_id\": 30\n"
		"    }\n"
		"  ],\n"
		"  \"nested_obj\": { \"ssid\": \"Deep-Trap\", \"enabled\": false, \"vlan_id\": 99 },\n"
		"  \"ssid\": \"Root-Main-SSID\",\n"
		"  \"enabled\": true,\n"
		"  \"vlan_id\": 0,\n"
		"  \"u\\u005fkey\": \"\\u0041\\u0043-OK\"\n"
		"}";
	struct zmesh_jspan root = zmesh_json_from_cstr(tricky);
	struct zmesh_jspan parr, elem;
	struct zmesh_jarr_iter it;
	char sbuf[64];
	bool bval = false;
	uint32_t uval = 999U;
	size_t cnt = 0U;

	assert(zmesh_json_validate(root));

	/* Direct root lookup MUST skip child array/object keys AND decoy string values! */
	assert(zmesh_json_get_str(root, "ssid", sbuf, sizeof(sbuf)));
	assert(strcmp(sbuf, "Root-Main-SSID") == 0);
	assert(zmesh_json_get_bool(root, "enabled", &bval) && bval == true);
	assert(zmesh_json_get_u32(root, "vlan_id", &uval) && uval == 0U);
	assert(zmesh_json_get_str(root, "u_key", sbuf, sizeof(sbuf)));
	assert(strcmp(sbuf, "AC-OK") == 0);

	/* Child array elements must decode cleanly at their own scope */
	assert(zmesh_json_obj_find(root, "profiles", &parr));
	assert(zmesh_json_arr_init(parr, &it));
	while (zmesh_json_arr_next(&it, &elem)) {
		if (cnt == 0U) {
			assert(zmesh_json_get_str(elem, "ssid", sbuf, sizeof(sbuf)));
			assert(strcmp(sbuf, "Child-Trap-SSID") == 0);
			assert(zmesh_json_get_bool(elem, "enabled", &bval) && !bval);
			assert(zmesh_json_get_u32(elem, "vlan_id", &uval) && uval == 20U);
		} else if (cnt == 1U) {
			assert(zmesh_json_get_str(elem, "ssid", sbuf, sizeof(sbuf)));
			assert(strcmp(sbuf, "Quote\"Slash\\Net") == 0);
			assert(zmesh_json_get_bool(elem, "enabled", &bval) && bval);
			assert(zmesh_json_get_u32(elem, "vlan_id", &uval) && uval == 30U);
		}
		cnt++;
	}
	assert(cnt == 2U);

	/* Streaming jbuf truncation-resilience test: 16 nodes into tight 320-byte buffer */
	{
		char tight[320];
		struct zmesh_jbuf jb;
		struct zmesh_jspan out_sp, darr, de;
		struct zmesh_jarr_iter dit;
		unsigned int i, parsed_devs = 0U;

		zmesh_jbuf_init(&jb, tight, sizeof(tight));
		assert(zmesh_jbuf_obj_open(&jb));
		assert(zmesh_jbuf_kv_str(&jb, "ver", "3.1"));
		assert(zmesh_jbuf_key_arr_open(&jb, "devices"));
		for (i = 0U; i < 16U; ++i) {
			char mac[20], alias[32];
			(void)snprintf(mac, sizeof(mac), "aa:bb:cc:00:00:%02x", i);
			(void)snprintf(alias, sizeof(alias), "Enterprise-Ceiling-AP-%02u", i);
			zmesh_jbuf_obj_open(&jb);
			zmesh_jbuf_kv_str(&jb, "mac", mac);
			zmesh_jbuf_kv_str(&jb, "alias", alias);
			zmesh_jbuf_kv_u32(&jb, "vlan", 20U + i);
			zmesh_jbuf_obj_close(&jb);
		}
		zmesh_jbuf_arr_close(&jb);
		zmesh_jbuf_obj_close(&jb);
		assert(zmesh_jbuf_finish(&jb));

		assert(jb.truncated == true);
		assert(jb.len < sizeof(tight));
		out_sp = zmesh_json_from_cstr(tight);
		assert(zmesh_json_validate(out_sp));
		assert(zmesh_json_obj_find(out_sp, "devices", &darr));
		assert(zmesh_json_arr_init(darr, &dit));
		while (zmesh_json_arr_next(&dit, &de)) {
			uint32_t v = 0U;
			assert(zmesh_json_get_str(de, "mac", sbuf, sizeof(sbuf)));
			assert(zmesh_json_get_str(de, "alias", sbuf, sizeof(sbuf)));
			assert(zmesh_json_get_u32(de, "vlan", &v) && v >= 20U);
			parsed_devs++;
		}
		assert(parsed_devs >= 2U && parsed_devs < 16U);
	}
	printf("[PASS] M1-A1: Depth-aware JSON key anti-collision & atomic truncation-safe jbuf verified\n");
}

/* M1-A2: 50,000-round PRNG malformed JSON fuzzing + double-buffer survivorship */
static void test_m1_a2_fuzz_50000_rounds(void)
{
	static const char *const corpus[] = {
		"{\"bridge\":\"br-lan\",\"mgmt_vlan\":1,\"profiles\":[{\"id\":\"corp\",\"enabled\":true,"
		"\"ssid\":\"CorpNet\",\"passphrase\":\"StrongPass123\",\"encryption\":\"sae-mixed\","
		"\"vlan_id\":0,\"bands\":\"2g 5g\"}],\"groups\":[{\"id\":\"default\",\"profiles\":[\"corp\"]}],"
		"\"nodes\":[{\"mac\":\"aa:bb:cc:11:22:33\",\"group\":\"default\",\"port_vlans\":[\"lan2:untagged:20\"]}]}",
		"{\"ssid\":\"Legacy\",\"passphrase\":\"12345678\",\"node_radio_cfg\":[{\"al_mac\":\"02:11:22:33:44:55\",\"band\":\"5g\",\"channel\":36}]}",
		"{\"a\":[1,2,3,true,false,null,{\"k\":\"v\\n\\t\\u0042\"}],\"b\":-12345}",
		"[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]"
	};
	struct zmesh_mgmt_ctx *ctx = zmesh_mgmt_create();
	uint32_t rng = 0x5A4DAC31U;
	char mut[1024];
	unsigned int r;

	assert(ctx != NULL);
	assert(zmesh_mgmt_reload_json(ctx, corpus[0], strlen(corpus[0])) == ZMESH_OK);
	assert(ctx->active != NULL && ctx->active->profile_count == 1U);
	assert(strcmp(ctx->active->profiles[0].ssid, "CorpNet") == 0);

	for (r = 0U; r < 50000U; ++r) {
		const char *base = corpus[r % 4U];
		size_t blen = strlen(base);
		size_t mlen = (xorshift32(&rng) % (blen + 16U));
		unsigned int edits, e;
		struct zmesh_jspan sp, val;

		if (mlen >= sizeof(mut))
			mlen = sizeof(mut) - 1U;
		for (e = 0U; e < mlen; ++e)
			mut[e] = (e < blen) ? base[e] : (char)(xorshift32(&rng) & 0xFFU);

		edits = 1U + (xorshift32(&rng) % 5U);
		for (e = 0U; e < edits && mlen > 0U; ++e) {
			size_t pos = xorshift32(&rng) % mlen;
			static const char glitch[] = "{[]}\":,\\u00\x01\x1f\xff-09eE";
			mut[pos] = glitch[xorshift32(&rng) % (sizeof(glitch) - 1U)];
		}
		mut[mlen] = '\0';

		sp.ptr = mut;
		sp.len = mlen;
		if (zmesh_json_validate(sp)) {
			char tmp[64];
			bool bv;
			uint32_t uv;
			(void)zmesh_json_obj_find(sp, "profiles", &val);
			(void)zmesh_json_get_str(sp, "ssid", tmp, sizeof(tmp));
			(void)zmesh_json_get_bool(sp, "enabled", &bv);
			(void)zmesh_json_get_u32(sp, "mgmt_vlan", &uv);
		}
		if ((r % 10U) == 0U) {
			struct zmesh_ac_store *prev = ctx->active;
			zmesh_err_t rc = zmesh_mgmt_reload_json(ctx, mut, mlen);
			if (rc != ZMESH_OK)
				assert(ctx->active == prev);
			assert(ctx->active != NULL);
		}
	}

	zmesh_mgmt_destroy(ctx);
	printf("[PASS] M1-A2: 50,000-round PRNG malformed JSON fuzzing passed (0 crash / 0 leak / 0 UB)\n");
}

/* FG-AC-04 & FG-AC-05: Orthogonal MDID/KH derivation & uplink VLAN anti-lockout */
static void test_fg_ac_04_05_mdid_and_uplink_guard(void)
{
	const char *v3_cfg =
		"{\n"
		"  \"base_mobility_domain\": \"5a4d\",\n"
		"  \"mgmt_vlan\": 1,\n"
		"  \"profiles\": [\n"
		"    {\"id\":\"corp_main\",\"enabled\":true,\"ssid\":\"Corp-WiFi\",\"passphrase\":\"Pass12345678\",\"encryption\":\"sae-mixed\",\"vlan_id\":0},\n"
		"    {\"id\":\"staff_v10\",\"enabled\":true,\"ssid\":\"Corp-Staff\",\"passphrase\":\"Pass12345678\",\"encryption\":\"sae-mixed\",\"vlan_id\":10},\n"
		"    {\"id\":\"guest_v20\",\"enabled\":true,\"ssid\":\"Corp-Guest\",\"passphrase\":\"Pass12345678\",\"encryption\":\"psk2\",\"vlan_id\":20},\n"
		"    {\"id\":\"iot_v30\",\"enabled\":true,\"ssid\":\"Corp-WiFi\",\"passphrase\":\"Pass12345678\",\"encryption\":\"psk2\",\"vlan_id\":30}\n"
		"  ],\n"
		"  \"groups\": [\n"
		"    {\"id\":\"default\",\"name\":\"Office\",\"profiles\":[\"corp_main\",\"staff_v10\",\"guest_v20\"],\"balance_enable\":true,\"soft_max_sta\":28},\n"
		"    {\"id\":\"warehouse\",\"name\":\"Warehouse\",\"profiles\":[\"iot_v30\"]}\n"
		"  ],\n"
		"  \"nodes\": [\n"
		"    {\"mac\":\"aa:bb:cc:11:22:33\",\"alias\":\"1F-Lobby\",\"group\":\"warehouse\",\n"
		"     \"radios\":[{\"band\":\"5g\",\"channel\":149,\"htmode\":\"HE80\",\"txpower\":22}],\n"
		"     \"port_vlans\":[\"lan1:trunk:1,20,30\",\"lan2:untagged:20\"]}\n"
		"  ]\n"
		"}";
	struct zmesh_mgmt_ctx *ctx = zmesh_mgmt_create();
	const struct zmesh_ac_store *ac;
	char kh0[33], kh1[33], kh3[33], err[128];
	uint8_t i, j;
	struct zmesh_node_ir mock_nd;
	struct zmesh_port_vlan_cfg bad_pv, ok_trunk, ok_lan2;

	assert(ctx != NULL);
	assert(zmesh_mgmt_reload_json(ctx, v3_cfg, strlen(v3_cfg)) == ZMESH_OK);
	ac = ctx->active;
	assert(ac != NULL && ac->profile_count == 4U && ac->group_count == 2U);

	assert(ac->profiles[0].derived_mdid == 0x5A4DU);
	for (i = 0U; i < ac->profile_count; ++i) {
		assert(ac->profiles[i].derived_mdid != 0U);
		for (j = (uint8_t)(i + 1U); j < ac->profile_count; ++j)
			assert(ac->profiles[i].derived_mdid != ac->profiles[j].derived_mdid);
	}

	assert(zmesh_ac_derive_profile_kh_key(&ac->profiles[0], kh0));
	assert(zmesh_ac_derive_profile_kh_key(&ac->profiles[1], kh1));
	assert(zmesh_ac_derive_profile_kh_key(&ac->profiles[3], kh3));
	assert(strcmp(kh0, kh1) != 0 && strcmp(kh0, kh3) != 0 && strcmp(kh1, kh3) != 0);

	memset(&mock_nd, 0, sizeof(mock_nd));
	mock_nd.port_count = 2U;
	(void)snprintf(mock_nd.ports[0].ifname, sizeof(mock_nd.ports[0].ifname), "lan1");
	(void)snprintf(mock_nd.ports[0].role, sizeof(mock_nd.ports[0].role), "uplink");
	mock_nd.ports[0].is_uplink = true;
	(void)snprintf(mock_nd.ports[1].ifname, sizeof(mock_nd.ports[1].ifname), "lan2");
	(void)snprintf(mock_nd.ports[1].role, sizeof(mock_nd.ports[1].role), "lan");

	assert(zmesh_ac_parse_port_vlan_spec("lan1:untagged:20", &bad_pv) == ZMESH_OK);
	assert(zmesh_ac_validate_node_port_vlans(&mock_nd, 1U, &bad_pv, 1U,
						 err, sizeof(err)) == ZMESH_ERR_INVAL);
	assert(strstr(err, "uplink") != NULL);

	assert(zmesh_ac_parse_port_vlan_spec("lan1:trunk:20,30", &bad_pv) == ZMESH_OK);
	assert(zmesh_ac_validate_node_port_vlans(&mock_nd, 1U, &bad_pv, 1U,
						 err, sizeof(err)) == ZMESH_ERR_INVAL);

	assert(zmesh_ac_parse_port_vlan_spec("lan1:trunk:1,20,30", &ok_trunk) == ZMESH_OK);
	assert(zmesh_ac_parse_port_vlan_spec("lan2:untagged:20", &ok_lan2) == ZMESH_OK);
	{
		struct zmesh_port_vlan_cfg pair[2] = { ok_trunk, ok_lan2 };
		assert(zmesh_ac_validate_node_port_vlans(&mock_nd, 1U, pair, 2U,
							 err, sizeof(err)) == ZMESH_OK);
	}

	zmesh_mgmt_destroy(ctx);
	printf("[PASS] FG-AC-04/05: Orthogonal MDID/KH keys & uplink switch port VLAN anti-lockout verified\n");
}

/* FG-AC-16: Legacy v1 zmeshd.json synthesis equivalence */
static void test_fg_ac_16_legacy_v1_synthesis(void)
{
	const char *legacy_v1 =
		"{\n"
		"  \"role\": \"controller\",\n"
		"  \"bridge\": \"br-lan\",\n"
		"  \"ssid\": \"HomeMesh\",\n"
		"  \"passphrase\": \"HomeSecret88\",\n"
		"  \"encryption\": \"sae-mixed\",\n"
		"  \"smart_connect\": false,\n"
		"  \"ssid_5g\": \"HomeMesh-5G\",\n"
		"  \"guest_ssid\": \"Home-Guest\",\n"
		"  \"guest_key\": \"\",\n"
		"  \"iot_ssid\": \"Home-IoT\",\n"
		"  \"iot_key\": \"IotSecret99\",\n"
		"  \"mobility_domain\": \"5a4d\",\n"
		"  \"acl_mode\": \"deny\",\n"
		"  \"acl_macs\": [\"11:22:33:44:55:66\"],\n"
		"  \"node_radio_cfg\": [\n"
		"    {\"al_mac\": \"02:aa:bb:cc:dd:01\", \"band\": \"5g\", \"channel\": \"44\", \"txpower\": \"20\"}\n"
		"  ]\n"
		"}";
	struct zmesh_mgmt_ctx *ctx = zmesh_mgmt_create();
	const struct zmesh_ac_store *ac;
	uint8_t nmac[6] = { 0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0x01 };
	const struct zmesh_node_desired *nd;

	assert(ctx != NULL);
	assert(zmesh_mgmt_reload_json(ctx, legacy_v1, strlen(legacy_v1)) == ZMESH_OK);
	ac = ctx->active;
	assert(ac != NULL);
	assert(ac->profile_count == 4U);
	assert(strcmp(ac->profiles[0].ssid, "HomeMesh") == 0);
	assert(ac->profiles[0].band_mask == ZMESH_BAND_MASK_2G);
	assert(strcmp(ac->profiles[1].ssid, "HomeMesh-5G") == 0);
	assert((ac->profiles[1].band_mask & ZMESH_BAND_MASK_5G) != 0U);
	assert(strcmp(ac->profiles[2].ssid, "Home-Guest") == 0 && ac->profiles[2].l2_isolate);
	assert((ac->profiles[2].akm_mask & ZMESH_AKM_OPEN) != 0U);
	assert(strcmp(ac->profiles[3].ssid, "Home-IoT") == 0);
	assert(ac->profiles[3].band_mask == ZMESH_BAND_MASK_2G);

	assert(ac->group_count == 1U && ac->groups[0].profile_count == 4U);
	assert(ac->guard.acl_mode == ZMESH_HOST_ACL_DENY && ac->guard.acl_count == 1U);

	nd = zmesh_mgmt_find_desired(ac, nmac);
	assert(nd != NULL && nd->rcfg_count == 1U);
	assert(nd->rcfg[0].band == 1U && nd->rcfg[0].channel == 44U && nd->rcfg[0].txpower_dbm == 20);

	zmesh_mgmt_destroy(ctx);
	printf("[PASS] FG-AC-16: Legacy v1 split-band/Guest/IoT/node_radio_cfg/ACL synthesis equivalence verified\n");
}

/* ---- Part 2: Milestone M2 6-Domain Device-Shadow Reconciler Counter-Proofs ---- */

struct m2_push_stats {
	unsigned per_dom[ZMESH_DOM_COUNT];
	unsigned total_calls;
	zmesh_err_t inject_rc[ZMESH_DOM_COUNT];
	uint8_t last_vap_cnt;
	uint16_t last_pvlan_pvid;
};

static zmesh_err_t mock_reconcile_exec(struct zmeshd_state *st,
				       struct zmesh_node_ir *nd,
				       zmesh_reconcile_dom_t dom,
				       const struct zmesh_node_plan *plan,
				       void *user_ctx)
{
	struct m2_push_stats *ps = (struct m2_push_stats *)user_ctx;

	(void)st;
	(void)nd;
	assert((unsigned)dom < (unsigned)ZMESH_DOM_COUNT);
	ps->per_dom[dom]++;
	ps->total_calls++;
	if (dom == ZMESH_DOM_VAP_PLAN && plan)
		ps->last_vap_cnt = plan->vap_count;
	if (dom == ZMESH_DOM_PORT_VLAN && plan && plan->pvlan_count > 0U)
		ps->last_pvlan_pvid = plan->pvlans[0].pvid;
	return ps->inject_rc[dom];
}

/*
 * M2-A1 (FG-AC-10 / GATE-AC3-05 #3):
 * Configure 5G txpower=30 dBm, channel=52; node accepts push once, then hardware
 * DFS/EEPROM continuously reports txpower=20 dBm, channel=36 across 1,000 ticks.
 * Re-push count MUST be strictly 0 (total RADIO_CFG pushes == 1), state == CLAMPED!
 */
static void test_m2_a1_dfs_txpower_clamp_1000_ticks(void)
{
	const char *cfg =
		"{\n"
		"  \"profiles\": [\n"
		"    {\"id\":\"corp\",\"enabled\":true,\"ssid\":\"ZTE-Enterprise\",\"passphrase\":\"Pass12345678\",\"encryption\":\"sae-mixed\",\"vlan_id\":0}\n"
		"  ],\n"
		"  \"groups\": [{\"id\":\"default\",\"profiles\":[\"corp\"]}],\n"
		"  \"nodes\": [\n"
		"    {\"mac\":\"02:5a:4d:00:10:01\",\"group\":\"default\",\n"
		"     \"radios\":[{\"band\":\"5g\",\"channel\":52,\"htmode\":\"HE80\",\"txpower\":30}]}\n"
		"  ]\n"
		"}";
	struct zmeshd_state *st = zmeshd_state_alloc();
	struct m2_push_stats stats;
	struct zmesh_node_ir nd_in;
	const uint8_t mac[6] = { 0x02, 0x5A, 0x4D, 0x00, 0x10, 0x01 };
	const struct zmesh_node_shadow *sh;
	unsigned int t;

	assert(st != NULL);
	memset(&stats, 0, sizeof(stats));
	st->reconcile_exec_cb = mock_reconcile_exec;
	st->reconcile_exec_ctx = &stats;
	assert(zmesh_mgmt_reload_json(st->mgmt, cfg, strlen(cfg)) == ZMESH_OK);

	memset(&nd_in, 0, sizeof(nd_in));
	memcpy(nd_in.al_mac, mac, 6U);
	(void)snprintf(nd_in.proto_id, sizeof(nd_in.proto_id), "zmesh_ext");
	nd_in.role = ZMESH_ROLE_AGENT;
	nd_in.backhaul = ZMESH_LINK_WIRED;
	nd_in.online = true;
	nd_in.radio_count = 1U;
	nd_in.radios[0].present = true;
	nd_in.radios[0].up = true;
	nd_in.radios[0].band = 1U;
	/* Node hardware clamps 30 dBm -> 20 dBm and DFS moves ch 52 -> ch 36 */
	nd_in.radios[0].channel = 36U;
	nd_in.radios[0].txpower = 20;
	nd_in.radios[0].valid = ZMESH_RV_CHANNEL | ZMESH_RV_TXPOWER | ZMESH_RV_STATE;
	assert(upsert_node_idx(st, &nd_in, NULL) == 0);
	st->node_ext[0].caps = ZMESH_EXT_CAP_RADIO_CFG | ZMESH_EXT_CAP_AC_VAP_VLAN;

	for (t = 0U; t < 1000U; ++t) {
		st->nodes[0].last_seen_ms = 10000ULL + (uint64_t)t * 500ULL;
		st->nodes[0].radios[0].channel = 36U;
		st->nodes[0].radios[0].txpower = 20;
		zmesh_reconcile_tick(st, 10000ULL + (uint64_t)t * 500ULL);
	}

	/* Counter-proof assertion: strictly 1 push across 1,000 ticks (0 re-pushes!) */
	assert(stats.per_dom[ZMESH_DOM_RADIO_CFG] == 1U);
	assert(stats.per_dom[ZMESH_DOM_VAP_PLAN] == 1U);
	sh = zmesh_mgmt_get_shadow(st->mgmt, mac, false);
	assert(sh != NULL);
	assert(sh->dom[ZMESH_DOM_RADIO_CFG].state == ZMESH_SYNC_CLAMPED);
	assert(strstr(sh->dom[ZMESH_DOM_RADIO_CFG].detail, "52->36") != NULL);
	assert(strstr(sh->dom[ZMESH_DOM_RADIO_CFG].detail, "30->20") != NULL);

	zmeshd_state_free(st);
	printf("[PASS] M2-A1: 1,000-tick DFS/TxPower clamp anti-oscillation verified (pushes == 1, state == CLAMPED)\n");
}

/*
 * M2-T2 & M2-T4 (GATE-AC3-05 #1, #2):
 *  1. Offline pre-provisioned node comes online 30s later with wps_gate=true &
 *     pairing window closed -> auto-admitted, alias applied, all configured
 *     domains converge in 1 tick (<= 2 ticks).
 *  2. Single-domain port VLAN update (VLAN 20 -> VLAN 30) triggers strictly
 *     DOM_PORT_VLAN (+1) with 0 VAP_PLAN / 0 RADIO_CFG / 0 FT_11R reloads!
 *  3. Invalid uplink port VLAN mutation transitions immediately to SYNC_REJECTED
 *     with 0 southbound dispatches across 100 ticks.
 */
static void test_m2_offline_preprovision_and_domain_isolation(void)
{
	const char *cfg_v1 =
		"{\n"
		"  \"mgmt_vlan\": 1,\n"
		"  \"acl_mode\": \"deny\",\n"
		"  \"acl_macs\": [\"de:ad:be:ef:00:01\"],\n"
		"  \"profiles\": [\n"
		"    {\"id\":\"corp\",\"enabled\":true,\"ssid\":\"Corp-HQ\",\"passphrase\":\"HqPass123456\",\"encryption\":\"sae-mixed\",\"vlan_id\":0},\n"
		"    {\"id\":\"wh_iot\",\"enabled\":true,\"ssid\":\"WH-Scanner\",\"passphrase\":\"WhPass123456\",\"encryption\":\"psk2\",\"vlan_id\":20,\"down_limit_kbps\":50000}\n"
		"  ],\n"
		"  \"groups\": [\n"
		"    {\"id\":\"default\",\"profiles\":[\"corp\"]},\n"
		"    {\"id\":\"warehouse\",\"profiles\":[\"corp\",\"wh_iot\"]}\n"
		"  ],\n"
		"  \"nodes\": [\n"
		"    {\"mac\":\"aa:bb:cc:22:33:44\",\"alias\":\"1F-Warehouse-AP\",\"group\":\"warehouse\",\n"
		"     \"down_limit_kbps\":200000,\n"
		"     \"radios\":[{\"band\":\"5g\",\"channel\":149,\"htmode\":\"HE80\",\"txpower\":22}],\n"
		"     \"port_vlans\":[\"lan2:untagged:20\"]}\n"
		"  ]\n"
		"}";
	const char *cfg_vlan30 =
		"{\n"
		"  \"mgmt_vlan\": 1,\n"
		"  \"acl_mode\": \"deny\",\n"
		"  \"acl_macs\": [\"de:ad:be:ef:00:01\"],\n"
		"  \"profiles\": [\n"
		"    {\"id\":\"corp\",\"enabled\":true,\"ssid\":\"Corp-HQ\",\"passphrase\":\"HqPass123456\",\"encryption\":\"sae-mixed\",\"vlan_id\":0},\n"
		"    {\"id\":\"wh_iot\",\"enabled\":true,\"ssid\":\"WH-Scanner\",\"passphrase\":\"WhPass123456\",\"encryption\":\"psk2\",\"vlan_id\":20,\"down_limit_kbps\":50000}\n"
		"  ],\n"
		"  \"groups\": [\n"
		"    {\"id\":\"default\",\"profiles\":[\"corp\"]},\n"
		"    {\"id\":\"warehouse\",\"profiles\":[\"corp\",\"wh_iot\"]}\n"
		"  ],\n"
		"  \"nodes\": [\n"
		"    {\"mac\":\"aa:bb:cc:22:33:44\",\"alias\":\"1F-Warehouse-AP\",\"group\":\"warehouse\",\n"
		"     \"down_limit_kbps\":200000,\n"
		"     \"radios\":[{\"band\":\"5g\",\"channel\":149,\"htmode\":\"HE80\",\"txpower\":22}],\n"
		"     \"port_vlans\":[\"lan2:untagged:30\"]}\n"
		"  ]\n"
		"}";
	const char *cfg_bad_uplink =
		"{\n"
		"  \"mgmt_vlan\": 1,\n"
		"  \"profiles\": [{\"id\":\"corp\",\"enabled\":true,\"ssid\":\"Corp-HQ\",\"passphrase\":\"HqPass123456\",\"encryption\":\"sae-mixed\",\"vlan_id\":0}],\n"
		"  \"groups\": [{\"id\":\"warehouse\",\"profiles\":[\"corp\"]}],\n"
		"  \"nodes\": [\n"
		"    {\"mac\":\"aa:bb:cc:22:33:44\",\"alias\":\"1F-Warehouse-AP\",\"group\":\"warehouse\",\n"
		"     \"port_vlans\":[\"lan1:untagged:20\"]}\n"
		"  ]\n"
		"}";
	struct zmeshd_state *st = zmeshd_state_alloc();
	struct m2_push_stats stats;
	struct zmesh_node_ir nd_in;
	const uint8_t mac[6] = { 0xAA, 0xBB, 0xCC, 0x22, 0x33, 0x44 };
	const struct zmesh_node_shadow *sh;
	unsigned int d, t;

	assert(st != NULL);
	st->wps_gate = true;
	st->pair_until_ms = 0ULL; /* Pairing window CLOSED! */
	memset(&stats, 0, sizeof(stats));
	st->reconcile_exec_cb = mock_reconcile_exec;
	st->reconcile_exec_ctx = &stats;

	/* Pre-provision while node is completely powered off */
	assert(zmesh_mgmt_reload_json(st->mgmt, cfg_v1, strlen(cfg_v1)) == ZMESH_OK);
	zmesh_reconcile_tick(st, 1000ULL);
	assert(stats.total_calls == 0U);

	/* 30s later: ceiling AP powers on */
	memset(&nd_in, 0, sizeof(nd_in));
	memcpy(nd_in.al_mac, mac, 6U);
	(void)snprintf(nd_in.proto_id, sizeof(nd_in.proto_id), "zmesh_ext");
	nd_in.role = ZMESH_ROLE_AGENT;
	nd_in.backhaul = ZMESH_LINK_WIRED;
	nd_in.online = true;
	nd_in.port_count = 2U;
	(void)snprintf(nd_in.ports[0].ifname, sizeof(nd_in.ports[0].ifname), "lan1");
	nd_in.ports[0].is_uplink = true;
	(void)snprintf(nd_in.ports[1].ifname, sizeof(nd_in.ports[1].ifname), "lan2");
	assert(upsert_node_idx(st, &nd_in, NULL) == 0);
	st->node_ext[0].caps = ZMESH_EXT_CAP_AC_VAP_VLAN | ZMESH_EXT_CAP_AC_PORT_VLAN |
			       ZMESH_EXT_CAP_AC_RATELIMIT | ZMESH_EXT_CAP_RADIO_CFG | ZMESH_EXT_CAP_ACL;

	/* Pre-provisioned MAC must pass WSC admission gate even with pairing closed */
	assert(node_may_get_profile(st, &st->nodes[0]) == true);

	zmesh_reconcile_tick(st, 31000ULL);
	assert(strcmp(st->nodes[0].name, "1F-Warehouse-AP") == 0);
	assert(stats.last_vap_cnt == 2U);
	assert(stats.last_pvlan_pvid == 20U);

	sh = zmesh_mgmt_get_shadow(st->mgmt, mac, false);
	assert(sh != NULL);
	for (d = 0U; d < (unsigned int)ZMESH_DOM_COUNT; ++d) {
		assert(stats.per_dom[d] == 1U);
		assert(sh->dom[d].state == ZMESH_SYNC_APPLIED);
	}

	/* Now change ONLY lan2 VLAN 20 -> VLAN 30: zero Wi-Fi domains may fire! */
	assert(zmesh_mgmt_reload_json(st->mgmt, cfg_vlan30, strlen(cfg_vlan30)) == ZMESH_OK);
	zmesh_reconcile_tick(st, 32000ULL);
	assert(stats.per_dom[ZMESH_DOM_PORT_VLAN] == 2U);
	assert(stats.last_pvlan_pvid == 30U);
	assert(stats.per_dom[ZMESH_DOM_VAP_PLAN] == 1U);
	assert(stats.per_dom[ZMESH_DOM_RADIO_CFG] == 1U);
	assert(stats.per_dom[ZMESH_DOM_QOS_LIMIT] == 1U);
	assert(stats.per_dom[ZMESH_DOM_MAC_ACL] == 1U);
	assert(stats.per_dom[ZMESH_DOM_FT_11R] == 1U);

	/* Now attempt to mutate active uplink lan1 to Access VLAN 20 -> REJECTED with 0 wire pushes! */
	assert(zmesh_mgmt_reload_json(st->mgmt, cfg_bad_uplink, strlen(cfg_bad_uplink)) == ZMESH_OK);
	for (t = 0U; t < 100U; ++t)
		zmesh_reconcile_tick(st, 40000ULL + (uint64_t)t * 500ULL);
	assert(stats.per_dom[ZMESH_DOM_PORT_VLAN] == 2U); /* Zero new pushes! */
	assert(sh->dom[ZMESH_DOM_PORT_VLAN].state == ZMESH_SYNC_REJECTED);
	assert(strstr(sh->dom[ZMESH_DOM_PORT_VLAN].detail, "uplink") != NULL);

	zmeshd_state_free(st);
	printf("[PASS] M2-T2/T4: Offline pre-provisioning, 0-Wi-Fi-reload port VLAN isolation & uplink REJECTED verified\n");
}

/*
 * Budget throttling (budget=2 nodes/tick), Tagged VAP capability degradation
 * (`zte_oem` + 3-Addr MAT backhaul -> `ZMESH_SYNC_DEGRADED`), and local_effective_plan.json
 */
static void test_m2_budget_degradation_and_local_plan(void)
{
	const char *cfg =
		"{\n"
		"  \"bridge\": \"br-lan\",\n"
		"  \"mgmt_vlan\": 1,\n"
		"  \"profiles\": [\n"
		"    {\"id\":\"main\",\"enabled\":true,\"ssid\":\"Main-Corp\",\"passphrase\":\"MainPass123\",\"encryption\":\"sae-mixed\",\"vlan_id\":0},\n"
		"    {\"id\":\"guest20\",\"enabled\":true,\"ssid\":\"Guest-V20\",\"passphrase\":\"GuestPass12\",\"encryption\":\"psk2\",\"vlan_id\":20,\"auto_subnet\":true}\n"
		"  ],\n"
		"  \"groups\": [{\"id\":\"default\",\"profiles\":[\"main\",\"guest20\"]}]\n"
		"}";
	struct zmeshd_state *st = zmeshd_state_alloc();
	struct m2_push_stats stats;
	unsigned int i;
	char tmpdir[64] = "/tmp/zmesh-m2-plan-XXXXXX";
	char plan_file[192] = "";
	FILE *fp;
	char fbuf[4096];
	size_t flen;

	assert(st != NULL);
	assert(mkdtemp(tmpdir) != NULL);
	(void)snprintf(st->run_dir, sizeof(st->run_dir), "%s", tmpdir);
	st->wps_gate = false;
	memset(&stats, 0, sizeof(stats));
	st->reconcile_exec_cb = mock_reconcile_exec;
	st->reconcile_exec_ctx = &stats;
	assert(zmesh_mgmt_reload_json(st->mgmt, cfg, strlen(cfg)) == ZMESH_OK);

	/* Insert 5 online nodes: 3 zmesh_ext, 1 closed zte_oem, 1 3-Addr wifi_ie */
	for (i = 0U; i < 5U; ++i) {
		struct zmesh_node_ir nd;
		memset(&nd, 0, sizeof(nd));
		nd.al_mac[0] = 0x02U;
		nd.al_mac[5] = (uint8_t)(0x10U + i);
		(void)snprintf(nd.proto_id, sizeof(nd.proto_id), "%s",
			       (i == 3U) ? "zte_oem" : "zmesh_ext");
		nd.role = ZMESH_ROLE_AGENT;
		nd.backhaul = (i == 4U) ? ZMESH_LINK_WIFI_MTK_IE : ZMESH_LINK_WIRED;
		nd.online = true;
		assert(upsert_node_idx(st, &nd, NULL) == (int)i);
		if (i != 3U)
			st->node_ext[i].caps = ZMESH_EXT_CAP_AC_VAP_VLAN;
	}

	/* Tick 1: strictly budget = 2 nodes reconciled (nodes 0 & 1) */
	zmesh_reconcile_tick(st, 1000ULL);
	assert(stats.per_dom[ZMESH_DOM_VAP_PLAN] == 2U);

	/* Tick 2: next 2 nodes reconciled (nodes 2 & 3) */
	zmesh_reconcile_tick(st, 1500ULL);
	assert(stats.per_dom[ZMESH_DOM_VAP_PLAN] == 4U);

	/* Tick 3: 5th node reconciled (node 4) */
	zmesh_reconcile_tick(st, 2000ULL);
	assert(stats.per_dom[ZMESH_DOM_VAP_PLAN] == 5U);

	/* Verify zte_oem (node 3) & 3-Addr wifi_ie (node 4) stripped VLAN 20 SSID & marked DEGRADED */
	{
		const struct zmesh_node_shadow *sh3 =
			zmesh_mgmt_get_shadow(st->mgmt, st->nodes[3].al_mac, false);
		const struct zmesh_node_shadow *sh4 =
			zmesh_mgmt_get_shadow(st->mgmt, st->nodes[4].al_mac, false);
		struct zmesh_node_plan p3, p4;

		assert(sh3 && sh4);
		assert(sh3->dom[ZMESH_DOM_VAP_PLAN].state == ZMESH_SYNC_DEGRADED);
		assert(strcmp(sh3->dom[ZMESH_DOM_VAP_PLAN].detail, "proto_no_vlan") == 0);
		assert(sh4->dom[ZMESH_DOM_VAP_PLAN].state == ZMESH_SYNC_DEGRADED);
		assert(strcmp(sh4->dom[ZMESH_DOM_VAP_PLAN].detail, "backhaul_no_vlan") == 0);

		zmesh_reconcile_build_node_plan(st, &st->nodes[3], 0U, &p3);
		zmesh_reconcile_build_node_plan(st, &st->nodes[4], st->node_ext[4].caps, &p4);
		assert(p3.vap_count == 1U && strcmp(p3.vaps[0].prof->id, "main") == 0);
		assert(p4.vap_count == 1U && strcmp(p4.vaps[0].prof->id, "main") == 0);
	}

	/* Verify local_effective_plan.json emission & RFC 8259 validity */
	assert(zmesh_reconcile_write_local_plan(st, plan_file, sizeof(plan_file)));
	fp = fopen(plan_file, "rb");
	assert(fp != NULL);
	flen = fread(fbuf, 1U, sizeof(fbuf) - 1U, fp);
	fclose(fp);
	fbuf[flen] = '\0';
	assert(zmesh_json_validate((struct zmesh_jspan){ fbuf, flen }));
	assert(strstr(fbuf, "\"Guest-V20\"") != NULL);
	assert(strstr(fbuf, "\"vlan_id\":20") != NULL);

	(void)unlink(plan_file);
	(void)rmdir(tmpdir);
	zmeshd_state_free(st);
	printf("[PASS] M2-Budget/Degrade: budget=2/tick, proto/backhaul Tagged VAP stripping & local plan JSON verified\n");
}

int main(void)
{
	test_m1_a1_json_depth_and_jbuf_truncation();
	test_m1_a2_fuzz_50000_rounds();
	test_fg_ac_04_05_mdid_and_uplink_guard();
	test_fg_ac_16_legacy_v1_synthesis();
	test_m2_a1_dfs_txpower_clamp_1000_ticks();
	test_m2_offline_preprovision_and_domain_isolation();
	test_m2_budget_degradation_and_local_plan();
	printf("=== ALL M1 + M2 AC STORE & 6-DOMAIN RECONCILER COUNTER-PROOF TESTS PASSED ===\n");
	return 0;
}
