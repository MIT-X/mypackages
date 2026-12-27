// SPDX-License-Identifier: GPL-2.0-only
/*
 * Whitebox regression tests for proto_tplink_tpds.c:
 *   1. Multi-fragment per-frame AES-128-CCM CMDU decryption (0x59 + 0x58),
 *      including relayed flags, max_pn tracking, Ethernet zero padding after EOM,
 *      tampered fragment rejection, corrupted/truncated trailing fragment rejection,
 *      mixed unicast/multicast key rejection, overlapping aad_len rejection, and
 *      plain_cap overflow rejection.
 *   2. tp_parse_mapd_json() resilience: ignore JSON without wlan_sta_list_* keys,
 *      only set has_mapd_seen once stations are reported, and apply 45s grace cutoff
 *      (with safe zero clamp when now_ms <= 45000).
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "zmesh_common.h"
#include "zmesh_crypto.h"
#include "zmesh_1905.h"
#include "zmesh_mod_abi.h"

#include "src/modules/proto_tplink_tpds.c"

struct mock_host_ctx {
	unsigned int report_calls;
	unsigned int prune_calls;
	uint8_t last_prune_mask;
	uint64_t last_prune_cutoff;
};

static void mock_report_client(void *ctx, const uint8_t node_al[6],
			       const struct zmesh_client_ir *cli)
{
	struct mock_host_ctx *m = (struct mock_host_ctx *)ctx;
	(void)node_al;
	(void)cli;
	m->report_calls++;
}

static bool parse_json(const char *s, struct tp_jval *out)
{
	return tp_js_parse(s, s + strlen(s), out, 0) != NULL;
}

static void mock_prune_clients(void *ctx, const uint8_t node_al[6],
			       uint8_t source_mask, uint64_t min_seen_ms)
{
	struct mock_host_ctx *m = (struct mock_host_ctx *)ctx;
	(void)node_al;
	m->prune_calls++;
	m->last_prune_mask = source_mask;
	m->last_prune_cutoff = min_seen_ms;
}

static size_t build_env(uint8_t *out, size_t cap,
			const uint8_t key[16], const uint8_t dst[6], const uint8_t src[6],
			uint16_t msg_type, uint16_t mid, uint8_t fid, uint8_t flags,
			uint64_t pn, const uint8_t *pt, size_t pt_len)
{
	uint8_t aad[64], pn_le[8], ct[256], tag[16], sub59[6];
	size_t aoff = 22U, ct_tag = pt_len + 16U, s58_val = 9U + ct_tag;
	size_t s58_tot = 3U + 6U + s58_val;
	int i;

	assert(pt_len <= sizeof(ct) && 15U + s58_tot <= cap);
	memcpy(aad, dst, 6U);
	memcpy(aad + 6U, src, 6U);
	aad[12] = 0x89U;
	aad[13] = 0x3AU;
	aad[14] = 0x00U;
	aad[15] = 0x00U;
	tp_wr_be16(aad + 16U, msg_type);
	tp_wr_be16(aad + 18U, mid);
	aad[20] = fid;
	aad[21] = flags;

	sub59[0] = 0x01U;
	tp_wr_be16(sub59 + 1U, 37U);
	tp_wr_be16(sub59 + 3U, (uint16_t)s58_tot);
	sub59[5] = 0x6AU;
	assert(tp_tlv_put_vendor_sub(aad, sizeof(aad), &aoff, 0x59U, sub59, 6U) && aoff == 37U);

	for (i = 0; i < 8; ++i)
		pn_le[i] = (uint8_t)((pn >> (i * 8)) & 0xFFU);
	assert(zmesh_aes128_ccm_encrypt(key, pn_le, 8U, aad, 37U,
					pt, pt_len, ct, tag, 16U) == 0);

	memcpy(out, aad + 22U, 15U);
	out[15] = ZMESH_TLV_VENDOR_SPECIFIC;
	tp_wr_be16(out + 16U, (uint16_t)(6U + s58_val));
	memcpy(out + 18U, TPDS_OUI, 3U);
	out[21] = 0x58U;
	tp_wr_be16(out + 22U, (uint16_t)s58_val);
	memcpy(out + 24U, pn_le, 8U);
	out[32] = 0x00U;
	memcpy(out + 33U, ct, pt_len);
	memcpy(out + 33U + pt_len, tag, 16U);
	return 33U + pt_len + 16U;
}

static void test_multifrag_decrypt(void)
{
	struct zmesh_mod_host_api host;
	static const uint8_t local_al[6] = { 0x02U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU };
	static const uint8_t src[6] = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
	static const uint8_t pt0[] = { 0x0BU, 0x00U, 0x05U, 0x00U, 0x0AU, 0xEBU, 0x6AU, 0x01U, 0x00U, 0x00U, 0x00U };
	static const uint8_t pt1[] = { 0x0BU, 0x00U, 0x05U, 0x00U, 0x0AU, 0xEBU, 0x6AU, 0x02U, 0x00U, 0x00U, 0x00U };
	uint8_t buf[512], plain[512];
	size_t n0, n1, plen = 0U;
	uint64_t pn = 0U;
	bool mcast = false;

	memset(&host, 0, sizeof(host));
	memcpy(host.local_al_mac, local_al, 6U);
	memset(&g_tp, 0, sizeof(g_tp));
	memset(g_tp.ucast_key, 0x11, 16U);
	memset(g_tp.mcast_key, 0x22, 16U);
	g_tp.keys_ready = true;

	/* 1. Valid 2-fragment unicast CMDU (flags 0x00 + 0x80) */
	n0 = build_env(buf, sizeof(buf), g_tp.ucast_key, local_al, src,
		       0x0003U, 0x1234U, 0U, 0x00U, 100U, pt0, sizeof(pt0));
	n1 = build_env(buf + n0, sizeof(buf) - n0, g_tp.ucast_key, local_al, src,
		       0x0003U, 0x1234U, 1U, 0x80U, 105U, pt1, sizeof(pt1));
	buf[n0 + n1] = 0U;
	buf[n0 + n1 + 1U] = 0U;
	buf[n0 + n1 + 2U] = 0U;
	assert(tp_try_decrypt_cmdu(&host, src, 0x0003U, 0x1234U, 0x80U,
				   buf, n0 + n1 + 3U, plain, sizeof(plain),
				   &plen, &pn, &mcast));
	assert(plen == 16U && pn == 105U && !mcast);
	assert(memcmp(plain, pt0, 8U) == 0 && memcmp(plain + 8U, pt1, 8U) == 0);

	/* 2. Valid 2-fragment relayed CMDU (flags 0x40 + 0xC0) */
	n0 = build_env(buf, sizeof(buf), g_tp.ucast_key, local_al, src,
		       0x0003U, 0x1235U, 0U, 0x40U, 200U, pt0, sizeof(pt0));
	n1 = build_env(buf + n0, sizeof(buf) - n0, g_tp.ucast_key, local_al, src,
		       0x0003U, 0x1235U, 1U, 0xC0U, 201U, pt1, sizeof(pt1));
	assert(tp_try_decrypt_cmdu(&host, src, 0x0003U, 0x1235U, 0xC0U,
				   buf, n0 + n1, plain, sizeof(plain),
				   &plen, &pn, &mcast));
	assert(plen == 16U && pn == 201U && !mcast);

	/* 3. Valid single-fragment + EOM + 4B Ethernet zero padding */
	n0 = build_env(buf, sizeof(buf), g_tp.ucast_key, local_al, src,
		       0x0003U, 0x1236U, 0U, 0x80U, 210U, pt0, sizeof(pt0));
	memset(buf + n0, 0, 7U);
	assert(tp_try_decrypt_cmdu(&host, src, 0x0003U, 0x1236U, 0x80U,
				   buf, n0 + 7U, plain, sizeof(plain),
				   &plen, &pn, &mcast));
	assert(plen == 8U && pn == 210U);

	/* 4. Tampered second fragment tag must reject */
	n0 = build_env(buf, sizeof(buf), g_tp.ucast_key, local_al, src,
		       0x0003U, 0x1237U, 0U, 0x00U, 220U, pt0, sizeof(pt0));
	n1 = build_env(buf + n0, sizeof(buf) - n0, g_tp.ucast_key, local_al, src,
		       0x0003U, 0x1237U, 1U, 0x80U, 221U, pt1, sizeof(pt1));
	buf[n0 + n1 - 1U] ^= 0xFFU;
	assert(!tp_try_decrypt_cmdu(&host, src, 0x0003U, 0x1237U, 0x80U,
				    buf, n0 + n1, plain, sizeof(plain),
				    &plen, &pn, &mcast));

	/* 5. Corrupted second fragment outer 0x59 header must reject */
	n0 = build_env(buf, sizeof(buf), g_tp.ucast_key, local_al, src,
		       0x0003U, 0x1238U, 0U, 0x00U, 230U, pt0, sizeof(pt0));
	n1 = build_env(buf + n0, sizeof(buf) - n0, g_tp.ucast_key, local_al, src,
		       0x0003U, 0x1238U, 1U, 0x80U, 231U, pt1, sizeof(pt1));
	buf[n0 + 6U] = 0x5AU;
	assert(!tp_try_decrypt_cmdu(&host, src, 0x0003U, 0x1238U, 0x80U,
				    buf, n0 + n1, plain, sizeof(plain),
				    &plen, &pn, &mcast));

	/* 6. Corrupted trailing bytes after EOM must reject */
	n0 = build_env(buf, sizeof(buf), g_tp.ucast_key, local_al, src,
		       0x0003U, 0x1239U, 0U, 0x80U, 240U, pt0, sizeof(pt0));
	buf[n0] = 0U;
	buf[n0 + 1U] = 0U;
	buf[n0 + 2U] = 0U;
	buf[n0 + 3U] = 0x0BU;
	assert(!tp_try_decrypt_cmdu(&host, src, 0x0003U, 0x1239U, 0x80U,
				    buf, n0 + 4U, plain, sizeof(plain),
				    &plen, &pn, &mcast));

	/* 7. Mixed unicast + multicast keys across fragments must reject */
	n0 = build_env(buf, sizeof(buf), g_tp.ucast_key, local_al, src,
		       0x0003U, 0x123AU, 0U, 0x00U, 250U, pt0, sizeof(pt0));
	n1 = build_env(buf + n0, sizeof(buf) - n0, g_tp.mcast_key, ZMESH_1905_MCAST_MAC, src,
		       0x0003U, 0x123AU, 1U, 0x80U, 500U, pt1, sizeof(pt1));
	assert(!tp_try_decrypt_cmdu(&host, src, 0x0003U, 0x123AU, 0x80U,
				    buf, n0 + n1, plain, sizeof(plain),
				    &plen, &pn, &mcast));

	/* 8. Trailing unauthenticated plaintext TLV after envelope must reject */
	n0 = build_env(buf, sizeof(buf), g_tp.ucast_key, local_al, src,
		       0x0003U, 0x123BU, 0U, 0x80U, 260U, pt0, sizeof(pt0));
	memcpy(buf + n0, pt1, sizeof(pt1));
	assert(!tp_try_decrypt_cmdu(&host, src, 0x0003U, 0x123BU, 0x80U,
				    buf, n0 + sizeof(pt1), plain, sizeof(plain),
				    &plen, &pn, &mcast));

	/* 9. Overlapping aad_len (t58_off < 3 + l59) must reject */
	n0 = build_env(buf, sizeof(buf), g_tp.ucast_key, local_al, src,
		       0x0003U, 0x123CU, 0U, 0x80U, 270U, pt0, sizeof(pt0));
	tp_wr_be16(buf + 10U, 22U + 6U); /* t58_off = 6 < 15 */
	assert(!tp_try_decrypt_cmdu(&host, src, 0x0003U, 0x123CU, 0x80U,
				    buf, n0, plain, sizeof(plain),
				    &plen, &pn, &mcast));

	/* 10. plain_cap overflow on second fragment must reject */
	n0 = build_env(buf, sizeof(buf), g_tp.ucast_key, local_al, src,
		       0x0003U, 0x123DU, 0U, 0x00U, 280U, pt0, sizeof(pt0));
	n1 = build_env(buf + n0, sizeof(buf) - n0, g_tp.ucast_key, local_al, src,
		       0x0003U, 0x123DU, 1U, 0x80U, 281U, pt1, sizeof(pt1));
	assert(!tp_try_decrypt_cmdu(&host, src, 0x0003U, 0x123DU, 0x80U,
				    buf, n0 + n1, plain, 12U,
				    &plen, &pn, &mcast));
}

