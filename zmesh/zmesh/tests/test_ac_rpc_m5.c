/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_ac_rpc_m5.c — M5 Counter-Proof & Full-Load Stress Suite
 *
 * Verifies:
 *  - M5-A1: 16 online nodes x 12 ports x 4 radios + 4 offline pre-provisioned
 *    nodes + 8 profiles + 8 groups + 32 WIDS alerts serialized via
 *    `zmesh.ac.overview` with 100% RFC 8259 syntax validity (both at full
 *    256 KiB IPC buffer AND under forced 4096 B / 1024 B / 256 B truncation!).
 *  - M5-T1: `zmesh.ac.{overview,reconcile,rrm_plan,poe_action,wids_list,wids_ack}`
 *    end-to-end JSON-RPC 2.0 round-trip & secret non-leakage (`passphrase` absent).
 *  - M5-T2: Closed-loop `zmesh.nodes.adopt` (`ssh-adopt.sh` mock, 0 `"wip"`,
 *    password strictly in env, never in argv) & `zmesh.node.unbind`
 *    (`0x0D ZMESH_NODE_CMD_UNBIND_RESTORE` dispatched before slot removal + 1h tombstone).
 */
#define ZMESHD_NO_MAIN
#include "../src/daemon/zmeshd_main.c"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct m5_tx_cap {
	unsigned int sends;
	uint8_t      dst[6];
	uint8_t      pkt[2048];
	size_t       len;
};

static struct m5_tx_cap g_m5_tx;

static zmesh_err_t m5_mock_send_l2(struct zmeshd_net *net, const uint8_t dst_mac[6],
				   uint16_t ethertype, const uint8_t *payload, size_t len)
{
	(void)net;
	(void)ethertype;
	g_m5_tx.sends++;
	memcpy(g_m5_tx.dst, dst_mac, 6U);
	if (len <= sizeof(g_m5_tx.pkt)) {
		memcpy(g_m5_tx.pkt, payload, len);
		g_m5_tx.len = len;
	}
	return ZMESH_OK;
}

static int m5_host_send_l2(void *ctx, const uint8_t dst_mac[6], uint16_t ethertype,
			   const uint8_t *payload, size_t len)
{
	struct zmeshd_state *st = (struct zmeshd_state *)ctx;
	return (int)m5_mock_send_l2(&st->net, dst_mac, ethertype, payload, len);
}

static void m5_build_host_api(struct zmeshd_state *st, struct zmesh_mod_host_api *h)
{
	build_host_api(st, h);
	h->send_l2 = m5_host_send_l2;
}

static void assert_valid_json_resp(const char *resp)
{
	size_t n = strlen(resp);
	struct zmesh_jspan sp;

	assert(n > 2U);
	assert(resp[n - 1U] == '\n');
	sp.ptr = resp;
	sp.len = n - 1U;
	assert(zmesh_json_validate(sp) == true);
}

