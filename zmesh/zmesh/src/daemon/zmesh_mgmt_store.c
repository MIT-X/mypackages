/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zmesh_mgmt_store.c — Heap Double-Buffered 4-Layer Enterprise AC Store,
 *                      Orthogonal MDID Derivation, Uplink VLAN Lockout Guard,
 *                      and Seamless v1->v3 Legacy JSON Fallback (FG-AC-04/05/08/16).
 *
 * Strictly POSIX C11, zero external libraries, zero floating-point types,
 * all large allocations on heap keeping AArch64 stack frames <= 640 B.
 */
#include "zmesh_mgmt.h"
#include "zmesh_crypto.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

const char *zmesh_sync_state_name(zmesh_sync_state_t st)
{
	switch (st) {
	case ZMESH_SYNC_IDLE:     return "idle";
	case ZMESH_SYNC_PENDING:  return "pending";
	case ZMESH_SYNC_INFLIGHT: return "inflight";
	case ZMESH_SYNC_APPLIED:  return "applied";
	case ZMESH_SYNC_CLAMPED:  return "clamped";
	case ZMESH_SYNC_DEGRADED: return "degraded";
	case ZMESH_SYNC_REJECTED: return "rejected";
	default:                  return "unknown";
	}
}

const char *zmesh_dom_name(zmesh_reconcile_dom_t dom)
{
	switch (dom) {
	case ZMESH_DOM_VAP_PLAN:  return "vap_plan";
	case ZMESH_DOM_RADIO_CFG: return "radio_cfg";
	case ZMESH_DOM_PORT_VLAN: return "port_vlan";
	case ZMESH_DOM_QOS_LIMIT: return "qos_limit";
	case ZMESH_DOM_MAC_ACL:   return "mac_acl";
	case ZMESH_DOM_FT_11R:    return "ft_11r";
	default:                  return "unknown";
	}
}

struct zmesh_mgmt_ctx *zmesh_mgmt_create(void)
{
	return calloc(1U, sizeof(struct zmesh_mgmt_ctx));
}

static void wipe_and_free_store(struct zmesh_ac_store *st)
{
	if (!st)
		return;
	zmesh_wipe_secret(st, sizeof(*st));
	free(st);
}

void zmesh_mgmt_destroy(struct zmesh_mgmt_ctx *ctx)
{
	if (!ctx)
		return;
	wipe_and_free_store(ctx->active);
	ctx->active = NULL;
	zmesh_wipe_secret(ctx, sizeof(*ctx));
	free(ctx);
}

uint8_t zmesh_ac_parse_akm_str(const char *enc)
{
	if (!enc || !enc[0])
		return ZMESH_AKM_PSK2_SAE;
	if (strcasecmp(enc, "none") == 0 || strcasecmp(enc, "open") == 0)
		return ZMESH_AKM_OPEN;
	if (strcasecmp(enc, "owe") == 0)
		return ZMESH_AKM_OWE;
	if (strcasecmp(enc, "sae") == 0 || strcasecmp(enc, "wpa3") == 0)
		return ZMESH_AKM_SAE;
	if (strcasecmp(enc, "sae-mixed") == 0 || strcasecmp(enc, "psk2+sae") == 0)
		return ZMESH_AKM_PSK2_SAE;
	if (strcasecmp(enc, "psk2") == 0 || strncasecmp(enc, "psk2+", 5U) == 0 ||
	    strncasecmp(enc, "psk-mixed", 9U) == 0)
		return ZMESH_AKM_PSK2;
	return ZMESH_AKM_PSK2_SAE;
}

uint8_t zmesh_ac_parse_bands_str(const char *bands)
{
	uint8_t mask = 0U;
	const char *p = bands;

	if (!bands || !bands[0])
		return ZMESH_BAND_MASK_2G | ZMESH_BAND_MASK_5G | ZMESH_BAND_MASK_5GH;

	if (strcasecmp(bands, "all") == 0 || strcasecmp(bands, "both") == 0)
		return ZMESH_BAND_MASK_2G | ZMESH_BAND_MASK_5G | ZMESH_BAND_MASK_5GH;

	while (*p) {
		char tok[12];
		size_t n = 0U;
		while (*p && (isspace((unsigned char)*p) || *p == ',' || *p == ';'))
			p++;
		while (*p && !isspace((unsigned char)*p) && *p != ',' && *p != ';') {
			if (n + 1U < sizeof(tok))
				tok[n++] = (char)tolower((unsigned char)*p);
			p++;
		}
		tok[n] = '\0';
		if (strcmp(tok, "2g") == 0 || strcmp(tok, "2.4g") == 0)
			mask |= ZMESH_BAND_MASK_2G;
		else if (strcmp(tok, "5g") == 0)
			mask |= ZMESH_BAND_MASK_5G;
		else if (strcmp(tok, "5gh") == 0 || strcmp(tok, "5g2") == 0)
			mask |= ZMESH_BAND_MASK_5GH;
		else if (strcmp(tok, "6g") == 0)
			mask |= ZMESH_BAND_MASK_6G;
		else if (strcmp(tok, "both") == 0)
			mask |= (ZMESH_BAND_MASK_2G | ZMESH_BAND_MASK_5G | ZMESH_BAND_MASK_5GH);
	}
	return mask ? mask : (ZMESH_BAND_MASK_2G | ZMESH_BAND_MASK_5G);
}

static uint16_t parse_mdid_hex(const char *s)
{
	unsigned int v = 0U;
	size_t i;

	if (!s || strlen(s) != 4U)
		return 0x5A4DU;
	for (i = 0U; i < 4U; ++i) {
		unsigned char c = (unsigned char)s[i];
		v <<= 4;
		if (c >= '0' && c <= '9')
			v |= (unsigned int)(c - '0');
		else if (c >= 'a' && c <= 'f')
			v |= (unsigned int)(10 + c - 'a');
		else if (c >= 'A' && c <= 'F')
			v |= (unsigned int)(10 + c - 'A');
		else
			return 0x5A4DU;
	}
	return v ? (uint16_t)v : 0x5A4DU;
}

/* FG-AC-04: Orthogonal per-(profile_id, vlan_id) 16-bit Mobility Domain ID */
uint16_t zmesh_ac_derive_profile_mdid(uint16_t base_mdid, const char *profile_id,
				      uint16_t vlan_id, bool is_primary)
{
	uint8_t digest[ZMESH_HASH256_BYTES];
	char seed[72];
	uint16_t mix;

	if (base_mdid == 0U)
		base_mdid = 0x5A4DU;
	if (is_primary && vlan_id == 0U)
		return base_mdid;

	(void)snprintf(seed, sizeof(seed), "ZMESH-AC-MDID-v3:%s:%u",
		       profile_id ? profile_id : "", (unsigned)vlan_id);
	zmesh_hash256_oneshot(seed, strlen(seed), digest);
	mix = (uint16_t)(((uint16_t)digest[0] << 8) | (uint16_t)digest[1]);
	mix = (uint16_t)((base_mdid ^ mix) | 0x0001U);
	if (mix == base_mdid)
		mix = (uint16_t)((mix ^ 0x8000U) | 0x0001U);
	return mix;
}