static void test_mapd_pruning(void)
{
	struct mock_host_ctx mctx;
	struct zmesh_mod_host_api host;
	struct tp_peer_ctx peer;
	struct tp_jval root;
	const char *j_no_keys = "{\"mapd\":{\"status\":\"ok\"}}";
	const char *j_empty = "{\"mapd\":{\"wlan_sta_list_2g\":[]}}";
	const char *j_one = "{\"mapd\":{\"wlan_sta_list_5g\":[{\"mac\":\"02:11:22:33:44:66\",\"rssi\":\"-55\"}]}}";

	memset(&mctx, 0, sizeof(mctx));
	memset(&host, 0, sizeof(host));
	memset(&peer, 0, sizeof(peer));
	host.host_ctx = &mctx;
	host.now_ms = 100000ULL;
	host.report_client = mock_report_client;
	host.prune_node_clients = mock_prune_clients;
	peer.al_mac[0] = 0x02U;
	peer.al_mac[5] = 0xAAU;

	/* 1. JSON without wlan_sta_list_* keys is ignored completely */
	assert(parse_json(j_no_keys, &root));
	tp_parse_mapd_json(&host, &peer, &root);
	assert(!peer.has_mapd_seen && mctx.prune_calls == 0U && mctx.report_calls == 0U);

	/* 2. Empty wlan_sta_list_* before any STA seen does NOT mark seen or prune */
	assert(parse_json(j_empty, &root));
	tp_parse_mapd_json(&host, &peer, &root);
	assert(!peer.has_mapd_seen && mctx.prune_calls == 0U);

	/* 3. Non-empty list sets has_mapd_seen and prunes with 45s grace cutoff */
	assert(parse_json(j_one, &root));
	tp_parse_mapd_json(&host, &peer, &root);
	assert(peer.has_mapd_seen && peer.last_mapd_ms == 100000ULL);
	assert(mctx.report_calls == 1U && mctx.prune_calls == 1U);
	assert(mctx.last_prune_mask == ZMESH_CLI_SRC_OEM_WIFI);
	assert(mctx.last_prune_cutoff == 55000ULL);

	/* 4. Early boot (now_ms <= 45000) clamps cutoff to 0 without underflow */
	host.now_ms = 20000ULL;
	assert(parse_json(j_empty, &root));
	tp_parse_mapd_json(&host, &peer, &root);
	assert(mctx.prune_calls == 2U && mctx.last_prune_cutoff == 0ULL);
}

int main(void)
{
	test_multifrag_decrypt();
	test_mapd_pruning();
	printf("[PASS] TP-Link TPDS multi-fragment decrypt & mapd pruning tests passed!\n");
	return 0;
}