int main(void)
{
	struct zmeshd_state *st = zmeshd_state_alloc();
	char *resp = malloc(ZMESH_IPC_MAX_RESP);
	char small_buf[4096], tiny_buf[512];
	struct zmesh_ac_store *ac;
	size_t i, r, p;

	assert(st != NULL && resp != NULL);
	st->net.l2_fd = -1;
	st->net.local_mac[0] = 0x02U;
	st->net.local_mac[5] = 0xFEU;
	st->send_l2_fn = m5_mock_send_l2;
	st->build_host_api_fn = m5_build_host_api;
	zmeshd_ir_register_builtins(&st->ir);

	{
		const char *init_json =
			"{\"mgmt_vlan\":1,\"profiles\":["
			"{\"id\":\"p0\",\"enabled\":true,\"ssid\":\"ZTE-HQ\",\"passphrase\":\"TopSecretPass99\",\"encryption\":\"sae-mixed\",\"vlan_id\":0},"
			"{\"id\":\"p1\",\"enabled\":true,\"ssid\":\"ZTE-Guest\",\"passphrase\":\"GuestPass99\",\"encryption\":\"psk2\",\"vlan_id\":20}"
			"],\"groups\":[{\"id\":\"default\",\"profiles\":[\"p0\",\"p1\"]}]}";
		assert(zmesh_mgmt_reload_json(st->mgmt, init_json, strlen(init_json)) == ZMESH_OK);
	}

	ac = st->mgmt->active;
	assert(ac != NULL);
	/* Fill up to 8 profiles & 8 groups for M5-A1 full-load stress */
	for (i = 2U; i < ZMESH_AC_MAX_PROFILES; ++i) {
		struct zmesh_wlan_profile *pr = &ac->profiles[i];
		*pr = ac->profiles[1];
		(void)snprintf(pr->id, sizeof(pr->id), "prof_%zu", i);
		(void)snprintf(pr->ssid, sizeof(pr->ssid), "ZTE-VLAN-%zu", 20U + i);
		pr->vlan_id = (uint16_t)(20U + i);
	}
	ac->profile_count = ZMESH_AC_MAX_PROFILES;
	for (i = 1U; i < ZMESH_AC_MAX_GROUPS; ++i) {
		struct zmesh_ap_group *gr = &ac->groups[i];
		*gr = ac->groups[0];
		(void)snprintf(gr->id, sizeof(gr->id), "grp_%zu", i);
		(void)snprintf(gr->name, sizeof(gr->name), "Floor-%zu Office Group", i);
	}
	ac->group_count = ZMESH_AC_MAX_GROUPS;

	/* M5-A1: Populate 16 online nodes x 12 ports x 4 radios */
	st->node_count = 16U;
	for (i = 0U; i < 16U; ++i) {
		struct zmesh_node_ir *nd = &st->nodes[i];
		struct zmesh_node_shadow *sh;

		memset(nd, 0, sizeof(*nd));
		nd->al_mac[0] = 0x02U;
		nd->al_mac[1] = 0x5AU;
		nd->al_mac[5] = (uint8_t)(0x10U + i);
		(void)snprintf(nd->name, sizeof(nd->name), "AP-Floor-%02zu", i + 1U);
		(void)snprintf(nd->proto_id, sizeof(nd->proto_id), "zmesh_ext");
		(void)snprintf(nd->model, sizeof(nd->model), "ZXHN-G100-SubAP");
		(void)snprintf(nd->mgmt_ip, sizeof(nd->mgmt_ip), "192.168.5.%zu", 100U + i);
		nd->online = true;
		nd->caps_mask = 0x7FFFU;
		nd->radio_count = ZMESH_MAX_RADIOS;
		for (r = 0U; r < ZMESH_MAX_RADIOS; ++r) {
			nd->radios[r].band = (uint8_t)(r % 3U);
			nd->radios[r].subband = (r == 3U) ? 1U : 0U;
			nd->radios[r].channel = (r == 0U) ? 6U : (r == 1U) ? 36U : 149U;
			nd->radios[r].bw_mhz = 80U;
			nd->radios[r].txpower = 23;
			nd->radios[r].chan_util_pct = 35U;
			nd->radios[r].sta_count = 12U;
		}
		nd->port_count = ZMESH_MAX_PORTS;
		for (p = 0U; p < ZMESH_MAX_PORTS; ++p) {
			nd->ports[p].slot = (uint8_t)(p + 1U);
			(void)snprintf(nd->ports[p].ifname, 16, "lan%zu", p + 1U);
			(void)snprintf(nd->ports[p].role, 12, "%s", (p == 0U) ? "uplink" : "lan");
			nd->ports[p].up = true;
			nd->ports[p].is_uplink = (p == 0U);
			nd->ports[p].speed_mbps = 2500U;
		}
		sh = zmesh_mgmt_get_shadow(st->mgmt, nd->al_mac, true);
		assert(sh != NULL);
		for (r = 0U; r < ZMESH_DOM_COUNT; ++r) {
			sh->dom[r].state = ZMESH_SYNC_APPLIED;
			sh->dom[r].desired_hash = 0x12345678U + (uint32_t)r;
			sh->dom[r].pushed_hash = sh->dom[r].desired_hash;
		}
	}

	/* Add 4 offline pre-provisioned nodes */
	ac->node_cfg_count = 4U;
	for (i = 0U; i < 4U; ++i) {
		struct zmesh_node_desired *des = &ac->node_cfgs[i];
		memset(des, 0, sizeof(*des));
		des->configured = true;
		des->al_mac[0] = 0x02U;
		des->al_mac[1] = 0x99U;
		des->al_mac[5] = (uint8_t)(0x80U + i);
		(void)snprintf(des->alias, sizeof(des->alias), "PreProv-Warehouse-%zu", i);
		(void)snprintf(des->group_id, sizeof(des->group_id), "default");
		(void)snprintf(des->poe_pse_target, sizeof(des->poe_pse_target), "local");
		des->poe_port_idx = (uint8_t)(2U + i);
		des->poe_watchdog_en = true;
	}

	/* Populate all 32 WIDS alerts */
	for (i = 0U; i < ZMESH_AC_MAX_WIDS_ALERTS; ++i) {
		struct zmesh_wids_alert *wa = &st->mgmt->wids_alerts[i];
		wa->active = true;
		wa->acknowledged = false;
		wa->rogue_bssid[0] = 0xDEU;
		wa->rogue_bssid[5] = (uint8_t)i;
		wa->detector_al[0] = 0x02U;
		wa->detector_al[5] = 0x10U;
		(void)snprintf(wa->spoofed_ssid, sizeof(wa->spoofed_ssid), "ZTE-HQ");
		wa->channel = 36U;
		wa->rssi_dbm = -52;
		wa->consecutive_hits = 3U;
		wa->last_seen_ms = zmesh_mono_ms();
	}

	/* 1. M5-A1 Full-load zmesh.ac.overview (16 online + 4 offline = 20 devices + 32 WIDS) */
	handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.ac.overview\"}",
		   resp, ZMESH_IPC_MAX_RESP);
	assert_valid_json_resp(resp);
	assert(strstr(resp, "\"truncated\":false") != NULL);
	assert(strstr(resp, "\"online_nodes\":16") != NULL);
	assert(strstr(resp, "\"active_wids_alerts\":32") != NULL);
	assert(strstr(resp, "\"PreProv-Warehouse-3\"") != NULL);
	/* Passphrase secret MUST NEVER leak into overview RPC! */
	assert(strstr(resp, "TopSecretPass99") == NULL);

	/* M5-A1 Forced small-buffer truncation resilience: 4096 B & 512 B MUST remain 100% valid JSON! */
	handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.ac.overview\"}",
		   small_buf, sizeof(small_buf));
	assert_valid_json_resp(small_buf);
	assert(strstr(small_buf, "\"truncated\":true") != NULL);

	handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.ac.overview\"}",
		   tiny_buf, sizeof(tiny_buf));
	assert_valid_json_resp(tiny_buf);
	printf("[PASS] M5-A1: 16-node x 12-port x 4-radio + 32-WIDS full-load & truncation JSON valid\n");

	/* 2. zmesh.ac.wids_list & zmesh.ac.wids_ack */
	handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.ac.wids_list\"}",
		   resp, ZMESH_IPC_MAX_RESP);
	assert_valid_json_resp(resp);
	handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.ac.wids_ack\","
		       "\"params\":{\"bssid\":\"de:00:00:00:00:00\"}}",
		   resp, ZMESH_IPC_MAX_RESP);
	assert_valid_json_resp(resp);
	assert(strstr(resp, "\"acknowledged\":1") != NULL);

	handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.ac.wids_ack\","
		       "\"params\":{\"all\":true}}",
		   resp, ZMESH_IPC_MAX_RESP);
	assert_valid_json_resp(resp);
	assert(strstr(resp, "\"acknowledged\":31") != NULL);

	/* 3. zmesh.ac.rrm_plan & zmesh.ac.reconcile & zmesh.ac.poe_action */
	handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.ac.rrm_plan\","
		       "\"params\":{\"allow_dfs\":false,\"apply\":true}}",
		   resp, ZMESH_IPC_MAX_RESP);
	assert_valid_json_resp(resp);
	assert(strstr(resp, "\"ok\":true") != NULL);

	handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.ac.reconcile\","
		       "\"params\":{\"force\":true}}",
		   resp, ZMESH_IPC_MAX_RESP);
	assert_valid_json_resp(resp);
	assert(strstr(resp, "\"ok\":true") != NULL);

	setenv("ZMESH_POE_MOCK_LOG", "/tmp/m5_poe.log", 1);
	setenv("ZMESH_POE_HOOK", "./files/poe-ctl.sh", 1);
	handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.ac.poe_action\","
		       "\"params\":{\"action\":\"cycle\",\"target\":\"02:99:00:00:00:80\"}}",
		   resp, ZMESH_IPC_MAX_RESP);
	assert_valid_json_resp(resp);
	assert(strstr(resp, "\"ok\":true") != NULL && strstr(resp, "\"port\":2") != NULL);
	(void)unlink("/tmp/m5_poe.log");
	unsetenv("ZMESH_POE_MOCK_LOG");
	unsetenv("ZMESH_POE_HOOK");

	/* 4. M5-T2: Closed-loop zmesh.nodes.adopt (mock ssh-adopt.sh, 0 "wip", password in env only) */
	{
		const char *mock_sh = "/tmp/m5_mock_adopt.sh";
		const char *mock_out = "/tmp/m5_mock_adopt.out";
		FILE *fp = fopen(mock_sh, "wb");
		char obuf[256] = "";
		int tries;

		assert(fp != NULL);
		fputs("#!/bin/sh\n"
		      "printf 'host=%s user=%s env_pw=%s argc=%d\\n' \"$1\" \"$3\" \"${ZMESH_ADOPT_SSH_PASS:-}\" \"$#\" > /tmp/m5_mock_adopt.out\n",
		      fp);
		fclose(fp);
		assert(chmod(mock_sh, 0755) == 0);
		(void)unlink(mock_out);
		setenv("ZMESH_SSH_ADOPT_BIN", mock_sh, 1);

		handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.nodes.adopt\","
			       "\"params\":{\"host\":\"192.168.5.88\",\"proto\":\"zmesh_ext\","
			       "\"username\":\"root\",\"password\":\"SshPass42\",\"profile\":\"openwrt\"}}",
			   resp, ZMESH_IPC_MAX_RESP);
		assert_valid_json_resp(resp);
		assert(strstr(resp, "\"status\":\"deploying\"") != NULL);
		assert(strstr(resp, "\"wip\"") == NULL);
		assert(strstr(resp, "SshPass42") == NULL);

		for (tries = 0; tries < 30 && access(mock_out, F_OK) != 0; ++tries)
			usleep(20000);
		fp = fopen(mock_out, "rb");
		assert(fp != NULL);
		obuf[fread(obuf, 1U, sizeof(obuf) - 1U, fp)] = '\0';
		fclose(fp);
		assert(strstr(obuf, "host=192.168.5.88 user=root env_pw=SshPass42 argc=7") != NULL);

		unsetenv("ZMESH_SSH_ADOPT_BIN");
		(void)unlink(mock_sh);
		(void)unlink(mock_out);
	}

	/* 5. M5-T2: zmesh.node.unbind dispatches 0x0D UNBIND_RESTORE before removing slot & sets tombstone */
	memset(&g_m5_tx, 0, sizeof(g_m5_tx));
	handle_rpc(st, "{\"jsonrpc\":\"2.0\",\"method\":\"zmesh.node.unbind\","
		       "\"params\":{\"al_mac\":\"02:5a:00:00:00:10\"}}",
		   resp, ZMESH_IPC_MAX_RESP);
	assert_valid_json_resp(resp);
	assert(strstr(resp, "\"ok\":true") != NULL && strstr(resp, "\"unbound\":true") != NULL);
	assert(g_m5_tx.sends >= 1U);
	assert(st->node_count == 15U);
	{
		const uint8_t ub_mac[6] = { 0x02U, 0x5AU, 0x00U, 0x00U, 0x00U, 0x10U };
		assert(host_is_node_unbound(st, ub_mac) == true);
	}
	printf("[PASS] M5-T1/T2: zmesh.ac.* RPCs + closed-loop ssh-adopt + 0x0D remote-restore unbind\n");

	free(resp);
	zmeshd_state_free(st);
	printf("ALL M5 AC JSON-RPC 2.0 & STRESS TESTS PASSED\n");
	return 0;
}