bool zmesh_ac_derive_profile_kh_key(const struct zmesh_wlan_profile *prof,
				    char out_hex33[33])
{
	static const char hex[] = "0123456789abcdef";
	uint8_t tag[ZMESH_HASH256_BYTES];
	char msg[96];
	size_t i, plen;

	if (!prof || !out_hex33)
		return false;
	out_hex33[0] = '\0';
	plen = strlen(prof->passphrase);
	if (plen == 0U || !prof->ssid[0] || (prof->akm_mask & ZMESH_AKM_OPEN) != 0U)
		return false;

	/*
	 * Primary untagged profile (vlan_id == 0) uses v1 label for 100% wire parity
	 * with M5-R1 & zmesh-agent 0x0B FT_CONFIG; VLAN-separated profiles bind vlan_id.
	 */
	if (prof->vlan_id == 0U) {
		(void)snprintf(msg, sizeof(msg), "ZMESH-FT-KH-v1:%04x:%s",
			       (unsigned)(prof->derived_mdid ? prof->derived_mdid : 0x5A4DU),
			       prof->ssid);
	} else {
		(void)snprintf(msg, sizeof(msg), "ZMESH-FT-KH-v3:%04x:%u:%s",
			       (unsigned)(prof->derived_mdid ? prof->derived_mdid : 0x5A4DU),
			       (unsigned)prof->vlan_id, prof->ssid);
	}
	zmesh_mac256_oneshot(prof->passphrase, plen, msg, strlen(msg), tag);
	for (i = 0U; i < 16U; ++i) {
		out_hex33[i * 2U]     = hex[(tag[i] >> 4) & 0x0FU];
		out_hex33[i * 2U + 1] = hex[tag[i] & 0x0FU];
	}
	out_hex33[32] = '\0';
	zmesh_wipe_secret(tag, sizeof(tag));
	return true;
}

static bool is_valid_ifname_tok(const char *s)
{
	size_t i;

	if (!s || !s[0])
		return false;
	for (i = 0U; s[i]; ++i) {
		unsigned char c = (unsigned char)s[i];
		if (i >= 15U)
			return false;
		if (!(isalnum(c) || c == '_' || c == '-' || c == '.'))
			return false;
	}
	return true;
}

static bool parse_vid_tok(const char *s, uint16_t *vid_out)
{
	unsigned long v = 0UL;
	char *endp = NULL;

	if (!s || !isdigit((unsigned char)s[0]))
		return false;
	v = strtoul(s, &endp, 10);
	if (!endp || *endp != '\0' || v < 1UL || v > 4094UL)
		return false;
	*vid_out = (uint16_t)v;
	return true;
}

/*
 * Parse switch port VLAN specification string:
 *   "<port>:default"
 *   "<port>:untagged:<pvid>"  (or "<port>:access:<pvid>")
 *   "<port>:trunk:<pvid>,<tagged_vid1>[,<tagged_vid2>...]"
 */
zmesh_err_t zmesh_ac_parse_port_vlan_spec(const char *spec,
					  struct zmesh_port_vlan_cfg *out)
{
	char buf[80];
	char *c1, *c2, *tok, *saveptr = NULL;
	uint16_t pvid = 0U;

	if (!spec || !out)
		return ZMESH_ERR_INVAL;
	memset(out, 0, sizeof(*out));
	if (strlen(spec) >= sizeof(buf))
		return ZMESH_ERR_INVAL;
	(void)snprintf(buf, sizeof(buf), "%s", spec);

	c1 = strchr(buf, ':');
	if (!c1)
		return ZMESH_ERR_INVAL;
	*c1++ = '\0';
	if (!is_valid_ifname_tok(buf))
		return ZMESH_ERR_INVAL;
	(void)snprintf(out->port_name, sizeof(out->port_name), "%.15s", buf);

	if (strcasecmp(c1, "default") == 0) {
		out->mode = ZMESH_PVLAN_MODE_DEFAULT;
		return ZMESH_OK;
	}

	c2 = strchr(c1, ':');
	if (!c2)
		return ZMESH_ERR_INVAL;
	*c2++ = '\0';

	if (strcasecmp(c1, "untagged") == 0 || strcasecmp(c1, "access") == 0) {
		if (!parse_vid_tok(c2, &pvid))
			return ZMESH_ERR_INVAL;
		out->mode = ZMESH_PVLAN_MODE_ACCESS;
		out->pvid = pvid;
		return ZMESH_OK;
	}

	if (strcasecmp(c1, "trunk") == 0) {
		bool first = true;
		out->mode = ZMESH_PVLAN_MODE_TRUNK;
		for (tok = strtok_r(c2, ",", &saveptr); tok != NULL;
		     tok = strtok_r(NULL, ",", &saveptr)) {
			uint16_t v = 0U;
			uint8_t k;
			bool dup = false;
			if (!parse_vid_tok(tok, &v))
				return ZMESH_ERR_INVAL;
			if (first) {
				out->pvid = v;
				first = false;
				continue;
			}
			if (v == out->pvid)
				continue;
			for (k = 0U; k < out->tagged_count; ++k) {
				if (out->tagged_vids[k] == v)
					dup = true;
			}
			if (dup)
				continue;
			if (out->tagged_count >= ZMESH_AC_MAX_TRUNK_VIDS)
				return ZMESH_ERR_NOSPC;
			out->tagged_vids[out->tagged_count++] = v;
		}
		return first ? ZMESH_ERR_INVAL : ZMESH_OK;
	}

	return ZMESH_ERR_INVAL;
}

/* FG-AC-05: Double uplink anti-lockout guard (Controller-side check) */
zmesh_err_t zmesh_ac_validate_node_port_vlans(const struct zmesh_node_ir *nd,
					      uint16_t mgmt_vid,
					      const struct zmesh_port_vlan_cfg *cfgs,
					      uint8_t cfg_cnt,
					      char *err_buf, size_t err_sz)
{
	uint8_t i, p;
	uint16_t eff_mgmt = mgmt_vid ? mgmt_vid : 1U;

	if (err_buf && err_sz > 0U)
		err_buf[0] = '\0';
	if (!cfgs && cfg_cnt > 0U)
		return ZMESH_ERR_INVAL;

	for (i = 0U; i < cfg_cnt; ++i) {
		const struct zmesh_port_vlan_cfg *c = &cfgs[i];
		bool target_is_uplink = false;
		uint8_t t;

		if (c->mode == ZMESH_PVLAN_MODE_DEFAULT)
			continue;
		if (!is_valid_ifname_tok(c->port_name) ||
		    c->pvid == 0U || c->pvid > 4094U) {
			if (err_buf && err_sz > 0U)
				(void)snprintf(err_buf, err_sz, "port %s: invalid pvid %u",
					       c->port_name, (unsigned)c->pvid);
			return ZMESH_ERR_INVAL;
		}
		for (t = 0U; t < c->tagged_count; ++t) {
			if (c->tagged_vids[t] < 2U || c->tagged_vids[t] > 4094U) {
				if (err_buf && err_sz > 0U)
					(void)snprintf(err_buf, err_sz,
						       "port %s: invalid tagged vid %u",
						       c->port_name, (unsigned)c->tagged_vids[t]);
				return ZMESH_ERR_INVAL;
			}
		}

		if (nd) {
			if (nd->backhaul_port[0] &&
			    strcasecmp(nd->backhaul_port, c->port_name) == 0)
				target_is_uplink = true;
			for (p = 0U; p < nd->port_count && p < ZMESH_MAX_PORTS; ++p) {
				if ((strcasecmp(nd->ports[p].ifname, c->port_name) == 0 ||
				     strcasecmp(nd->ports[p].label, c->port_name) == 0) &&
				    (nd->ports[p].is_uplink ||
				     strcasecmp(nd->ports[p].role, "uplink") == 0)) {
					target_is_uplink = true;
					break;
				}
			}
		}

		if (target_is_uplink && c->pvid != eff_mgmt) {
			if (err_buf && err_sz > 0U) {
				(void)snprintf(err_buf, err_sz,
					       "refused: uplink port %s must keep native management PVID %u",
					       c->port_name, (unsigned)eff_mgmt);
			}
			return ZMESH_ERR_INVAL;
		}
	}
	return ZMESH_OK;
}

static bool valid_wpa_secret(uint8_t akm_mask, const char *psk)
{
	size_t n, i;

	if ((akm_mask & (ZMESH_AKM_OPEN | ZMESH_AKM_OWE)) != 0U)
		return true;
	if (!psk)
		return false;
	n = strlen(psk);
	if (n >= 8U && n <= 63U) {
		for (i = 0U; i < n; ++i) {
			unsigned char c = (unsigned char)psk[i];
			if (c < 0x20U || c > 0x7EU)
				return false;
		}
		return true;
	}
	if (n == 64U && (akm_mask & ZMESH_AKM_SAE) == 0U) {
		for (i = 0U; i < 64U; ++i) {
			if (!isxdigit((unsigned char)psk[i]))
				return false;
		}
		return true;
	}
	return false;
}

static uint8_t parse_11r_mode(struct zmesh_jspan obj, const char *key)
{
	char sbuf[16];
	bool bval = false;

	if (zmesh_json_get_str(obj, key, sbuf, sizeof(sbuf))) {
		if (strcasecmp(sbuf, "auto") == 0)
			return ZMESH_11R_AUTO;
		if (strcmp(sbuf, "1") == 0 || strcasecmp(sbuf, "on") == 0 ||
		    strcasecmp(sbuf, "true") == 0)
			return ZMESH_11R_ON;
		return ZMESH_11R_OFF;
	}
	if (zmesh_json_get_bool(obj, key, &bval))
		return bval ? ZMESH_11R_ON : ZMESH_11R_OFF;
	return ZMESH_11R_AUTO;
}

static void enforce_orthogonal_mdids(struct zmesh_ac_store *st)
{
	uint8_t i, j;
	bool primary_seen = false;

	for (i = 0U; i < st->profile_count; ++i) {
		struct zmesh_wlan_profile *p = &st->profiles[i];
		bool is_prim = (!primary_seen && p->vlan_id == 0U &&
				p->bss_kind == ZMESH_HOST_BSS_PRIMARY);
		uint16_t cand;

		if (is_prim)
			primary_seen = true;
		cand = zmesh_ac_derive_profile_mdid(st->base_mdid, p->id, p->vlan_id, is_prim);
		/* Guarantee strict pairwise uniqueness across all profiles in store */
		for (j = 0U; j < i; ++j) {
			if (st->profiles[j].derived_mdid == cand) {
				cand = (uint16_t)((cand + 0x0102U) | 0x0001U);
				j = (uint8_t)-1; /* re-scan from 0 */
			}
		}
		p->derived_mdid = cand;
	}
}

static zmesh_err_t parse_v3_profiles(struct zmesh_ac_store *st,
				     struct zmesh_jspan prof_arr,
				     char *err, size_t err_sz)
{
	struct zmesh_jarr_iter it;
	struct zmesh_jspan elem;

	if (!zmesh_json_arr_init(prof_arr, &it)) {
		(void)snprintf(err, err_sz, "invalid profiles array");
		return ZMESH_ERR_PARSE;
	}
	while (zmesh_json_arr_next(&it, &elem)) {
		struct zmesh_wlan_profile *p;
		char tmp[32];
		uint32_t uval = 0U;
		size_t slen;

		if (st->profile_count >= ZMESH_AC_MAX_PROFILES)
			break;
		p = &st->profiles[st->profile_count];
		memset(p, 0, sizeof(*p));

		if (!zmesh_json_get_str(elem, "id", p->id, sizeof(p->id)) || !p->id[0])
			(void)snprintf(p->id, sizeof(p->id), "prof_%u",
				       (unsigned)(st->profile_count + 1U));
		p->enabled = true;
		(void)zmesh_json_get_bool(elem, "enabled", &p->enabled);
		(void)zmesh_json_get_str(elem, "ssid", p->ssid, sizeof(p->ssid));
		(void)zmesh_json_get_str(elem, "passphrase", p->passphrase, sizeof(p->passphrase));
		if (zmesh_json_get_str(elem, "encryption", tmp, sizeof(tmp)))
			p->akm_mask = zmesh_ac_parse_akm_str(tmp);
		else
			p->akm_mask = p->passphrase[0] ? ZMESH_AKM_PSK2_SAE : ZMESH_AKM_OPEN;

		if (zmesh_json_get_u32(elem, "vlan_id", &uval)) {
			if (uval == 1U && st->mgmt_vlan == 1U)
				uval = 0U;
			if (uval != 0U && (uval < 2U || uval > 4094U)) {
				(void)snprintf(err, err_sz, "profile %s: invalid vlan_id %u",
					       p->id, (unsigned)uval);
				return ZMESH_ERR_INVAL;
			}
			p->vlan_id = (uint16_t)uval;
		}
		if (zmesh_json_get_str(elem, "bands", tmp, sizeof(tmp)))
			p->band_mask = zmesh_ac_parse_bands_str(tmp);
		else
			p->band_mask = ZMESH_BAND_MASK_2G | ZMESH_BAND_MASK_5G | ZMESH_BAND_MASK_5GH;

		(void)zmesh_json_get_bool(elem, "hidden", &p->hidden);
		(void)zmesh_json_get_bool(elem, "l2_isolate", &p->l2_isolate);
		p->roam_11k = true;
		p->roam_11v = true;
		(void)zmesh_json_get_bool(elem, "roam_11k", &p->roam_11k);
		(void)zmesh_json_get_bool(elem, "roam_11v", &p->roam_11v);
		p->roam_11r_mode = parse_11r_mode(elem, "roam_11r");
		if (zmesh_json_get_u32(elem, "up_limit_kbps", &uval))
			p->up_limit_kbps = uval;
		if (zmesh_json_get_u32(elem, "down_limit_kbps", &uval))
			p->down_limit_kbps = uval;
		(void)zmesh_json_get_bool(elem, "auto_subnet", &p->auto_subnet);
		(void)zmesh_json_get_str(elem, "subnet_cidr", p->subnet_cidr, sizeof(p->subnet_cidr));
		(void)zmesh_json_get_bool(elem, "legacy_l2_ok", &p->legacy_l2_ok);

		if (zmesh_json_get_str(elem, "kind", tmp, sizeof(tmp))) {
			if (strcasecmp(tmp, "guest") == 0)
				p->bss_kind = ZMESH_HOST_BSS_GUEST;
			else if (strcasecmp(tmp, "iot") == 0)
				p->bss_kind = ZMESH_HOST_BSS_IOT;
		}

		slen = strlen(p->ssid);
		if (p->enabled) {
			if (slen == 0U || slen > 32U) {
				(void)snprintf(err, err_sz, "profile %s: invalid SSID length", p->id);
				return ZMESH_ERR_INVAL;
			}
			/* Factory unconfigured placeholder: keep disabled rather than failing boot */
			if (strcmp(p->ssid, "ZMesh") == 0 && p->passphrase[0] == '\0' &&
			    (p->akm_mask & ZMESH_AKM_OPEN) == 0U) {
				p->enabled = false;
			} else if (!valid_wpa_secret(p->akm_mask, p->passphrase)) {
				(void)snprintf(err, err_sz, "profile %s: invalid WPA passphrase", p->id);
				return ZMESH_ERR_INVAL;
			}
		}
		st->profile_count++;
	}
	enforce_orthogonal_mdids(st);
	return ZMESH_OK;
}

static int find_profile_idx(const struct zmesh_ac_store *st, const char *id)
{
	uint8_t i;

	if (!st || !id || !id[0])
		return -1;
	for (i = 0U; i < st->profile_count; ++i) {
		if (strcmp(st->profiles[i].id, id) == 0)
			return (int)i;
	}
	return -1;
}

static zmesh_err_t parse_v3_groups(struct zmesh_ac_store *st,
				   struct zmesh_jspan grp_arr,
				   char *err, size_t err_sz)
{
	struct zmesh_jarr_iter it;
	struct zmesh_jspan elem;

	if (!zmesh_json_arr_init(grp_arr, &it)) {
		(void)snprintf(err, err_sz, "invalid groups array");
		return ZMESH_ERR_PARSE;
	}
	while (zmesh_json_arr_next(&it, &elem)) {
		struct zmesh_ap_group *g;
		struct zmesh_jspan parr;
		uint32_t uval = 0U;

		if (st->group_count >= ZMESH_AC_MAX_GROUPS)
			break;
		g = &st->groups[st->group_count];
		memset(g, 0, sizeof(*g));

		if (!zmesh_json_get_str(elem, "id", g->id, sizeof(g->id)) || !g->id[0])
			(void)snprintf(g->id, sizeof(g->id), "grp_%u",
				       (unsigned)(st->group_count + 1U));
		if (!zmesh_json_get_str(elem, "name", g->name, sizeof(g->name)) || !g->name[0])
			memcpy(g->name, g->id, sizeof(g->id));

		g->balance_enable = false;
		g->soft_max_sta = 32U;
		g->chan_util_limit = 75U;
		(void)zmesh_json_get_bool(elem, "balance_enable", &g->balance_enable);
		if (zmesh_json_get_u32(elem, "soft_max_sta", &uval) && uval >= 4U && uval <= 256U)
			g->soft_max_sta = (uint16_t)uval;
		if (zmesh_json_get_u32(elem, "chan_util_limit", &uval) && uval >= 20U && uval <= 99U)
			g->chan_util_limit = (uint8_t)uval;

		if (zmesh_json_obj_find(elem, "profiles", &parr)) {
			struct zmesh_jarr_iter pit;
			struct zmesh_jspan pe;
			if (!zmesh_json_arr_init(parr, &pit)) {
				(void)snprintf(err, err_sz, "group %s: bad profiles list", g->id);
				return ZMESH_ERR_PARSE;
			}
			while (zmesh_json_arr_next(&pit, &pe)) {
				char pid[24];
				int idx;
				uint8_t k;
				bool dup = false;
				if (!zmesh_json_span_str(pe, pid, sizeof(pid)))
					continue;
				idx = find_profile_idx(st, pid);
				if (idx < 0) {
					(void)snprintf(err, err_sz,
						       "group %s references unknown profile %s",
						       g->id, pid);
					return ZMESH_ERR_NOENT;
				}
				for (k = 0U; k < g->profile_count; ++k) {
					if (g->profile_indices[k] == (uint8_t)idx)
						dup = true;
				}
				if (!dup && g->profile_count < ZMESH_AC_MAX_PROFILES)
					g->profile_indices[g->profile_count++] = (uint8_t)idx;
			}
		}
		st->group_count++;
	}
	return ZMESH_OK;
}

static void ensure_default_group(struct zmesh_ac_store *st)
{
	struct zmesh_ap_group *g;
	uint8_t i;

	if (st->group_count > 0U)
		return;
	g = &st->groups[0];
	memset(g, 0, sizeof(*g));
	(void)snprintf(g->id, sizeof(g->id), "%s",
		       st->default_group[0] ? st->default_group : "default");
	(void)snprintf(g->name, sizeof(g->name), "Default Campus Group");
	g->soft_max_sta = 32U;
	g->chan_util_limit = 75U;
	for (i = 0U; i < st->profile_count && i < ZMESH_AC_MAX_PROFILES; ++i)
		g->profile_indices[g->profile_count++] = i;
	st->group_count = 1U;
}

static void parse_one_radio_override(struct zmesh_jspan robj, struct zmesh_node_desired *nd)
{
	char bstr[12], pstr[16];
	struct zmesh_radio_cfg_ir rc;
	uint32_t uval = 0U;
	bool bval = false;
	uint8_t k;

	if (!nd || nd->rcfg_count >= ZMESH_MAX_RADIO_CFG)
		return;
	if (!zmesh_json_get_str(robj, "band", bstr, sizeof(bstr)))
		return;
	memset(&rc, 0, sizeof(rc));
	if (strcasecmp(bstr, "2g") == 0) {
		rc.band = 0U;
	} else if (strcasecmp(bstr, "5g") == 0) {
		rc.band = 1U;
	} else if (strcasecmp(bstr, "5gh") == 0) {
		rc.band = 1U;
		rc.subband = 1U;
	} else if (strcasecmp(bstr, "6g") == 0) {
		rc.band = 2U;
	} else {
		return;
	}

	if (zmesh_json_get_u32(robj, "channel", &uval) && uval > 0U && uval <= 233U) {
		rc.channel = (uint8_t)uval;
		rc.set |= ZMESH_SET_CHANNEL;
	}
	if (zmesh_json_get_str(robj, "htmode", rc.htmode, sizeof(rc.htmode)) &&
	    rc.htmode[0] && strcasecmp(rc.htmode, "auto") != 0)
		rc.set |= ZMESH_SET_HTMODE;
	else
		rc.htmode[0] = '\0';

	if (zmesh_json_get_u32(robj, "txpower", &uval) && uval >= 1U && uval <= 30U) {
		rc.txpower_dbm = (int8_t)uval;
		rc.set |= ZMESH_SET_TXPOWER;
	}
	if (zmesh_json_get_str(robj, "power_level", pstr, sizeof(pstr))) {
		if (strcasecmp(pstr, "high") == 0) {
			rc.power_level = 1U;
			rc.set |= ZMESH_SET_POWER_LEVEL;
		} else if (strcasecmp(pstr, "middle") == 0) {
			rc.power_level = 2U;
			rc.set |= ZMESH_SET_POWER_LEVEL;
		} else if (strcasecmp(pstr, "low") == 0) {
			rc.power_level = 3U;
			rc.set |= ZMESH_SET_POWER_LEVEL;
		}
	}
	if (zmesh_json_get_bool(robj, "disabled", &bval) && bval) {
		rc.disabled = true;
		rc.set |= ZMESH_SET_DISABLED;
	}
	if (rc.set == 0U)
		return;

	for (k = 0U; k < nd->rcfg_count; ++k) {
		if (nd->rcfg[k].band == rc.band && nd->rcfg[k].subband == rc.subband) {
			nd->rcfg[k] = rc;
			return;
		}
	}
	nd->rcfg[nd->rcfg_count++] = rc;
}

static struct zmesh_node_desired *find_or_alloc_node_cfg(struct zmesh_ac_store *st,
							 const uint8_t mac[6])
{
	uint8_t i;
	struct zmesh_node_desired *nd;

	for (i = 0U; i < st->node_cfg_count; ++i) {
		if (memcmp(st->node_cfgs[i].al_mac, mac, 6U) == 0)
			return &st->node_cfgs[i];
	}
	if (st->node_cfg_count >= ZMESH_AC_MAX_NODES)
		return NULL;
	nd = &st->node_cfgs[st->node_cfg_count++];
	memset(nd, 0, sizeof(*nd));
	nd->configured = true;
	memcpy(nd->al_mac, mac, 6U);
	(void)snprintf(nd->group_id, sizeof(nd->group_id), "%s",
		       st->default_group[0] ? st->default_group : "default");
	return nd;
}

static zmesh_err_t parse_v3_nodes(struct zmesh_ac_store *st,
				  struct zmesh_jspan nodes_arr,
				  char *err, size_t err_sz)
{
	struct zmesh_jarr_iter it;
	struct zmesh_jspan elem;

	if (!zmesh_json_arr_init(nodes_arr, &it)) {
		(void)snprintf(err, err_sz, "invalid nodes array");
		return ZMESH_ERR_PARSE;
	}
	while (zmesh_json_arr_next(&it, &elem)) {
		char mac_s[24];
		uint8_t mac[6];
		struct zmesh_node_desired *nd;
		struct zmesh_jspan sub;
		uint32_t uval = 0U;

		if (!zmesh_json_get_str(elem, "mac", mac_s, sizeof(mac_s)) &&
		    !zmesh_json_get_str(elem, "al_mac", mac_s, sizeof(mac_s)))
			continue;
		if (!zmesh_parse_mac(mac_s, mac) || zmesh_mac_is_zero(mac)) {
			(void)snprintf(err, err_sz, "invalid ap_node MAC: %s", mac_s);
			return ZMESH_ERR_INVAL;
		}
		nd = find_or_alloc_node_cfg(st, mac);
		if (!nd)
			break;

		(void)zmesh_json_get_str(elem, "alias", nd->alias, sizeof(nd->alias));
		if (zmesh_json_get_str(elem, "group", nd->group_id, sizeof(nd->group_id)) &&
		    nd->group_id[0]) {
			if (!zmesh_mgmt_find_group(st, nd->group_id)) {
				(void)snprintf(err, err_sz, "node %s: unknown group %s",
					       mac_s, nd->group_id);
				return ZMESH_ERR_NOENT;
			}
		}
		if (zmesh_json_get_u32(elem, "up_limit_kbps", &uval))
			nd->up_limit_kbps = uval;
		if (zmesh_json_get_u32(elem, "down_limit_kbps", &uval))
			nd->down_limit_kbps = uval;
		(void)zmesh_json_get_str(elem, "poe_pse_node",
					 nd->poe_pse_target, sizeof(nd->poe_pse_target));
		if (zmesh_json_get_u32(elem, "poe_port", &uval) && uval <= 48U)
			nd->poe_port_idx = (uint8_t)uval;
		(void)zmesh_json_get_bool(elem, "poe_watchdog", &nd->poe_watchdog_en);

		if (zmesh_json_obj_find(elem, "radios", &sub)) {
			struct zmesh_jarr_iter rit;
			struct zmesh_jspan re;
			if (zmesh_json_arr_init(sub, &rit)) {
				while (zmesh_json_arr_next(&rit, &re))
					parse_one_radio_override(re, nd);
			}
		}

		if (zmesh_json_obj_find(elem, "port_vlans", &sub)) {
			struct zmesh_jarr_iter pit;
			struct zmesh_jspan pe;
			if (!zmesh_json_arr_init(sub, &pit)) {
				(void)snprintf(err, err_sz, "node %s: invalid port_vlans", mac_s);
				return ZMESH_ERR_PARSE;
			}
			while (zmesh_json_arr_next(&pit, &pe)) {
				char spec[80];
				struct zmesh_port_vlan_cfg pvc;
				zmesh_err_t rc;
				if (zmesh_json_span_str(pe, spec, sizeof(spec))) {
					rc = zmesh_ac_parse_port_vlan_spec(spec, &pvc);
					if (rc != ZMESH_OK) {
						(void)snprintf(err, err_sz,
							       "node %s: bad port_vlan '%s'", mac_s, spec);
						return rc;
					}
					if (nd->pvlan_count < ZMESH_AC_MAX_PORT_VLANS)
						nd->pvlans[nd->pvlan_count++] = pvc;
					continue;
				}
				/* Also support structured JSON object {"port","mode","pvid","tagged_vids"} */
				memset(&pvc, 0, sizeof(pvc));
				if (!zmesh_json_get_str(pe, "port", pvc.port_name, sizeof(pvc.port_name)) ||
				    !is_valid_ifname_tok(pvc.port_name))
					continue;
				{
					char ms[16] = "access";
					uint32_t pv_u = 1U;
					struct zmesh_jspan tarr;
					(void)zmesh_json_get_str(pe, "mode", ms, sizeof(ms));
					if (strcasecmp(ms, "default") == 0)
						pvc.mode = ZMESH_PVLAN_MODE_DEFAULT;
					else if (strcasecmp(ms, "trunk") == 0)
						pvc.mode = ZMESH_PVLAN_MODE_TRUNK;
					else if (strcasecmp(ms, "access") == 0 || strcasecmp(ms, "untagged") == 0)
						pvc.mode = ZMESH_PVLAN_MODE_ACCESS;
					else
						return ZMESH_ERR_INVAL;
					if (zmesh_json_get_u32(pe, "pvid", &pv_u)) {
						if (pv_u == 0U || pv_u > 4094U)
							return ZMESH_ERR_INVAL;
						pvc.pvid = (uint16_t)pv_u;
					} else {
						pvc.pvid = 1U;
					}
					if (pvc.mode == ZMESH_PVLAN_MODE_TRUNK &&
					    zmesh_json_obj_find(pe, "tagged_vids", &tarr)) {
						struct zmesh_jarr_iter tit;
						struct zmesh_jspan te;
						if (zmesh_json_arr_init(tarr, &tit)) {
							while (zmesh_json_arr_next(&tit, &te)) {
								uint32_t tv = 0U;
								if (!zmesh_json_span_u32(te, &tv) ||
								    tv < 2U || tv > 4094U)
									return ZMESH_ERR_INVAL;
								if (tv == pvc.pvid)
									continue;
								if (pvc.tagged_count < ZMESH_AC_MAX_TRUNK_VIDS)
									pvc.tagged_vids[pvc.tagged_count++] = (uint16_t)tv;
							}
						}
					}
					if (nd->pvlan_count < ZMESH_AC_MAX_PORT_VLANS)
						nd->pvlans[nd->pvlan_count++] = pvc;
				}
			}
		}
	}
	return ZMESH_OK;
}

static void parse_guard_section(struct zmesh_ac_store *st, struct zmesh_jspan gobj)
{
	char mode_s[16];
	struct zmesh_jspan marr;
	uint32_t uval = 0U;

	st->guard.wids_passive_enable = true;
	st->guard.poe_watchdog_max_resets_24h = 3U;

	if (zmesh_json_get_str(gobj, "acl_mode", mode_s, sizeof(mode_s))) {
		if (strcasecmp(mode_s, "allow") == 0)
			st->guard.acl_mode = ZMESH_HOST_ACL_ALLOW;
		else if (strcasecmp(mode_s, "deny") == 0)
			st->guard.acl_mode = ZMESH_HOST_ACL_DENY;
		else
			st->guard.acl_mode = ZMESH_HOST_ACL_OFF;
	}
	(void)zmesh_json_get_bool(gobj, "wids_passive_enable", &st->guard.wids_passive_enable);
	if (zmesh_json_get_u32(gobj, "poe_watchdog_max_resets_24h", &uval) &&
	    uval >= 1U && uval <= 10U)
		st->guard.poe_watchdog_max_resets_24h = (uint8_t)uval;

	if (zmesh_json_obj_find(gobj, "acl_macs", &marr)) {
		struct zmesh_jarr_iter it;
		struct zmesh_jspan me;
		if (zmesh_json_arr_init(marr, &it)) {
			while (zmesh_json_arr_next(&it, &me) &&
			       st->guard.acl_count < ZMESH_HOST_ACL_MAX) {
				char ms[24];
				uint8_t mac[6];
				if (zmesh_json_span_str(me, ms, sizeof(ms)) &&
				    zmesh_parse_mac(ms, mac) && !zmesh_mac_is_zero(mac)) {
					memcpy(st->guard.acl_macs[st->guard.acl_count++], mac, 6U);
				}
			}
		}
	}
	if (st->guard.acl_count == 0U)
		st->guard.acl_mode = ZMESH_HOST_ACL_OFF;
}

/*
 * FG-AC-16: Automatic synthesis of v3 4-layer objects when loading a legacy v1
 * zmeshd.json (without "profiles" array). Guarantees 100% zero regression on
 * unmigrated configs and all existing unit tests.
 */
static zmesh_err_t synthesize_from_legacy_v1(struct zmesh_ac_store *st,
					     struct zmesh_jspan root,
					     char *err, size_t err_sz)
{
	char ssid[33] = "", psk[65] = "", enc[24] = "sae-mixed";
	char ssid5[33] = "", psk5[65] = "", enc5[24] = "";
	char g_ssid[33] = "", g_key[65] = "", i_ssid[33] = "", i_key[65] = "";
	char sfx[16] = "-5G";
	bool smart = true, hidden = false, r11k = true, r11v = true;
	uint8_t r11r;
	struct zmesh_jspan rarr;

	(void)zmesh_json_get_str(root, "ssid", ssid, sizeof(ssid));
	(void)zmesh_json_get_str(root, "passphrase", psk, sizeof(psk));
	(void)zmesh_json_get_str(root, "encryption", enc, sizeof(enc));
	(void)zmesh_json_get_str(root, "ssid_5g", ssid5, sizeof(ssid5));
	(void)zmesh_json_get_str(root, "passphrase_5g", psk5, sizeof(psk5));
	(void)zmesh_json_get_str(root, "encryption_5g", enc5, sizeof(enc5));
	(void)zmesh_json_get_str(root, "essid_suffix", sfx, sizeof(sfx));
	(void)zmesh_json_get_bool(root, "smart_connect", &smart);
	(void)zmesh_json_get_bool(root, "hidden", &hidden);
	(void)zmesh_json_get_bool(root, "roam_11k", &r11k);
	(void)zmesh_json_get_bool(root, "roam_11v", &r11v);
	r11r = parse_11r_mode(root, "roam_11r");

	if (ssid[0]) {
		struct zmesh_wlan_profile *p = &st->profiles[st->profile_count++];
		memset(p, 0, sizeof(*p));
		(void)snprintf(p->id, sizeof(p->id), "corp_main");
		(void)snprintf(p->ssid, sizeof(p->ssid), "%s", ssid);
		(void)snprintf(p->passphrase, sizeof(p->passphrase), "%s", psk);
		p->akm_mask = zmesh_ac_parse_akm_str(enc);
		p->enabled = !(strcmp(ssid, "ZMesh") == 0 && psk[0] == '\0' &&
			       (p->akm_mask & ZMESH_AKM_OPEN) == 0U);
		if (p->enabled && !valid_wpa_secret(p->akm_mask, p->passphrase)) {
			(void)snprintf(err, err_sz, "legacy main WPA passphrase invalid");
			return ZMESH_ERR_INVAL;
		}
		p->band_mask = smart
			? (ZMESH_BAND_MASK_2G | ZMESH_BAND_MASK_5G | ZMESH_BAND_MASK_5GH | ZMESH_BAND_MASK_6G)
			: ZMESH_BAND_MASK_2G;
		p->hidden = hidden;
		p->roam_11k = r11k;
		p->roam_11v = r11v;
		p->roam_11r_mode = r11r;
		p->bss_kind = ZMESH_HOST_BSS_PRIMARY;

		if (!smart && st->profile_count < ZMESH_AC_MAX_PROFILES) {
			struct zmesh_wlan_profile *p5 = &st->profiles[st->profile_count++];
			*p5 = *p;
			(void)snprintf(p5->id, sizeof(p5->id), "corp_5g");
			if (ssid5[0])
				(void)snprintf(p5->ssid, sizeof(p5->ssid), "%s", ssid5);
			else
				(void)snprintf(p5->ssid, sizeof(p5->ssid), "%.24s%.8s", ssid, sfx);
			if (psk5[0])
				(void)snprintf(p5->passphrase, sizeof(p5->passphrase), "%s", psk5);
			if (enc5[0])
				p5->akm_mask = zmesh_ac_parse_akm_str(enc5);
			if ((p5->akm_mask & ZMESH_AKM_OPEN) != 0U)
				p5->passphrase[0] = '\0';
			p5->band_mask = ZMESH_BAND_MASK_5G | ZMESH_BAND_MASK_5GH | ZMESH_BAND_MASK_6G;
		}
	}

	(void)zmesh_json_get_str(root, "guest_ssid", g_ssid, sizeof(g_ssid));
	(void)zmesh_json_get_str(root, "guest_key", g_key, sizeof(g_key));
	if (g_ssid[0] && st->profile_count < ZMESH_AC_MAX_PROFILES) {
		struct zmesh_wlan_profile *gp = &st->profiles[st->profile_count];
		memset(gp, 0, sizeof(*gp));
		(void)snprintf(gp->id, sizeof(gp->id), "guest_net");
		(void)snprintf(gp->ssid, sizeof(gp->ssid), "%s", g_ssid);
		(void)snprintf(gp->passphrase, sizeof(gp->passphrase), "%s", g_key);
		gp->akm_mask = g_key[0] ? ZMESH_AKM_PSK2 : ZMESH_AKM_OPEN;
		if (valid_wpa_secret(gp->akm_mask, gp->passphrase)) {
			gp->enabled = true;
			gp->vlan_id = 0U; /* legacy local guest unless migrated to explicit VID */
			gp->band_mask = ZMESH_BAND_MASK_2G | ZMESH_BAND_MASK_5G;
			gp->l2_isolate = true;
			gp->roam_11k = r11k;
			gp->roam_11v = r11v;
			gp->roam_11r_mode = ZMESH_11R_OFF;
			gp->bss_kind = ZMESH_HOST_BSS_GUEST;
			st->profile_count++;
		}
	}

	(void)zmesh_json_get_str(root, "iot_ssid", i_ssid, sizeof(i_ssid));
	(void)zmesh_json_get_str(root, "iot_key", i_key, sizeof(i_key));
	if (i_ssid[0] && st->profile_count < ZMESH_AC_MAX_PROFILES) {
		struct zmesh_wlan_profile *ip = &st->profiles[st->profile_count];
		memset(ip, 0, sizeof(*ip));
		(void)snprintf(ip->id, sizeof(ip->id), "iot_net");
		(void)snprintf(ip->ssid, sizeof(ip->ssid), "%s", i_ssid);
		(void)snprintf(ip->passphrase, sizeof(ip->passphrase), "%s", i_key);
		ip->akm_mask = i_key[0] ? ZMESH_AKM_PSK2 : ZMESH_AKM_OPEN;
		if (valid_wpa_secret(ip->akm_mask, ip->passphrase)) {
			ip->enabled = true;
			ip->band_mask = ZMESH_BAND_MASK_2G;
			ip->roam_11k = false;
			ip->roam_11v = false;
			ip->roam_11r_mode = ZMESH_11R_OFF;
			ip->bss_kind = ZMESH_HOST_BSS_IOT;
			st->profile_count++;
		}
	}

	enforce_orthogonal_mdids(st);
	ensure_default_group(st);
	parse_guard_section(st, root);

	if (zmesh_json_obj_find(root, "node_radio_cfg", &rarr)) {
		struct zmesh_jarr_iter it;
		struct zmesh_jspan re;
		if (zmesh_json_arr_init(rarr, &it)) {
			while (zmesh_json_arr_next(&it, &re)) {
				char mac_s[24], bstr[12];
				uint8_t mac[6];
				bool bdis = false;
				if (!zmesh_json_get_str(re, "al_mac", mac_s, sizeof(mac_s)))
					continue;
				if (strcmp(mac_s, "*") == 0) {
					if (zmesh_json_get_str(re, "band", bstr, sizeof(bstr)) &&
					    zmesh_json_get_bool(re, "disabled", &bdis) && bdis)
						st->global_bands_off |= zmesh_ac_parse_bands_str(bstr);
					continue;
				}
				if (zmesh_parse_mac(mac_s, mac) && !zmesh_mac_is_zero(mac)) {
					struct zmesh_node_desired *nd = find_or_alloc_node_cfg(st, mac);
					if (nd)
						parse_one_radio_override(re, nd);
				}
			}
		}
	}
	return ZMESH_OK;
}

zmesh_err_t zmesh_mgmt_reload_json(struct zmesh_mgmt_ctx *ctx,
				   const char *json_txt, size_t json_len)
{
	struct zmesh_jspan root, sub;
	struct zmesh_ac_store *staging, *old;
	char mdid_s[16];
	uint32_t uval = 0U;
	zmesh_err_t rc;

	if (!ctx || !json_txt || json_len == 0U)
		return ZMESH_ERR_INVAL;

	root.ptr = json_txt;
	root.len = json_len;
	if (!zmesh_json_validate(root)) {
		(void)snprintf(ctx->last_error, sizeof(ctx->last_error),
			       "RFC 8259 JSON syntax validation failed");
		return ZMESH_ERR_PARSE;
	}

	staging = calloc(1U, sizeof(*staging));
	if (!staging)
		return ZMESH_ERR_NOMEM;

	(void)snprintf(staging->bridge, sizeof(staging->bridge), "br-lan");
	staging->mgmt_vlan = 1U;
	staging->base_mdid = 0x5A4DU;
	(void)snprintf(staging->default_group, sizeof(staging->default_group), "default");
	staging->beacon_int_ms = 100U;

	(void)zmesh_json_get_str(root, "bridge", staging->bridge, sizeof(staging->bridge));
	if (zmesh_json_get_u32(root, "mgmt_vlan", &uval) && uval >= 1U && uval <= 4094U)
		staging->mgmt_vlan = (uint16_t)uval;
	if (zmesh_json_get_str(root, "base_mobility_domain", mdid_s, sizeof(mdid_s)) ||
	    zmesh_json_get_str(root, "mobility_domain", mdid_s, sizeof(mdid_s)))
		staging->base_mdid = parse_mdid_hex(mdid_s);
	(void)zmesh_json_get_str(root, "default_group",
				 staging->default_group, sizeof(staging->default_group));
	(void)zmesh_json_get_bool(root, "wifi5_compat", &staging->wifi5_compat);
	if (zmesh_json_get_u32(root, "beacon_interval", &uval) && uval >= 40U && uval <= 1000U)
		staging->beacon_int_ms = (uint16_t)uval;

	if (zmesh_json_obj_find(root, "profiles", &sub)) {
		rc = parse_v3_profiles(staging, sub, ctx->last_error, sizeof(ctx->last_error));
		if (rc != ZMESH_OK) {
			wipe_and_free_store(staging);
			return rc;
		}
		if (zmesh_json_obj_find(root, "groups", &sub)) {
			rc = parse_v3_groups(staging, sub, ctx->last_error, sizeof(ctx->last_error));
			if (rc != ZMESH_OK) {
				wipe_and_free_store(staging);
				return rc;
			}
		}
		ensure_default_group(staging);
		if (zmesh_json_obj_find(root, "nodes", &sub)) {
			rc = parse_v3_nodes(staging, sub, ctx->last_error, sizeof(ctx->last_error));
			if (rc != ZMESH_OK) {
				wipe_and_free_store(staging);
				return rc;
			}
		}
		if (zmesh_json_obj_find(root, "guard", &sub))
			parse_guard_section(staging, sub);
		else
			parse_guard_section(staging, root);
	} else {
		rc = synthesize_from_legacy_v1(staging, root,
					       ctx->last_error, sizeof(ctx->last_error));
		if (rc != ZMESH_OK) {
			wipe_and_free_store(staging);
			return rc;
		}
	}

	ctx->reload_count++;
	staging->generation = ctx->reload_count;
	staging->loaded_ms = zmesh_mono_ms();
	ctx->last_error[0] = '\0';

	old = ctx->active;
	ctx->active = staging;
	wipe_and_free_store(old);
	return ZMESH_OK;
}

zmesh_err_t zmesh_mgmt_reload_file(struct zmesh_mgmt_ctx *ctx, const char *path)
{
	FILE *fp;
	long fsz;
	char *buf;
	size_t n;
	zmesh_err_t rc;

	if (!ctx || !path || !path[0])
		return ZMESH_ERR_INVAL;
	fp = fopen(path, "rb");
	if (!fp) {
		(void)snprintf(ctx->last_error, sizeof(ctx->last_error),
			       "cannot open %s", path);
		return ZMESH_ERR_NOENT;
	}
	if (fseek(fp, 0L, SEEK_END) != 0 || (fsz = ftell(fp)) <= 0L ||
	    fsz > (512L * 1024L) || fseek(fp, 0L, SEEK_SET) != 0) {
		fclose(fp);
		(void)snprintf(ctx->last_error, sizeof(ctx->last_error),
			       "invalid file size for %s", path);
		return ZMESH_ERR_IO;
	}
	buf = malloc((size_t)fsz + 1U);
	if (!buf) {
		fclose(fp);
		return ZMESH_ERR_NOMEM;
	}
	n = fread(buf, 1U, (size_t)fsz, fp);
	fclose(fp);
	buf[n] = '\0';

	(void)snprintf(ctx->ac_json_path, sizeof(ctx->ac_json_path), "%s", path);
	rc = zmesh_mgmt_reload_json(ctx, buf, n);
	zmesh_wipe_secret(buf, (size_t)fsz + 1U);
	free(buf);
	return rc;
}

const struct zmesh_wlan_profile *zmesh_mgmt_find_profile(
	const struct zmesh_ac_store *ac, const char *id)
{
	int idx = find_profile_idx(ac, id);

	return (idx >= 0) ? &ac->profiles[idx] : NULL;
}

const struct zmesh_ap_group *zmesh_mgmt_find_group(
	const struct zmesh_ac_store *ac, const char *id)
{
	uint8_t i;

	if (!ac || !id || !id[0])
		return NULL;
	for (i = 0U; i < ac->group_count; ++i) {
		if (strcmp(ac->groups[i].id, id) == 0)
			return &ac->groups[i];
	}
	return NULL;
}

const struct zmesh_node_desired *zmesh_mgmt_find_desired(
	const struct zmesh_ac_store *ac, const uint8_t al_mac[6])
{
	uint8_t i;

	if (!ac || !al_mac)
		return NULL;
	for (i = 0U; i < ac->node_cfg_count; ++i) {
		if (ac->node_cfgs[i].configured &&
		    memcmp(ac->node_cfgs[i].al_mac, al_mac, 6U) == 0)
			return &ac->node_cfgs[i];
	}
	return NULL;
}

const struct zmesh_ap_group *zmesh_mgmt_group_for_node(
	const struct zmesh_ac_store *ac, const uint8_t al_mac[6])
{
	const struct zmesh_node_desired *nd;
	const struct zmesh_ap_group *g = NULL;

	if (!ac || ac->group_count == 0U)
		return NULL;
	nd = zmesh_mgmt_find_desired(ac, al_mac);
	if (nd && nd->group_id[0])
		g = zmesh_mgmt_find_group(ac, nd->group_id);
	if (!g && ac->default_group[0])
		g = zmesh_mgmt_find_group(ac, ac->default_group);
	return g ? g : &ac->groups[0];
}

struct zmesh_node_shadow *zmesh_mgmt_get_shadow(
	struct zmesh_mgmt_ctx *ctx, const uint8_t al_mac[6], bool create)
{
	size_t i, free_slot = ZMESH_AC_MAX_NODES;

	if (!ctx || !al_mac || zmesh_mac_is_zero(al_mac))
		return NULL;
	for (i = 0U; i < ZMESH_AC_MAX_NODES; ++i) {
		if (ctx->shadows[i].used &&
		    memcmp(ctx->shadows[i].al_mac, al_mac, 6U) == 0)
			return &ctx->shadows[i];
		if (!ctx->shadows[i].used && free_slot == ZMESH_AC_MAX_NODES)
			free_slot = i;
	}
	if (!create || free_slot >= ZMESH_AC_MAX_NODES)
		return NULL;
	memset(&ctx->shadows[free_slot], 0, sizeof(ctx->shadows[free_slot]));
	ctx->shadows[free_slot].used = true;
	memcpy(ctx->shadows[free_slot].al_mac, al_mac, 6U);
	return &ctx->shadows[free_slot];
}

void zmesh_mgmt_mark_node_reconnected(struct zmesh_mgmt_ctx *ctx,
				      const uint8_t al_mac[6])
{
	struct zmesh_node_shadow *sh = zmesh_mgmt_get_shadow(ctx, al_mac, false);
	unsigned int d;

	if (!sh)
		return;
	for (d = 0U; d < (unsigned int)ZMESH_DOM_COUNT; ++d) {
		sh->dom[d].pushed_hash = 0U;
		sh->dom[d].retry_count = 0U;
		sh->dom[d].next_retry_ms = 0ULL;
		if (sh->dom[d].state != ZMESH_SYNC_REJECTED)
			sh->dom[d].state = ZMESH_SYNC_PENDING;
	}
}
