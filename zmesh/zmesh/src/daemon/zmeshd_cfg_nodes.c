/* SPDX-License-Identifier: GPL-2.0-only */
/* zmeshd_cfg_nodes.c — Config loader, fronthaul builder & node registry */
#include "zmeshd_internal.h"

ZMESHD_FUNC void ensure_parent_dir(const char *path)
{
	char tmp[160];
	char *slash;

	if (!path || strlen(path) >= sizeof(tmp))
		return;
	(void)snprintf(tmp, sizeof(tmp), "%s", path);
	slash = strrchr(tmp, '/');
	if (slash && slash != tmp) {
		*slash = '\0';
		(void)mkdir(tmp, 0755);
	}
}

static const char *json_find_key_val(const char *json, const char *key)
{
	char pat[64];
	const char *cur, *p;
	size_t pat_len;

	if (!json || !key || !key[0])
		return NULL;
	(void)snprintf(pat, sizeof(pat), "\"%s\"", key);
	pat_len = strlen(pat);
	cur = json;
	while ((p = strstr(cur, pat)) != NULL) {
		const char *after = p + pat_len;
		while (*after == ' ' || *after == '\t')
			after++;
		if (*after == ':') {
			after++;
			while (*after == ' ' || *after == '\t')
				after++;
			return after;
		}
		cur = p + pat_len;
	}
	return NULL;
}

ZMESHD_FUNC bool json_get_str(const char *json, const char *key, char *out, size_t out_sz)
{
	const char *p, *q;
	size_t n = 0U;

	if (!out || out_sz == 0U)
		return false;
	p = json_find_key_val(json, key);
	if (!p || *p != '"')
		return false;
	p++;
	for (q = p; *q && *q != '"'; ++q) {
		if (*q == '\\' && q[1])
			++q;
		if (n + 1U < out_sz)
			out[n++] = *q;
	}
	out[n] = '\0';
	return (*q == '"');
}

ZMESHD_FUNC bool json_get_int(const char *json, const char *key, int *out)
{
	const char *p;
	char *end = NULL;
	long v;

	if (!out)
		return false;
	p = json_find_key_val(json, key);
	if (!p)
		return false;
	if (*p == '"')
		p++;
	v = strtol(p, &end, 10);
	if (end == p)
		return false;
	*out = (int)v;
	return true;
}

ZMESHD_FUNC bool json_get_bool(const char *json, const char *key, bool *out)
{
	const char *p;

	if (!out)
		return false;
	p = json_find_key_val(json, key);
	if (!p)
		return false;
	if (*p == '"')
		p++;
	if (strncmp(p, "true", 4U) == 0 || *p == '1') {
		*out = true;
		return true;
	}
	if (strncmp(p, "false", 5U) == 0 || *p == '0') {
		*out = false;
		return true;
	}
	return false;
}

ZMESHD_FUNC uint8_t parse_encryption_akm(const char *enc)
{
	if (!enc || !enc[0] || strcasecmp(enc, "sae-mixed") == 0 ||
	    strcasecmp(enc, "psk2+sae") == 0 || strcasecmp(enc, "wpa2+wpa3") == 0)
		return 0x03U;
	if (strcasecmp(enc, "sae") == 0 || strcasecmp(enc, "wpa3") == 0)
		return 0x02U;
	if (strcasecmp(enc, "none") == 0 || strcasecmp(enc, "open") == 0)
		return 0x04U;
	if (strcasecmp(enc, "psk2") == 0 || strncasecmp(enc, "psk2+", 5U) == 0 ||
	    strcasecmp(enc, "psk-mixed") == 0 || strcasecmp(enc, "wpa2") == 0)
		return 0x01U;
	return 0x03U;
}

ZMESHD_FUNC void init_default_roam_cfg(struct zmeshd_roam_cfg *rc)
{
	memset(rc, 0, sizeof(*rc));
	rc->smart_connect       = true;
	rc->band_steering       = true;
	rc->roam_11k            = true;
	rc->roam_11v            = true;
	rc->roam_11r_mode       = ZMESH_11R_AUTO;
	rc->mobility_domain     = 0x5A4DU;
	rc->roam_rssi_2g        = -78;
	rc->roam_rssi_5g        = -74;
	rc->roam_rssi_threshold = -74;
	rc->roam_hysteresis     = 8;
	rc->roam_cooldown_sec   = 45U;
	rc->roam_assoc_grace_ms = (uint32_t)ZMESH_ROAM_ASSOC_GRACE_MS;
	rc->roam_accept_lock_ms = (uint32_t)ZMESH_ROAM_ACCEPT_LOCK_MS;
	rc->roam_weak_samples   = 2U;
	rc->roam_cooldown_enable = false;
	rc->roam_anti_pingpong  = true;
	rc->roam_anti_pingpong_ms = 60000U;
	rc->roam_anti_pingpong_rssi = ZMESH_ROAM_ANTI_PINGPONG_RSSI_DBM;
	rc->roam_reject_backoff_ms = 10000U;
	rc->roam_auto_steer     = true;
	rc->roam_force          = false;
	rc->fast_roam_offload   = true;
}

static void fh_bss_set(struct zmesh_host_bss *b, const char *ssid,
		       const char *pass, uint8_t akm, uint8_t kind)
{
	memset(b, 0, sizeof(*b));
	(void)snprintf(b->ssid, sizeof(b->ssid), "%.32s", ssid ? ssid : "");
	/* An open BSS holds no key: split-band 5G could inherit the 2.4G one */
	if (pass && (akm & ZMESH_AKM_OPEN) == 0U)
		(void)snprintf(b->passphrase, sizeof(b->passphrase), "%.64s", pass);
	b->akm_mask = akm;
	b->kind = kind;
}

/*
 * Rebuild the per-band BSS lists from the intent and the fronthaul config,
 * in the layout sync-local-wifi.uc gives the local radios: primary on every
 * band; with dual-band unification off (intent.split_band) 5G takes
 * ssid_5g / passphrase_5g / encryption_5g, falling back to ssid + suffix,
 * the 2.4G key and encryption, and 6G takes the 5gh values, falling back
 * to the 5G ones and ssid + "-6G". Guest on 2.4G and 5G, IoT on 2.4G only.
 * Hidden and the MAC ACL apply to the primary BSS only.
 */
static void fh_primary_set(const struct zmeshd_state *st, unsigned int b,
			   struct zmesh_host_bss *p)
{
	const struct zmesh_intent_ir *in = &st->intent;
	const char *ssid = in->ssid, *pass = in->passphrase;
	uint8_t akm = in->akm_mask;
	char dflt[33];

	if (in->split_band && b >= 1U) {
		if (b == 2U && in->ssid_5gh[0])
			ssid = in->ssid_5gh;
		else if (in->ssid_5g[0])
			ssid = in->ssid_5g;
		else {
			const char *sfx = (b == 2U) ? "-6G" : st->fh_cfg.essid_suffix;

			(void)snprintf(dflt, sizeof(dflt), "%.*s%s",
				       (int)(32U - strlen(sfx)), in->ssid, sfx);
			ssid = dflt;
		}
		if (b == 2U && in->passphrase_5gh[0])
			pass = in->passphrase_5gh;
		else if (in->passphrase_5g[0])
			pass = in->passphrase_5g;
		if (b == 2U && in->akm_mask_5gh != 0U)
			akm = in->akm_mask_5gh;
		else if (in->akm_mask_5g != 0U)
			akm = in->akm_mask_5g;
	}
	fh_bss_set(p, ssid, pass, akm, ZMESH_HOST_BSS_PRIMARY);
}

ZMESHD_FUNC void fronthaul_rebuild(struct zmeshd_state *st)
{
	unsigned int b;

	for (b = 0U; b < ZMESH_HOST_BANDS; ++b) {
		struct zmesh_host_band *hb = &st->fh.band[b];
		struct zmesh_host_bss *p = &hb->bss[0];

		memset(hb, 0, sizeof(*hb));
		fh_primary_set(st, b, p);
		p->hidden = st->fh_cfg.hidden;
		p->acl_policy = (st->fh.acl_cnt > 0U) ? st->fh_cfg.acl_policy :
							 ZMESH_HOST_ACL_OFF;
		hb->bss_count = 1U;
		if (b <= 1U && st->fh_cfg.guest.ssid[0] != '\0')
			hb->bss[hb->bss_count++] = st->fh_cfg.guest;
		if (b == 0U && st->fh_cfg.iot.ssid[0] != '\0')
			hb->bss[hb->bss_count++] = st->fh_cfg.iot;
	}
}

static uint8_t extra_bss_akm(const char *key)
{
	/* sync-local-wifi.uc: psk2 with a key of 8+ chars, else open */
	return (key && strlen(key) >= 8U) ? ZMESH_AKM_PSK2 : ZMESH_AKM_OPEN;
}

/*
 * Fronthaul keys of zmeshd.json. zmeshd.init always writes them, so a
 * reload clears what was removed from UCI.
 */
static void load_fronthaul_config(struct zmeshd_state *st, const char *buf)
{
	char s[80], k[80];
	int iv = 0;
	bool bv = false;
	const char *am;

	memset(&st->fh_cfg, 0, sizeof(st->fh_cfg));
	if (!json_get_str(buf, "essid_suffix", s, sizeof(s)))
		s[0] = '\0';
	(void)snprintf(st->fh_cfg.essid_suffix, sizeof(st->fh_cfg.essid_suffix), "%.16s",
		       s[0] ? s : "-5G");
	if (json_get_str(buf, "guest_ssid", s, sizeof(s)) && s[0]) {
		if (!json_get_str(buf, "guest_key", k, sizeof(k)))
			k[0] = '\0';
		fh_bss_set(&st->fh_cfg.guest, s, k, extra_bss_akm(k), ZMESH_HOST_BSS_GUEST);
	}
	if (json_get_str(buf, "iot_ssid", s, sizeof(s)) && s[0]) {
		if (!json_get_str(buf, "iot_key", k, sizeof(k)))
			k[0] = '\0';
		fh_bss_set(&st->fh_cfg.iot, s, k, extra_bss_akm(k), ZMESH_HOST_BSS_IOT);
	}
	if (json_get_bool(buf, "hidden", &bv))
		st->fh_cfg.hidden = bv;
	st->fh.wifi5_compat = (json_get_bool(buf, "wifi5_compat", &bv) && bv);
	st->fh_cfg.zte_acd = (json_get_bool(buf, "zte_acd", &bv) && bv);
	st->fh_cfg.easymesh_std = (json_get_str(buf, "arch_mode", s, sizeof(s)) &&
				   strcmp(s, "easymesh_std") == 0);
	if (!json_get_str(buf, "local_model", st->fh_cfg.local_model,
			  sizeof(st->fh_cfg.local_model)))
		st->fh_cfg.local_model[0] = '\0';
	st->fh.beacon_int_ms = 100U;
	if (json_get_int(buf, "beacon_interval", &iv) && iv >= 20 && iv <= 1000)
		st->fh.beacon_int_ms = (uint16_t)iv;
	st->fh_cfg.acl_policy = ZMESH_HOST_ACL_OFF;
	if (json_get_str(buf, "acl_mode", s, sizeof(s))) {
		if (strcmp(s, "allow") == 0)
			st->fh_cfg.acl_policy = ZMESH_HOST_ACL_ALLOW;
		else if (strcmp(s, "deny") == 0)
			st->fh_cfg.acl_policy = ZMESH_HOST_ACL_DENY;
	}

	st->fh.acl_cnt = 0U;
	st->fh.acl_cfg_cnt = 0U;
	am = json_find_key_val(buf, "acl_macs");
	if (am && *am == '[') {
		const char *q = am + 1;
		unsigned int bad = 0U;

		for (;;) {
			const char *qs, *qe;
			uint8_t mac[6];
			char ms[24];
			size_t len;

			while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r' || *q == ',')
				q++;
			if (*q != '"')
				break;
			qs = q + 1;
			qe = strchr(qs, '"');
			if (!qe)
				break;
			len = (size_t)(qe - qs);
			q = qe + 1;
			if (len >= sizeof(ms)) {
				bad++;
				continue;
			}
			memcpy(ms, qs, len);
			ms[len] = '\0';
			if (!zmesh_parse_mac(ms, mac)) {
				bad++;
				continue;
			}
			if (st->fh.acl_cfg_cnt < 0xFFFFU)
				st->fh.acl_cfg_cnt++;
			if (st->fh.acl_cnt < ZMESH_HOST_ACL_MAX)
				memcpy(st->fh.acl_macs[st->fh.acl_cnt++], mac, 6U);
		}
		if (bad)
			fprintf(stderr, "zmeshd: acl_macs: %u entries are not MAC addresses, ignored\n",
				bad);
		if (st->fh.acl_cfg_cnt > st->fh.acl_cnt)
			fprintf(stderr,
				"zmeshd: acl_macs: %u entries configured, only the first %u are "
				"mirrored to agents (limit %u)\n",
				(unsigned)st->fh.acl_cfg_cnt, (unsigned)st->fh.acl_cnt,
				(unsigned)ZMESH_HOST_ACL_MAX);
	}
	zmesh_wipe_secret(k, sizeof(k));
	fronthaul_rebuild(st);
}

ZMESHD_FUNC const struct zmesh_node_rcfg *rcfg_find(const struct zmesh_node_rcfg *tab, size_t cnt,
					       const uint8_t al_mac[6])
{
	size_t i;

	for (i = 0U; i < cnt; ++i)
		if (memcmp(tab[i].al_mac, al_mac, 6U) == 0)
			return &tab[i];
	return NULL;
}

ZMESHD_FUNC const struct zmesh_radio_cfg_ir *rcfg_band(const struct zmesh_node_rcfg *n,
						  uint8_t band, uint8_t subband)
{
	uint8_t i;

	for (i = 0U; n && i < n->count; ++i)
		if (n->r[i].band == band && n->r[i].subband == subband)
			return &n->r[i];
	return NULL;
}

/* Replace the settings of one band of a node; set == 0: no longer managed */
ZMESHD_FUNC bool rcfg_put(struct zmesh_node_rcfg *tab, size_t *cnt, const uint8_t al_mac[6],
		     const struct zmesh_radio_cfg_ir *rc)
{
	struct zmesh_node_rcfg *n = NULL;
	size_t i;
	uint8_t b;

	for (i = 0U; !n && i < *cnt; ++i)
		if (memcmp(tab[i].al_mac, al_mac, 6U) == 0)
			n = &tab[i];
	if (!n) {
		if (rc->set == 0U)
			return true;
		if (*cnt >= ZMESH_MAX_NODES)
			return false;
		n = &tab[(*cnt)++];
		memset(n, 0, sizeof(*n));
		memcpy(n->al_mac, al_mac, 6U);
	}
	for (b = 0U; b < n->count; ++b)
		if (n->r[b].band == rc->band && n->r[b].subband == rc->subband)
			break;
	if (rc->set != 0U) {
		if (b == n->count) {
			if (b >= ZMESH_MAX_RADIO_CFG)
				return false;
			n->count++;
		}
		n->r[b] = *rc;
	} else if (b < n->count) {
		n->r[b] = n->r[--n->count];
		if (n->count == 0U)
			*n = tab[--(*cnt)];
	}
	return true;
}

static bool rcfg_same(const struct zmesh_node_rcfg *a, const struct zmesh_node_rcfg *b)
{
	uint8_t i;

	if ((a ? a->count : 0U) != (b ? b->count : 0U))
		return false;
	for (i = 0U; a && i < a->count; ++i) {
		const struct zmesh_radio_cfg_ir *x = &a->r[i];
		const struct zmesh_radio_cfg_ir *y = rcfg_band(b, x->band, x->subband);

		if (!y || x->set != y->set || x->channel != y->channel ||
		    x->txpower_dbm != y->txpower_dbm || x->power_level != y->power_level ||
		    x->disabled != y->disabled || strcmp(x->htmode, y->htmode) != 0)
			return false;
	}
	return true;
}

/* The settings of a node together with the bands that are off on every node */
ZMESHD_FUNC void rcfg_effective(const struct zmeshd_state *st, const uint8_t al_mac[6],
			   struct zmesh_node_rcfg *out)
{
	static const uint8_t slot[ZMESH_MAX_RADIO_CFG][2] = { { 0U, 0U }, { 1U, 0U }, { 1U, 1U }, { 2U, 0U } };
	const struct zmesh_node_rcfg *n = rcfg_find(st->node_rcfg, st->node_rcfg_count, al_mac);
	uint8_t b, i;

	memset(out, 0, sizeof(*out));
	if (n)
		*out = *n;
	for (b = 0U; b < ZMESH_MAX_RADIO_CFG; ++b) {
		if ((st->bands_off & (1U << slot[b][0])) == 0U)
			continue;
		for (i = 0U; i < out->count; ++i)
			if (out->r[i].band == slot[b][0] && out->r[i].subband == slot[b][1])
				break;
		if (i == ZMESH_MAX_RADIO_CFG)
			continue;
		if (i == out->count) {
			memset(&out->r[i], 0, sizeof(out->r[i]));
			out->r[i].band    = slot[b][0];
			out->r[i].subband = slot[b][1];
			out->count++;
		}
		out->r[i].disabled = true;
		out->r[i].set |= ZMESH_SET_DISABLED;
	}
}

/* "2g", "5g", "5gh" (second 5G radio), "6g" and the names LuCI shows */
ZMESHD_FUNC bool parse_band_str(const char *s, uint8_t *band, uint8_t *subband)
{
	*subband = 0U;
	if (strcasecmp(s, "2g") == 0 || strcasecmp(s, "2.4g") == 0 ||
	    strcasecmp(s, "24g") == 0 || strcmp(s, "0") == 0)
		*band = 0U;
	else if (strcasecmp(s, "5g") == 0 || strcmp(s, "1") == 0)
		*band = 1U;
	else if (strcasecmp(s, "5gh") == 0)
		*band = *subband = 1U;
	else if (strcasecmp(s, "6g") == 0 || strcmp(s, "2") == 0)
		*band = 2U;
	else
		return false;
	return true;
}

/*
 * Band and radio settings of a JSON object into act: act->set has a bit for
 * every key that is there. Returns "" or what is wrong.
 */
ZMESHD_FUNC const char *parse_radio_keys(const char *json, struct zmesh_action_ir *act)
{
	char s[16];
	int iv = 0;
	bool bv = false;

	if (!json_get_str(json, "band", s, sizeof(s)) ||
	    !parse_band_str(s, &act->band, &act->subband))
		return "missing or unknown band";
	if (json_find_key_val(json, "channel")) {
		if (json_get_str(json, "channel", s, sizeof(s)) && strcasecmp(s, "auto") == 0)
			iv = 0;
		else if (!json_get_int(json, "channel", &iv) || iv < 0 || iv > 255 ||
			 (iv != 0 && zmesh_chan_bit(act->band, (uint8_t)iv) < 0))
			return "invalid channel";
		act->channel = (uint8_t)iv;
		act->set |= ZMESH_SET_CHANNEL;
	}
	if (json_get_str(json, "htmode", act->htmode, sizeof(act->htmode)) && act->htmode[0])
		act->set |= ZMESH_SET_HTMODE;
	if (json_get_int(json, "txpower", &iv)) {
		if (iv < -128 || iv > 127)
			return "invalid txpower";
		act->txpower_dbm = (int8_t)iv;
		act->set |= ZMESH_SET_TXPOWER;
	}
	if (json_get_str(json, "power_level", act->power_level, sizeof(act->power_level)) &&
	    act->power_level[0])
		act->set |= ZMESH_SET_POWER_LEVEL;
	if (json_get_bool(json, "disabled", &bv)) {
		act->disabled = bv;
		act->set |= ZMESH_SET_DISABLED;
	}
	return "";
}

/*
 * The same as settings to keep for a zmesh-agent. A width "auto", power 0 and
 * "not disabled" are what a radio has without settings of ours.
 */
ZMESHD_FUNC const char *radio_keys_to_cfg(const struct zmesh_action_ir *act,
				     struct zmesh_radio_cfg_ir *rc)
{
	uint16_t width = 0U;
	uint8_t gen = 0U;

	memset(rc, 0, sizeof(*rc));
	rc->band    = act->band;
	rc->subband = act->subband;
	rc->channel = act->channel;
	rc->set     = act->set & ZMESH_SET_CHANNEL;
	if ((act->set & ZMESH_SET_HTMODE) != 0U && strcasecmp(act->htmode, "auto") != 0) {
		if (!zmesh_htmode_parse(act->htmode, &gen, &width))
			return "invalid htmode";
		zmesh_htmode_format(rc->htmode, gen, width);
		rc->set |= ZMESH_SET_HTMODE;
	}
	if ((act->set & ZMESH_SET_TXPOWER) != 0U && act->txpower_dbm != 0) {
		if (act->txpower_dbm < 1 || act->txpower_dbm > 30)
			return "invalid txpower";
		rc->txpower_dbm = act->txpower_dbm;
		rc->set |= ZMESH_SET_TXPOWER;
	}
	if ((act->set & ZMESH_SET_POWER_LEVEL) != 0U) {
		if (strcasecmp(act->power_level, "high") == 0)
			rc->power_level = 1U;
		else if (strcasecmp(act->power_level, "middle") == 0)
			rc->power_level = 2U;
		else if (strcasecmp(act->power_level, "low") == 0)
			rc->power_level = 3U;
		else
			return "invalid power_level";
		rc->set |= ZMESH_SET_POWER_LEVEL;
	}
	if (act->disabled) {
		rc->disabled = true;
		rc->set |= ZMESH_SET_DISABLED;
	}
	return "";
}

/*
 * node_radio_cfg: [{"al_mac": .., "band": .., ...}, ...]. Without the key the
 * settings stay. A node whose settings changed has to fetch an M2. The al_mac
 * "*" is every node and takes "disabled" only.
 */
ZMESH_NOINLINE
static void load_node_radio_cfg(struct zmeshd_state *st, const char *json)
{
	const char *p = json_find_key_val(json, "node_radio_cfg"), *e;
	struct zmesh_node_rcfg *tab;
	size_t cnt = 0U, i;
	uint8_t bands_off = 0U;

	if (!p || *p != '[')
		return;
	tab = calloc(ZMESH_MAX_NODES, sizeof(*tab));
	if (!tab)
		return;
	for (++p; ; p = e + 1) {
		struct zmesh_radio_cfg_ir rc;
		struct zmesh_action_ir act;
		char obj[256], ms[24] = "";
		const char *err = "invalid al_mac";
		uint8_t mac[6];

		while (*p == ',' || isspace((unsigned char)*p))
			p++;
		e = *p == '{' ? strchr(p, '}') : NULL;
		if (!e)
			break;
		(void)snprintf(obj, sizeof(obj), "%.*s",
			       (int)(e - p < 255 ? e - p : 255), p);
		memset(&act, 0, sizeof(act));
		if (json_get_str(obj, "al_mac", ms, sizeof(ms)) && strcmp(ms, "*") == 0) {
			err = parse_radio_keys(obj, &act);
			if (!err[0] && act.disabled)
				bands_off |= (uint8_t)(1U << act.band);
		} else if (zmesh_parse_mac(ms, mac)) {
			err = parse_radio_keys(obj, &act);
			if (!err[0])
				err = radio_keys_to_cfg(&act, &rc);
			if (!err[0] && !rcfg_put(tab, &cnt, mac, &rc))
				err = "too many nodes";
		}
		if (err[0])
			fprintf(stderr, "zmeshd: node_radio_cfg: %s: %s, ignored\n", ms, err);
	}
	for (i = 0U; i < st->node_count; ++i) {
		const uint8_t *al = st->nodes[i].al_mac;

		if ((st->node_ext[i].caps & ZMESH_EXT_CAP_RADIO_CFG) != 0U &&
		    (bands_off != st->bands_off ||
		     !rcfg_same(rcfg_find(st->node_rcfg, st->node_rcfg_count, al),
				rcfg_find(tab, cnt, al))))
			memset(&st->node_renew[i], 0, sizeof(st->node_renew[i]));
	}
	memcpy(st->node_rcfg, tab, sizeof(st->node_rcfg));
	st->node_rcfg_count = cnt;
	st->bands_off = bands_off;
	free(tab);
}

/* client_pins: [{"mac": .., "node": .., "band": ..}, ...] */
ZMESH_NOINLINE
static void load_client_pins(struct zmeshd_roam_engine *eng, const char *json)
{
	const char *p = json_find_key_val(json, "client_pins"), *e;
	struct zmesh_roam_pin old_pins[ZMESH_ROAM_MAX_PINS];
	size_t old_cnt, i, j;

	if (!p || *p != '[')
		return;
	old_cnt = (eng->pin_count <= ZMESH_ROAM_MAX_PINS) ? eng->pin_count : ZMESH_ROAM_MAX_PINS;
	if (old_cnt > 0U)
		memcpy(old_pins, eng->pins, old_cnt * sizeof(old_pins[0]));
	eng->pin_count = 0U;
	for (++p; *p != '\0'; p = e + 1) {
		struct zmesh_roam_pin tmp;
		char obj[256], s[24];
		size_t copy_len;

		while (*p == ',' || isspace((unsigned char)*p))
			p++;
		e = (*p == '{') ? strchr(p, '}') : NULL;
		if (!e)
			break;
		copy_len = (size_t)(e - p);
		if (copy_len >= sizeof(obj))
			copy_len = sizeof(obj) - 1U;
		memcpy(obj, p, copy_len);
		obj[copy_len] = '\0';
		memset(&tmp, 0, sizeof(tmp));
		tmp.band = 0xFFU;
		if (!json_get_str(obj, "mac", s, sizeof(s)) || !zmesh_parse_mac(s, tmp.mac))
			continue;
		if (json_get_str(obj, "node", s, sizeof(s)) && s[0] &&
		    !zmesh_parse_mac(s, tmp.node_al))
			continue;
		if (json_get_str(obj, "band", s, sizeof(s)) && s[0]) {
			if (s[0] == '2')
				tmp.band = 0U;
			else if (s[0] == '5')
				tmp.band = 1U;
			else if (s[0] == '6')
				tmp.band = 2U;
		}
		if (tmp.band == 0xFFU && zmesh_mac_is_zero(tmp.node_al))
			continue;
		/* Overwrite earlier entry if the same client MAC appears twice */
		for (j = 0U; j < eng->pin_count; ++j) {
			if (memcmp(eng->pins[j].mac, tmp.mac, 6U) == 0) {
				eng->pins[j] = tmp;
				break;
			}
		}
		if (j == eng->pin_count && eng->pin_count < ZMESH_ROAM_MAX_PINS)
			eng->pins[eng->pin_count++] = tmp;
	}
	/* Clear stale bounce/cooldown/11k backoff only for newly added or modified pins */
	for (i = 0U; i < eng->pin_count; ++i) {
		bool same = false;
		for (j = 0U; j < old_cnt; ++j) {
			if (memcmp(old_pins[j].mac, eng->pins[i].mac, 6U) == 0) {
				same = (memcmp(old_pins[j].node_al, eng->pins[i].node_al, 6U) == 0 &&
					old_pins[j].band == eng->pins[i].band);
				break;
			}
		}
		if (!same)
			zmeshd_roam_on_pin_changed(eng, eng->pins[i].mac);
	}
}


static void sync_state_from_v3_ac_store(struct zmeshd_state *st)
{
	const struct zmesh_ac_store *ac;
	uint8_t i, r;

	if (!st || !st->mgmt || !st->mgmt->active)
		return;
	ac = st->mgmt->active;
	if (ac->bridge[0])
		(void)snprintf(st->bridge, sizeof(st->bridge), "%.31s", ac->bridge);
	for (i = 0U; i < ac->profile_count; ++i) {
		const struct zmesh_wlan_profile *p = &ac->profiles[i];
		if (!p->enabled || p->vlan_id != 0U || !p->ssid[0])
			continue;
		(void)snprintf(st->intent.ssid, sizeof(st->intent.ssid), "%.32s", p->ssid);
		if (!st->cli_psk_set)
			(void)snprintf(st->intent.passphrase, sizeof(st->intent.passphrase),
				       "%.64s", p->passphrase);
		st->intent.akm_mask = p->akm_mask;
		st->roam_cfg.roam_11k = p->roam_11k;
		st->roam_cfg.roam_11v = p->roam_11v;
		st->roam_cfg.roam_11r_mode = (zmesh_11r_mode_t)p->roam_11r_mode;
		st->roam_cfg.mobility_domain = p->derived_mdid;
		st->intent.roam_11k = p->roam_11k;
		st->intent.roam_11v = p->roam_11v;
		st->intent.roam_11r = (p->roam_11r_mode == ZMESH_11R_ON);
		st->fh_cfg.hidden = p->hidden;
		break;
	}
	if (ac->node_cfg_count > 0U) {
		for (i = 0U; i < ac->node_cfg_count; ++i) {
			const struct zmesh_node_desired *nd = &ac->node_cfgs[i];
			for (r = 0U; r < nd->rcfg_count; ++r)
				(void)rcfg_put(st->node_rcfg, &st->node_rcfg_count,
					       nd->al_mac, &nd->rcfg[r]);
		}
	}
	if (ac->global_bands_off != 0U)
		st->bands_off |= ac->global_bands_off;
	if (ac->guard.acl_mode != ZMESH_HOST_ACL_OFF && ac->guard.acl_count > 0U) {
		st->fh_cfg.acl_policy = ac->guard.acl_mode;
		st->fh.acl_cnt = ac->guard.acl_count;
		st->fh.acl_cfg_cnt = ac->guard.acl_count;
		memcpy(st->fh.acl_macs, ac->guard.acl_macs,
		       (size_t)ac->guard.acl_count * 6U);
	}
	fronthaul_rebuild(st);
}

static void reload_mgmt_store_with_config(struct zmeshd_state *st,
					  const char *conf_path,
					  const char *buf, size_t len)
{
	struct zmesh_jspan root = { buf, len }, parr;
	char ac_path[192] = "";
	const char *slash;

	if (!st->mgmt)
		st->mgmt = zmesh_mgmt_create();
	if (!st->mgmt)
		return;

	if (zmesh_json_validate(root) && zmesh_json_obj_find(root, "profiles", &parr)) {
		if (zmesh_mgmt_reload_json(st->mgmt, buf, len) == ZMESH_OK)
			sync_state_from_v3_ac_store(st);
		return;
	}

	slash = conf_path ? strrchr(conf_path, '/') : NULL;
	if (slash && (size_t)(slash - conf_path) < 150U) {
		(void)snprintf(ac_path, sizeof(ac_path), "%.*s/desired_ac.json",
			       (int)(slash - conf_path), conf_path);
		if (access(ac_path, R_OK) == 0 &&
		    zmesh_mgmt_reload_file(st->mgmt, ac_path) == ZMESH_OK) {
			sync_state_from_v3_ac_store(st);
			return;
		}
	}
	(void)zmesh_mgmt_reload_json(st->mgmt, buf, len);
}

ZMESH_NOINLINE
ZMESHD_FUNC bool load_json_config(struct zmeshd_state *st, const char *conf_path)
{
	FILE *fp;
	char *buf;
	size_t n, buf_sz;
	long fsz;
	char s[160];
	int iv = 0;
	bool bv = false;

	if (!st || !conf_path || !conf_path[0])
		return false;
	fp = fopen(conf_path, "rb");
	if (!fp)
		return false;
	/*
	 * Read the whole file: a fixed window would silently drop every key
	 * past it once a long ACL list is in the file.
	 */
	if (fseek(fp, 0L, SEEK_END) != 0 || (fsz = ftell(fp)) < 0L ||
	    fseek(fp, 0L, SEEK_SET) != 0) {
		(void)fclose(fp);
		return false;
	}
	if ((unsigned long)fsz > ZMESHD_CONF_MAX) {
		fprintf(stderr, "zmeshd: %s is %ld bytes, over the %u byte limit; not loaded\n",
			conf_path, fsz, (unsigned)ZMESHD_CONF_MAX);
		(void)fclose(fp);
		return false;
	}
	buf_sz = (size_t)fsz + 1U;
	buf = (char *)malloc(buf_sz);
	if (!buf) {
		(void)fclose(fp);
		return false;
	}
	n = fread(buf, 1U, buf_sz - 1U, fp);
	(void)fclose(fp);
	buf[n] = '\0';

	if (json_get_str(buf, "role", s, sizeof(s)) && s[0]) {
		if (strcmp(s, "agent") == 0)
			st->role = ZMESH_ROLE_AGENT;
		else if (strcmp(s, "auto") == 0)
			st->role = ZMESH_ROLE_AUTO;
		else
			st->role = ZMESH_ROLE_CONTROLLER;
	}
	if (json_get_str(buf, "bridge", s, sizeof(s)) && s[0])
		(void)snprintf(st->bridge, sizeof(st->bridge), "%.31s", s);
	if (json_get_str(buf, "ssid", s, sizeof(s)) && s[0])
		(void)snprintf(st->intent.ssid, sizeof(st->intent.ssid), "%.32s", s);
	if (!st->cli_psk_set && json_get_str(buf, "passphrase", s, sizeof(s)))
		(void)snprintf(st->intent.passphrase, sizeof(st->intent.passphrase), "%.64s", s);
	if (json_get_str(buf, "encryption", s, sizeof(s)) && s[0])
		st->intent.akm_mask = parse_encryption_akm(s);
	if (json_get_str(buf, "ssid_5g", s, sizeof(s)))
		(void)snprintf(st->intent.ssid_5g, sizeof(st->intent.ssid_5g), "%.32s", s);
	if (json_get_str(buf, "passphrase_5g", s, sizeof(s)))
		(void)snprintf(st->intent.passphrase_5g, sizeof(st->intent.passphrase_5g), "%.64s", s);
	if (json_get_str(buf, "encryption_5g", s, sizeof(s)))
		st->intent.akm_mask_5g = s[0] ? parse_encryption_akm(s) : 0U;
	if (json_get_str(buf, "ssid_5gh", s, sizeof(s)))
		(void)snprintf(st->intent.ssid_5gh, sizeof(st->intent.ssid_5gh), "%.32s", s);
	if (json_get_str(buf, "passphrase_5gh", s, sizeof(s)))
		(void)snprintf(st->intent.passphrase_5gh, sizeof(st->intent.passphrase_5gh), "%.64s", s);
	if (json_get_str(buf, "encryption_5gh", s, sizeof(s)))
		st->intent.akm_mask_5gh = s[0] ? parse_encryption_akm(s) : 0U;
	if (!st->cli_ubus_pass_set && json_get_str(buf, "ubus_pass", s, sizeof(s)))
		(void)snprintf(st->default_pass, sizeof(st->default_pass), "%.64s", s);
	if (json_get_str(buf, "mod_dir", s, sizeof(s)) && s[0])
		(void)snprintf(st->mod_dir, sizeof(st->mod_dir), "%.159s", s);
	if (json_get_str(buf, "profile_dir", s, sizeof(s)) && s[0])
		(void)snprintf(st->profile_dir, sizeof(st->profile_dir), "%.159s", s);
	if (json_get_str(buf, "hook_dir", s, sizeof(s)) && s[0])
		(void)snprintf(st->hook_dir, sizeof(st->hook_dir), "%.159s", s);

	if (json_get_bool(buf, "fttr_master", &bv))
		st->fttr_master = bv;
	if (json_get_bool(buf, "mgmt_only", &bv) && bv)
		st->mgmt_only = true;
	if (json_get_bool(buf, "smart_connect", &bv)) {
		st->roam_cfg.smart_connect = bv;
		st->intent.split_band = !bv;
	}
	if (json_get_bool(buf, "band_steering", &bv)) {
		st->roam_cfg.band_steering = bv;
		st->intent.band_steering = bv;
	}
	if (json_get_bool(buf, "roam_11k", &bv)) {
		st->roam_cfg.roam_11k = bv;
		st->intent.roam_11k = bv;
	}
	if (json_get_bool(buf, "roam_11v", &bv)) {
		st->roam_cfg.roam_11v = bv;
		st->intent.roam_11v = bv;
	}
	if (json_get_str(buf, "roam_11r", s, sizeof(s)) && s[0]) {
		if (strcasecmp(s, "auto") == 0)
			st->roam_cfg.roam_11r_mode = ZMESH_11R_AUTO;
		else if (strcmp(s, "1") == 0 || strcasecmp(s, "true") == 0 || strcasecmp(s, "on") == 0)
			st->roam_cfg.roam_11r_mode = ZMESH_11R_ON;
		else
			st->roam_cfg.roam_11r_mode = ZMESH_11R_OFF;
	} else if (json_get_bool(buf, "roam_11r", &bv)) {
		st->roam_cfg.roam_11r_mode = bv ? ZMESH_11R_ON : ZMESH_11R_OFF;
	}
	st->intent.roam_11r = (st->roam_cfg.roam_11r_mode == ZMESH_11R_ON);

	if (json_get_str(buf, "mobility_domain", s, sizeof(s)) && s[0]) {
		unsigned long md = strtoul(s, NULL, 16);
		if (md > 0UL && md <= 0xFFFFUL)
			st->roam_cfg.mobility_domain = (uint16_t)md;
	}
	if (json_get_int(buf, "roam_rssi_2g", &iv) && iv >= -100 && iv <= -30)
		st->roam_cfg.roam_rssi_2g = (int8_t)iv;
	if (json_get_int(buf, "roam_rssi_5g", &iv) && iv >= -100 && iv <= -30)
		st->roam_cfg.roam_rssi_5g = (int8_t)iv;
	if (json_get_int(buf, "roam_rssi_threshold", &iv) && iv >= -100 && iv <= -30)
		st->roam_cfg.roam_rssi_threshold = (int8_t)iv;
	if (json_get_int(buf, "roam_hysteresis", &iv) && iv >= 2 && iv <= 25)
		st->roam_cfg.roam_hysteresis = (int8_t)iv;
	if (json_get_int(buf, "roam_cooldown", &iv) && iv >= 5 && iv <= 3600)
		st->roam_cfg.roam_cooldown_sec = (uint16_t)iv;
	if (json_get_int(buf, "roam_assoc_grace_ms", &iv) && iv >= 500 && iv <= 60000)
		st->roam_cfg.roam_assoc_grace_ms = (uint32_t)iv;
	if (json_get_int(buf, "roam_accept_lock_ms", &iv) && iv >= 500 && iv <= 600000)
		st->roam_cfg.roam_accept_lock_ms = (uint32_t)iv;
	if (json_get_int(buf, "roam_weak_samples", &iv) && iv >= 1 && iv <= 10)
		st->roam_cfg.roam_weak_samples = (uint8_t)iv;
	if (json_get_bool(buf, "roam_cooldown_enable", &bv))
		st->roam_cfg.roam_cooldown_enable = bv;
	if (json_get_bool(buf, "roam_anti_pingpong", &bv))
		st->roam_cfg.roam_anti_pingpong = bv;
	if (json_get_int(buf, "roam_anti_pingpong_ms", &iv) && iv >= 5000 && iv <= 600000)
		st->roam_cfg.roam_anti_pingpong_ms = (uint32_t)iv;
	if (json_get_int(buf, "roam_anti_pingpong_rssi", &iv) && iv >= -95 && iv <= -40)
		st->roam_cfg.roam_anti_pingpong_rssi = (int8_t)iv;
	if (json_get_int(buf, "roam_reject_backoff_ms", &iv) && iv >= 1000 && iv <= 600000)
		st->roam_cfg.roam_reject_backoff_ms = (uint32_t)iv;
	if (json_get_bool(buf, "roam_auto_steer", &bv))
		st->roam_cfg.roam_auto_steer = bv;
	if (json_get_bool(buf, "roam_force", &bv))
		st->roam_cfg.roam_force = bv;
	if (json_get_bool(buf, "fast_roam_offload", &bv))
		st->roam_cfg.fast_roam_offload = bv;
	if (json_get_bool(buf, "wps_gate_1905", &bv))
		st->wps_gate = bv;
	{
		const char *tp = strstr(buf, "\"trusted_ports\"");
		if (tp) {
			const char *lb = strchr(tp + 15, '[');
			const char *rb = lb ? strchr(lb, ']') : NULL;
			st->trusted_port_count = 0U;
			if (lb && rb) {
				const char *q = lb + 1;
				while (q < rb && st->trusted_port_count < 8U) {
					const char *qs = strchr(q, '"');
					const char *qe;
					size_t len;
					if (!qs || qs >= rb)
						break;
					qs++;
					qe = strchr(qs, '"');
					if (!qe || qe >= rb)
						break;
					len = (size_t)(qe - qs);
					if (len > 0U && len < sizeof(st->trusted_ports[0])) {
						memcpy(st->trusted_ports[st->trusted_port_count], qs, len);
						st->trusted_ports[st->trusted_port_count][len] = '\0';
						st->trusted_port_count++;
					}
					q = qe + 1;
				}
			}
		}
	}

	memset(&st->bh, 0, sizeof(st->bh));
	st->bh_policy = ZMESH_BH_MODE_WIRED;
	if (json_get_str(buf, "backhaul_policy", s, sizeof(s))) {
		st->bh.mode = strcmp(s, "auto") == 0 ? ZMESH_BH_MODE_AUTO :
			      strcmp(s, "wireless") == 0 ? ZMESH_BH_MODE_WIRELESS :
			      ZMESH_BH_MODE_WIRED;
		st->bh_policy = st->bh.mode;
	}
	if (json_get_int(buf, "backhaul_channel", &iv) && iv > 0 && iv <= 255)
		st->bh.channel = (uint8_t)iv;
	if (json_get_str(buf, "mesh_id", s, sizeof(s)))
		(void)snprintf(st->bh.mesh_id, sizeof(st->bh.mesh_id), "%.32s", s);
	if (json_get_str(buf, "mesh_key", s, sizeof(s)))
		(void)snprintf(st->bh.key, sizeof(st->bh.key), "%.63s", s);
	st->bh.present = st->bh.mode != ZMESH_BH_MODE_WIRED &&
			 zmesh_bh_channel_ok(st->bh.channel) && st->bh.mesh_id[0] &&
			 strlen(st->bh.key) >= 8U;
	if (st->bh.mode != ZMESH_BH_MODE_WIRED && !st->bh.present &&
	    (st->bh.mesh_id[0] || st->bh.key[0]))
		fprintf(stderr, "zmeshd: wireless backhaul not usable: channel %u has to be 36-48 or 149-165, the key 8 characters or longer\n",
			(unsigned)st->bh.channel);
	if (!st->bh.present)
		zmesh_wipe_secret(&st->bh, sizeof(st->bh));

	load_fronthaul_config(st, buf);
	load_node_radio_cfg(st, buf);
	/* The thresholds in the metric policy may be other ones now */
	for (n = 0U; n < ZMESH_MAX_NODES; ++n)
		st->roam.node_sched[n].policy_pushed = false;
	load_client_pins(&st->roam, buf);

	{
		size_t raw_len = strlen(buf);
		reload_mgmt_store_with_config(st, conf_path, buf, raw_len);
	}
	st->dp.fast_offload = st->roam_cfg.fast_roam_offload;
	zmeshd_roam_set_timing(&st->roam,
			       st->roam_cfg.roam_assoc_grace_ms,
			       st->roam_cfg.roam_accept_lock_ms,
			       st->roam_cfg.roam_weak_samples,
			       st->roam_cfg.roam_cooldown_enable,
			       st->roam_cfg.roam_cooldown_sec,
			       st->roam_cfg.roam_anti_pingpong,
			       st->roam_cfg.roam_anti_pingpong_ms,
			       st->roam_cfg.roam_anti_pingpong_rssi,
			       st->roam_cfg.roam_reject_backoff_ms);
	zmesh_wipe_secret(s, sizeof(s));
	zmesh_wipe_secret(buf, buf_sz);
	free(buf);
	return true;
}

ZMESHD_FUNC const char *band_name(uint8_t b)
{
	if (b == 0U) return "2.4G";
	if (b == 2U) return "6G";
	return "5G";
}

ZMESHD_FUNC void get_bridge_ipv4(const char *ifname, char out[46])
{
	int fd;
	struct ifreq ifr;
	struct sockaddr_in *sin;

	out[0] = '\0';
	if (!ifname || !ifname[0])
		return;
	fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0)
		return;
	memset(&ifr, 0, sizeof(ifr));
	(void)snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%.15s", ifname);
	if (ioctl(fd, SIOCGIFADDR, &ifr) == 0 && ifr.ifr_addr.sa_family == AF_INET) {
		sin = (struct sockaddr_in *)(void *)&ifr.ifr_addr;
		(void)inet_ntop(AF_INET, &sin->sin_addr, out, 46U);
	}
	(void)close(fd);
}

static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return 10 + (c - 'a');
	if (c >= 'A' && c <= 'F')
		return 10 + (c - 'A');
	return -1;
}

ZMESHD_FUNC size_t decode_hex(const char *hex, uint8_t *out, size_t out_cap)
{
	size_t i = 0U, n = 0U;

	if (!hex || !out)
		return 0U;
	while (hex[i] && hex[i + 1U] && n < out_cap) {
		int hi = hex_nibble(hex[i]);
		int lo = hex_nibble(hex[i + 1U]);
		if (hi < 0 || lo < 0)
			return 0U;
		out[n++] = (uint8_t)((hi << 4) | lo);
		i += 2U;
	}
	return n;
}

ZMESHD_FUNC void send_topo_query_to(struct zmeshd_state *st, const uint8_t dst_mac[6])
{
	uint8_t buf[128];
	size_t len = 0U;

	if (!st || !st->net.l2_active || !dst_mac)
		return;
	if (zmesh_1905_build_topo_query(buf, sizeof(buf), &len, ++st->mid_seq) == ZMESH_OK) {
		(void)zmeshd_net_send_l2(&st->net, dst_mac, ZMESH_ETH_P_1905, buf, len);
	}
}

static bool is_generic_model_name(const char *m)
{
	size_t len;

	if (!m || !m[0])
		return true;
	if (strncmp(m, "EasyMesh-", 9U) == 0 ||
	    strncmp(m, "agent:", 6U) == 0 ||
	    /* zte_oem 1905 frames: protocol version, not the device model */
	    strncmp(m, "ZTE-OEM-v", 9U) == 0 ||
	    strcmp(m, "ZMesh-Ext-v1") == 0)
		return true;
	len = strlen(m);
	if (len >= 6U && strcmp(m + len - 6U, "-Agent") == 0)
		return true;
	return false;
}

ZMESHD_FUNC int find_node_idx(const struct zmeshd_state *st, const uint8_t al_mac[6])
{
	size_t i;

	if (!st || !al_mac || zmesh_mac_is_zero(al_mac))
		return -1;
	for (i = 0U; i < st->node_count; ++i) {
		if (memcmp(st->nodes[i].al_mac, al_mac, 6U) == 0)
			return (int)i;
	}
	return -1;
}

/*
 * Stock ZTE slaves (MediaTek driver) announce the mobility domain "RT" and
 * cannot be told another one. A client only does a fast transition inside one
 * domain, so with such slaves in the mesh every AP uses theirs.
 */

ZMESHD_FUNC uint16_t zmeshd_ft_mdid(const struct zmeshd_state *st)
{
	if (st->zte_ft_used && st->roam_cfg.roam_11r_mode == ZMESH_11R_ON)
		return ZMESH_FT_MDID_ZTE;
	return st->roam_cfg.mobility_domain ? st->roam_cfg.mobility_domain : 0x5A4DU;
}

ZMESHD_FUNC bool node_is_zte_oem(const struct zmesh_node_ir *nd)
{
	return strcmp(nd->proto_id, "zte_oem") == 0;
}

/* Whether the APs of the node take a fast transition */
ZMESHD_FUNC bool node_has_11r(const struct zmeshd_state *st, const struct zmesh_node_ir *nd)
{
	return (nd->caps_mask & ZMESH_CAP_11R_FT) != 0U ||
	       strcmp(nd->proto_id, "owrt_ubus") == 0 ||
	       (st->zte_ft && node_is_zte_oem(nd));
}

/*
 * Forget what FT state node idx was last sent. zmeshd_reconcile_ft_state()
 * only sends FT_CONFIG when the wanted state differs from this cache, so it
 * must be cleared whenever the node may have lost the FT settings: a WSC M2
 * (an agent that reboots or re-enrols applies the M2 with 11r off, as M2 has
 * no 11r attribute), an agent dropping offline, or a fresh slot.
 */
ZMESHD_FUNC void ft_push_forget(struct zmeshd_state *st, size_t idx)
{
	if (!st || idx >= ZMESH_MAX_NODES)
		return;
	st->node_ft_pushed[idx] = -1;
	st->node_ft_mdid[idx]   = 0U;
}

/* Slot idx gets a new node: nothing of the one before may stay */
static void node_slot_init(struct zmeshd_state *st, size_t idx)
{
	size_t k;

	st->node_client_cnt[idx] = 0U;
	memset(&st->node_renew[idx], 0, sizeof(st->node_renew[idx]));
	memset(&st->node_ext[idx], 0, sizeof(st->node_ext[idx]));
	memset(&st->roam.node_sched[idx], 0, sizeof(st->roam.node_sched[idx]));
	for (k = 0U; k < ZMESH_ROAM_ADJ_SLOTS; ++k) {
		st->roam.adj_roam_weight[idx + 1U][k] = 0;
		st->roam.adj_roam_weight[k][idx + 1U] = 0;
	}
	ft_push_forget(st, idx);
}

/* Take node idx out of every array that is parallel to nodes[] */
ZMESHD_FUNC void node_slot_remove(struct zmeshd_state *st, size_t idx)
{
	size_t n = st->node_count - idx - 1U, k;

#define SLOT_MOVE(a) memmove(&(a)[idx], &(a)[idx + 1U], n * sizeof((a)[0]))
	if (n > 0U) {
		SLOT_MOVE(st->nodes);
		SLOT_MOVE(st->node_clients);
		SLOT_MOVE(st->node_client_cnt);
		SLOT_MOVE(st->node_ft_pushed);
		SLOT_MOVE(st->node_ft_mdid);
		SLOT_MOVE(st->node_renew);
		SLOT_MOVE(st->node_ext);
		SLOT_MOVE(st->roam.node_sched);
		/* Row and column 0 are this unit */
		memmove(&st->roam.adj_roam_weight[idx + 1U], &st->roam.adj_roam_weight[idx + 2U],
			n * sizeof(st->roam.adj_roam_weight[0]));
		for (k = 0U; k < ZMESH_ROAM_ADJ_SLOTS; ++k)
			memmove(&st->roam.adj_roam_weight[k][idx + 1U],
				&st->roam.adj_roam_weight[k][idx + 2U],
				n * sizeof(st->roam.adj_roam_weight[0][0]));
	}
#undef SLOT_MOVE
	st->node_count--;
	node_slot_init(st, st->node_count);
}

/* The node may have lost its 11k neighbours: push them again */
ZMESHD_FUNC void nr_push_forget(struct zmeshd_state *st, size_t idx)
{
	st->nodes[idx].nr_pushed_hash = 0U;
	st->nr_sync_pending = true;
	st->nr_dirty_since_ms = zmesh_mono_ms();
}

/* Another module has the node now: what the last one said does not count */
static void node_set_proto(struct zmeshd_state *st, size_t idx, const char *proto_id)
{
	struct zmesh_node_ir *nd = &st->nodes[idx];

	if (strcmp(nd->proto_id, proto_id) == 0)
		return;
	if (nd->proto_id[0]) {
		nd->caps_mask = 0U;
		memset(&st->node_ext[idx], 0, sizeof(st->node_ext[idx]));
	}
	(void)snprintf(nd->proto_id, sizeof(nd->proto_id), "%s", proto_id);
}

ZMESHD_FUNC int find_node_idx_by_host(const struct zmeshd_state *st, const char *host_str)
{
	size_t i;

	if (!st || !host_str || !host_str[0])
		return -1;
	for (i = 0U; i < st->node_count; ++i) {
		if (st->nodes[i].mgmt_ip[0] && strcmp(st->nodes[i].mgmt_ip, host_str) == 0)
			return (int)i;
	}
	return -1;
}

ZMESHD_FUNC bool host_is_node_unbound(void *host_ctx, const uint8_t al_mac[6])
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	uint64_t now_ms;
	size_t i;

	if (!st || !al_mac || zmesh_mac_is_zero(al_mac))
		return false;
	now_ms = zmesh_mono_ms();
	for (i = 0U; i < ZMESH_MAX_NODES; ++i) {
		if (!st->unbound[i].active)
			continue;
		if (now_ms >= st->unbound[i].until_ms) {
			st->unbound[i].active = false;
			continue;
		}
		if (memcmp(st->unbound[i].al_mac, al_mac, 6U) == 0)
			return true;
	}
	return false;
}

ZMESHD_FUNC void clear_node_unbound(struct zmeshd_state *st, const uint8_t al_mac[6])
{
	size_t i;

	if (!st || !al_mac)
		return;
	for (i = 0U; i < ZMESH_MAX_NODES; ++i) {
		if (st->unbound[i].active &&
		    memcmp(st->unbound[i].al_mac, al_mac, 6U) == 0)
			st->unbound[i].active = false;
	}
}

ZMESHD_FUNC void mark_node_unbound(struct zmeshd_state *st, const uint8_t al_mac[6])
{
	size_t i, slot = 0U;
	uint64_t now_ms = zmesh_mono_ms();

	if (!st || !al_mac || zmesh_mac_is_zero(al_mac))
		return;
	for (i = 0U; i < ZMESH_MAX_NODES; ++i) {
		if (st->unbound[i].active &&
		    memcmp(st->unbound[i].al_mac, al_mac, 6U) == 0) {
			st->unbound[i].until_ms = now_ms + ZMESH_UNBIND_HOLD_MS;
			return;
		}
	}
	for (i = 0U; i < ZMESH_MAX_NODES; ++i) {
		if (!st->unbound[i].active || now_ms >= st->unbound[i].until_ms) {
			slot = i;
			break;
		}
	}
	st->unbound[slot].active = true;
	memcpy(st->unbound[slot].al_mac, al_mac, 6U);
	st->unbound[slot].until_ms = now_ms + ZMESH_UNBIND_HOLD_MS;
}

ZMESHD_FUNC void set_node_cred(struct zmeshd_state *st,
			  const uint8_t al_mac[6],
			  const char *host_str,
			  uint16_t port,
			  const char *user,
			  const char *pass)
{
	size_t i, free_idx = ZMESH_MAX_NODES;

	if (!st)
		return;
	for (i = 0U; i < ZMESH_MAX_NODES; ++i) {
		if (!st->creds[i].used) {
			if (free_idx == ZMESH_MAX_NODES)
				free_idx = i;
			continue;
		}
		if ((al_mac && !zmesh_mac_is_zero(al_mac) &&
		     memcmp(st->creds[i].al_mac, al_mac, 6U) == 0) ||
		    (host_str && host_str[0] && st->creds[i].cred.host[0] &&
		     strcmp(st->creds[i].cred.host, host_str) == 0)) {
			free_idx = i;
			break;
		}
	}
	if (free_idx == ZMESH_MAX_NODES)
		free_idx = 0U;

	zmesh_wipe_secret(&st->creds[free_idx], sizeof(st->creds[free_idx]));
	st->creds[free_idx].used = true;
	if (al_mac)
		memcpy(st->creds[free_idx].al_mac, al_mac, 6U);
	if (host_str && host_str[0])
		(void)snprintf(st->creds[free_idx].cred.host,
			       sizeof(st->creds[free_idx].cred.host), "%s", host_str);
	st->creds[free_idx].cred.port = port ? port : 80U;
	(void)snprintf(st->creds[free_idx].cred.username,
		       sizeof(st->creds[free_idx].cred.username),
		       "%s", (user && user[0]) ? user : st->default_user);
	(void)snprintf(st->creds[free_idx].cred.password,
		       sizeof(st->creds[free_idx].cred.password),
		       "%s", pass ? pass : st->default_pass);
	st->creds[free_idx].cred.has_explicit = true;
}

ZMESHD_FUNC void wipe_node_cred(struct zmeshd_state *st,
			   const uint8_t al_mac[6],
			   const char *host_str)
{
	size_t i;

	if (!st)
		return;
	for (i = 0U; i < ZMESH_MAX_NODES; ++i) {
		if (!st->creds[i].used)
			continue;
		if ((al_mac && !zmesh_mac_is_zero(al_mac) &&
		     memcmp(st->creds[i].al_mac, al_mac, 6U) == 0) ||
		    (host_str && host_str[0] && st->creds[i].cred.host[0] &&
		     strcmp(st->creds[i].cred.host, host_str) == 0)) {
			zmesh_wipe_secret(&st->creds[i], sizeof(st->creds[i]));
		}
	}
}

ZMESHD_FUNC bool host_get_node_cred(void *host_ctx,
			       const uint8_t al_mac[6],
			       const char *mgmt_ip,
			       struct zmesh_node_cred *out)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	size_t i;

	if (!st || !out)
		return false;
	memset(out, 0, sizeof(*out));
	for (i = 0U; i < ZMESH_MAX_NODES; ++i) {
		if (!st->creds[i].used)
			continue;
		if ((al_mac && !zmesh_mac_is_zero(al_mac) &&
		     memcmp(st->creds[i].al_mac, al_mac, 6U) == 0) ||
		    (mgmt_ip && mgmt_ip[0] && st->creds[i].cred.host[0] &&
		     strcmp(st->creds[i].cred.host, mgmt_ip) == 0)) {
			*out = st->creds[i].cred;
			if (!out->host[0] && mgmt_ip && mgmt_ip[0])
				(void)snprintf(out->host, sizeof(out->host), "%s", mgmt_ip);
			return true;
		}
	}
	if (mgmt_ip && mgmt_ip[0]) {
		(void)snprintf(out->host, sizeof(out->host), "%s", mgmt_ip);
		out->port = 80U;
		(void)snprintf(out->username, sizeof(out->username), "%s",
			       st->default_user[0] ? st->default_user : "root");
		(void)snprintf(out->password, sizeof(out->password), "%s", st->default_pass);
		/* Global fallback must never trigger unsolicited passive-LLDP ubus logins. */
		out->has_explicit = false;
		return true;
	}
	return false;
}

static int proto_specificity_tier(const struct zmeshd_ir_ctx *ir, const char *proto_id)
{
	const struct zmeshd_ir_mod_entry *m;
	uint32_t caps;

	if (!ir || !proto_id || !proto_id[0])
		return -1;
	m = zmeshd_ir_find_module(ir, proto_id);
	if (!m || !m->desc)
		return 1;
	caps = m->desc->caps;
	if ((caps & ZMESH_MOD_CAP_ZMESH_EXT) != 0U)
		return 4;
	if ((caps & ZMESH_MOD_CAP_OEM_VENDOR) != 0U)
		return 3;
	if ((caps & ZMESH_MOD_CAP_OTA) != 0U)
		return 2;
	if ((caps & ZMESH_MOD_CAP_EASYMESH) != 0U)
		return 1;
	return 0;
}

static bool can_override_node_proto(const struct zmeshd_state *st,
				    const struct zmesh_node_ir *dst,
				    const char *new_proto)
{
	if (!new_proto || !new_proto[0])
		return false;
	if (!dst->proto_id[0] || strcmp(dst->proto_id, new_proto) == 0)
		return true;
	if (dst->encrypted_ready)
		return false;
	return proto_specificity_tier(&st->ir, new_proto) >=
	       proto_specificity_tier(&st->ir, dst->proto_id);
}

ZMESHD_FUNC int upsert_node_idx(struct zmeshd_state *st,
			   const struct zmesh_node_ir *in,
			   bool *is_new_out)
{
	int idx;

	if (is_new_out)
		*is_new_out = false;
	if (!st || !in || zmesh_mac_is_zero(in->al_mac) ||
	    (!zmesh_mac_is_zero(st->net.local_mac) &&
	     memcmp(in->al_mac, st->net.local_mac, 6U) == 0))
		return -1;
	if (host_is_node_unbound(st, in->al_mac)) {
		if (zmesh_mono_ms() < st->pair_until_ms)
			clear_node_unbound(st, in->al_mac);
		else
			return -1;
	}
	idx = find_node_idx(st, in->al_mac);
	if (idx >= 0) {
		struct zmesh_node_ir *dst = &st->nodes[idx];
		if (in->name[0])
			(void)snprintf(dst->name, sizeof(dst->name), "%s", in->name);
		if (in->vendor[0])
			(void)snprintf(dst->vendor, sizeof(dst->vendor), "%s", in->vendor);
		if (in->model[0] && (!dst->model[0] || !is_generic_model_name(in->model)))
			(void)snprintf(dst->model, sizeof(dst->model), "%s", in->model);
		if (in->serial_number[0])
			(void)snprintf(dst->serial_number, sizeof(dst->serial_number), "%s",
				       in->serial_number);
		if (can_override_node_proto(st, dst, in->proto_id))
			node_set_proto(st, (size_t)idx, in->proto_id);
		if (in->profile_id[0])
			(void)snprintf(dst->profile_id, sizeof(dst->profile_id), "%s", in->profile_id);
		if (in->rssi_offset_db != 0)
			dst->rssi_offset_db = in->rssi_offset_db;
		else if (dst->profile_id[0] && dst->rssi_offset_db == 0) {
			const struct zmesh_device_profile *pf =
				zmeshd_ir_find_profile(&st->ir, dst->profile_id);
			if (pf)
				dst->rssi_offset_db = pf->rssi_offset_db;
		}
		if (in->mgmt_ip[0] &&
		    (!dst->mgmt_ip[0] ||
		     (strncmp(dst->mgmt_ip, "unix:", 5U) != 0 &&
		      !(dst->encrypted_ready && strcmp(dst->proto_id, "owrt_ubus") == 0 &&
			strchr(dst->mgmt_ip, ':') == NULL))))
			(void)snprintf(dst->mgmt_ip, sizeof(dst->mgmt_ip), "%s", in->mgmt_ip);
		if (in->fw_ver[0])
			(void)snprintf(dst->fw_ver, sizeof(dst->fw_ver), "%s", in->fw_ver);
		if (in->hw_ver[0])
			(void)snprintf(dst->hw_ver, sizeof(dst->hw_ver), "%s", in->hw_ver);
		if (in->eth_layout[0])
			(void)snprintf(dst->eth_layout, sizeof(dst->eth_layout), "%s", in->eth_layout);
		if (in->tx_status[0])
			(void)snprintf(dst->tx_status, sizeof(dst->tx_status), "%s", in->tx_status);
		dst->role = in->role;
		/* Only the node itself knows; other frames say wired */
		if (in->link_tier != 0U)
			dst->link_tier = in->link_tier;
		if (dst->link_tier != 0U) {
			dst->backhaul = (zmesh_backhaul_tier_t)(dst->link_tier - 1U);
		} else if (!(in->backhaul == ZMESH_LINK_WIRED &&
			     dst->backhaul == ZMESH_LINK_WIFI_4ADDR)) {
			/* Keep FDB-detected 4-addr WDS wireless backhaul until FDB sees wired again */
			dst->backhaul = in->backhaul;
		}
		if (in->hops > 0U)
			dst->hops = in->hops;
		if (in->link_rssi_dbm < 0)
			dst->link_rssi_dbm = in->link_rssi_dbm;
		if (in->link_tx_mbps > 0U)
			dst->link_tx_mbps = in->link_tx_mbps;
		if (in->link_rx_mbps > 0U)
			dst->link_rx_mbps = in->link_rx_mbps;
		dst->caps_mask |= in->caps_mask;
		if (in->ext_caps != 0U)
			dst->ext_caps = in->ext_caps;
		if (in->light_state >= 0)
			dst->light_state = in->light_state;
		dst->ssh_managed = dst->ssh_managed || in->ssh_managed;
		dst->encrypted_ready = dst->encrypted_ready || in->encrypted_ready;
		dst->online = true;
		dst->rx_packets++;
		dst->last_seen_ms = zmesh_mono_ms();
		if (in->radio_count > 0U && !st->node_ext[idx].radio_state) {
			uint8_t r;
			for (r = 0U; r < in->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
				const struct zmesh_radio_ir *sr = &in->radios[r];
				struct zmesh_radio_ir *dr = NULL;
				uint8_t k;
				for (k = 0U; k < dst->radio_count && k < ZMESH_MAX_RADIOS; ++k) {
					if ((!zmesh_mac_is_zero(sr->ruid) &&
					     memcmp(dst->radios[k].ruid, sr->ruid, 6U) == 0) ||
					    (zmesh_mac_is_zero(sr->ruid) && dst->radios[k].band == sr->band &&
					     dst->radios[k].subband == sr->subband)) {
						dr = &dst->radios[k];
						break;
					}
				}
				if (!dr && dst->radio_count < ZMESH_MAX_RADIOS) {
					dr = &dst->radios[dst->radio_count++];
					*dr = *sr;
					if (dr->band == 0U && dr->channel > 14U)
						dr->band = 1U;
					continue;
				}
				if (dr) {
					dr->present = true;
					if (sr->band != 0U || dr->channel <= 14U)
						dr->band = sr->band;
					if (!zmesh_mac_is_zero(sr->ruid))
						memcpy(dr->ruid, sr->ruid, 6U);
					if (!zmesh_mac_is_zero(sr->bssid)) {
						memcpy(dr->bssid, sr->bssid, 6U);
						if (sr->bssid_verified)
							dr->bssid_verified = true;
					}
					/* A measured value also when it is 0, see zmesh_radio_ir.valid */
					if (sr->channel > 0U || (sr->valid & ZMESH_RV_CHANNEL) != 0U)
						dr->channel = sr->channel;
					if (dr->band == 0U && dr->channel > 14U)
						dr->band = 1U;
					if (sr->eht_capable || strncmp(sr->htmode, "EHT", 3U) == 0)
						dr->eht_capable = true;
					if (sr->bw_mhz > 0U || (sr->valid & ZMESH_RV_BW) != 0U) {
						uint16_t w = 0U;
						uint8_t gen = 0U;

						/* A frame without the generation leaves it as it is */
						if (!sr->htmode[0] && sr->bw_mhz != dr->bw_mhz &&
						    zmesh_htmode_parse(dr->htmode, &gen, &w))
							zmesh_htmode_format(dr->htmode, gen, sr->bw_mhz);
						dr->bw_mhz = sr->bw_mhz;
					}
					if (sr->htmode[0] && strcmp(sr->htmode, "auto") != 0) {
						const char *s_pfx = (strncmp(sr->htmode, "EHT", 3U) == 0) ? "EHT" :
								    ((strncmp(sr->htmode, "VHT", 3U) == 0) ? "VHT" :
								    ((strncmp(sr->htmode, "HE", 2U) == 0) ? "HE" :
								    ((strncmp(sr->htmode, "HT", 2U) == 0) ? "HT" : NULL)));
						const char *d_pfx = (strncmp(dr->htmode, "EHT", 3U) == 0) ? "EHT" :
								    ((strncmp(dr->htmode, "VHT", 3U) == 0) ? "VHT" :
								    ((strncmp(dr->htmode, "HE", 2U) == 0) ? "HE" :
								    ((strncmp(dr->htmode, "HT", 2U) == 0) ? "HT" : NULL)));
						uint8_t s_src = sr->htmode_src ? sr->htmode_src :
								((s_pfx && strcmp(s_pfx, "HE") != 0) ? 2U : 1U);
						uint8_t d_src = dr->htmode_src ? dr->htmode_src :
								((d_pfx && strcmp(d_pfx, "HE") != 0) ? 2U : 1U);

						if (s_src >= d_src || !dr->htmode[0] || strcmp(dr->htmode, "auto") == 0) {
							(void)snprintf(dr->htmode, sizeof(dr->htmode), "%s", sr->htmode);
							dr->htmode_src = s_src;
						} else if (d_pfx && sr->bw_mhz > 0U) {
							(void)snprintf(dr->htmode, sizeof(dr->htmode), "%s%u",
								       d_pfx, (unsigned)sr->bw_mhz);
						}
					}
					if (sr->txpower != 0 || (sr->valid & ZMESH_RV_TXPOWER) != 0U)
						dr->txpower = sr->txpower;
					if ((sr->valid & ZMESH_RV_STATE) != 0U) {
						dr->up = sr->up;
						dr->disabled = sr->disabled;
					}
					if (sr->sta_count > 0U || (sr->valid & ZMESH_RV_STA) != 0U)
						dr->sta_count = sr->sta_count;
					dr->valid |= sr->valid;
					if (sr->subband != 0U)
						dr->subband = sr->subband;
					if (sr->modes != 0U)
						dr->modes = sr->modes;
					if (sr->chans != 0U)
						dr->chans = sr->chans;
					if (sr->cfg_known) {
						dr->cfg_known = true;
						dr->cfg_channel = sr->cfg_channel;
						memcpy(dr->cfg_htmode, sr->cfg_htmode, sizeof(dr->cfg_htmode));
						dr->cfg_txpower = sr->cfg_txpower;
						dr->cfg_err = sr->cfg_err;
					}
					if (sr->power_level[0])
						(void)snprintf(dr->power_level, sizeof(dr->power_level), "%s", sr->power_level);
					if (sr->txpower_label[0])
						(void)snprintf(dr->txpower_label, sizeof(dr->txpower_label), "%s", sr->txpower_label);
					if (sr->ssid[0])
						(void)snprintf(dr->ssid, sizeof(dr->ssid), "%s", sr->ssid);
					if (sr->chan_util_pct > 0U || (sr->valid & ZMESH_RV_UTIL) != 0U)
						dr->chan_util_pct = sr->chan_util_pct;
				}
			}
		}
		if (in->port_count > 0U) {
			uint8_t p;
			dst->port_count = in->port_count;
			for (p = 0U; p < in->port_count && p < ZMESH_MAX_PORTS; ++p)
				dst->ports[p] = in->ports[p];
		}
		return idx;
	}
	if (st->node_count >= ZMESH_MAX_NODES)
		return -1;
	st->nodes[st->node_count] = *in;
	st->nodes[st->node_count].online = true;
	st->nodes[st->node_count].rx_packets = 1U;
	st->nodes[st->node_count].last_seen_ms = zmesh_mono_ms();
	node_slot_init(st, st->node_count);
	if (is_new_out)
		*is_new_out = true;
	return (int)(st->node_count++);
}

/* ---- Non-blocking roam.d Hook Engine (FG-ZRM-01) ---- */

ZMESHD_FUNC void reap_roam_hooks(struct zmeshd_state *st)
{
	size_t i;
	int status = 0;
	pid_t r;

	if (!st)
		return;
	/* Reap all exited children (roam.d hooks and async sync-local-wifi) */
	while ((r = waitpid(-1, &status, WNOHANG)) > 0) {
		for (i = 0U; i < ZMESH_MAX_HOOK_PROCS; ++i) {
			if (st->hook_pids[i] == r)
				st->hook_pids[i] = 0;
		}
	}
	if (r < 0 && errno == ECHILD) {
		for (i = 0U; i < ZMESH_MAX_HOOK_PROCS; ++i)
			st->hook_pids[i] = 0;
	}
}

ZMESH_NOINLINE
ZMESHD_FUNC int run_roam_hooks(struct zmeshd_state *st,
			  const char *sta_mac, const char *dst_bssid,
			  const char *old_ifname, const char *new_ifname)
{
	DIR *dir;
	struct dirent *de;
	int executed = 0;
	const char *dst_s = dst_bssid ? dst_bssid : "";
	const char *old_s = old_ifname ? old_ifname : "";
	const char *new_s = new_ifname ? new_ifname : "";

	if (!st || !st->hook_dir[0] || !sta_mac || !sta_mac[0])
		return 0;

	reap_roam_hooks(st);
	dir = opendir(st->hook_dir);
	if (!dir)
		return 0;

	while ((de = readdir(dir)) != NULL) {
		char full[320];
		struct stat sb;
		size_t slot = ZMESH_MAX_HOOK_PROCS, k;
		pid_t pid;

		if (de->d_name[0] == '.')
			continue;
		if (snprintf(full, sizeof(full), "%s/%s", st->hook_dir, de->d_name) >=
		    (int)sizeof(full))
			continue;
		if (stat(full, &sb) != 0 || !S_ISREG(sb.st_mode) || (sb.st_mode & 0111) == 0)
			continue;

		reap_roam_hooks(st);
		for (k = 0U; k < ZMESH_MAX_HOOK_PROCS; ++k) {
			if (st->hook_pids[k] <= 0) {
				slot = k;
				break;
			}
		}
		if (slot == ZMESH_MAX_HOOK_PROCS) {
			st->hook_drops++;
			break;
		}

		pid = fork();
		if (pid == 0) {
			char *argv[5];
			(void)signal(SIGINT, SIG_DFL);
			(void)signal(SIGTERM, SIG_DFL);
			(void)signal(SIGPIPE, SIG_DFL);
			(void)setenv("ZMESH_STA_MAC", sta_mac, 1);
			(void)setenv("ZMESH_DST_BSSID", dst_s, 1);
			(void)setenv("ZMESH_OLD_IFNAME", old_s, 1);
			(void)setenv("ZMESH_NEW_IFNAME", new_s, 1);
			(void)setenv("ZMESH_BRIDGE", st->bridge, 1);
			(void)setenv("ZMESH_IFNAME", old_s, 1);
			argv[0] = full;
			argv[1] = (char *)sta_mac;
			argv[2] = (char *)dst_s;
			argv[3] = st->bridge;
			argv[4] = NULL;
			execv(full, argv);
			_exit(127);
		} else if (pid > 0) {
			int st_code = 0;
			if (waitpid(pid, &st_code, WNOHANG) == 0)
				st->hook_pids[slot] = pid;
			executed++;
		}
	}
	(void)closedir(dir);
	return executed;
}

/* ---- Vendor-agnostic zmesh_mod_host_api callbacks ---- */

ZMESHD_FUNC int host_send_l2(void *host_ctx, const uint8_t dst_mac[6], uint16_t ethertype,
			const uint8_t *payload, size_t len)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;

	if (!st)
		return (int)ZMESH_ERR_INVAL;
	return (int)zmeshd_net_send_l2(&st->net, dst_mac, ethertype, payload, len);
}

ZMESHD_FUNC int host_send_cmdu_frag(void *host_ctx, const uint8_t dst_mac[6],
			       uint16_t msg_type, uint16_t mid, uint8_t flags,
			       const uint8_t *tlv_buf, size_t tlv_len)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	size_t effective_len = tlv_len;
	size_t off = 0U, tlv_rem = 0U;
	uint8_t fid = 0U;

	if (!st || !dst_mac || (!tlv_buf && tlv_len > 0U))
		return (int)ZMESH_ERR_INVAL;

	if (tlv_buf && tlv_len >= 3U) {
		size_t p = 0U;
		while (p + 3U <= tlv_len) {
			uint8_t t = tlv_buf[p];
			uint16_t tl = (uint16_t)(((uint16_t)tlv_buf[p + 1U] << 8) |
						 (uint16_t)tlv_buf[p + 2U]);
			if (t == ZMESH_TLV_EOM && tl == 0U) {
				effective_len = p;
				break;
			}
			if (p + 3U + (size_t)tl > tlv_len)
				break;
			p += 3U + (size_t)tl;
		}
	}

	do {
		size_t rem = effective_len - off;
		size_t chunk = rem;
		bool is_last;
		uint8_t fflags;
		uint8_t *frame = st->tx_frag_buf;
		zmesh_err_t rc;

		if (rem > ZMESH_1905_FRAG_MAX) {
			if (tlv_rem >= ZMESH_1905_FRAG_MAX) {
				chunk = ZMESH_1905_FRAG_MAX;
				tlv_rem -= chunk;
			} else {
				size_t scan = tlv_rem;
				size_t last_tlv_end = tlv_rem;
				tlv_rem = 0U;

				while (scan + 3U <= rem && scan <= ZMESH_1905_FRAG_MAX) {
					uint16_t tl = (uint16_t)(
						((uint16_t)tlv_buf[off + scan + 1U] << 8) |
						(uint16_t)tlv_buf[off + scan + 2U]);
					size_t next = scan + 3U + (size_t)tl;
					if (next <= ZMESH_1905_FRAG_MAX && next <= rem) {
						last_tlv_end = next;
						scan = next;
					} else {
						break;
					}
				}
				if (last_tlv_end > 0U) {
					chunk = last_tlv_end;
				} else {
					uint16_t tl = (uint16_t)(
						((uint16_t)tlv_buf[off + 1U] << 8) |
						(uint16_t)tlv_buf[off + 2U]);
					size_t tlv_total = 3U + (size_t)tl;
					chunk = ZMESH_1905_FRAG_MAX;
					if (tlv_total > chunk && tlv_total <= rem)
						tlv_rem = tlv_total - chunk;
					else
						tlv_rem = rem - chunk;
				}
			}
		} else {
			tlv_rem = 0U;
		}

		is_last = (off + chunk >= effective_len);
		if (!is_last && fid == 255U)
			return (int)ZMESH_ERR_NOSPC;
		fflags = is_last ? (uint8_t)(flags | ZMESH_1905_FLAG_LAST_FRAG)
				 : (uint8_t)(flags & (uint8_t)(~ZMESH_1905_FLAG_LAST_FRAG));

		frame[0] = 0x00U;
		frame[1] = 0x00U;
		frame[2] = (uint8_t)((msg_type >> 8) & 0xFFU);
		frame[3] = (uint8_t)(msg_type & 0xFFU);
		frame[4] = (uint8_t)((mid >> 8) & 0xFFU);
		frame[5] = (uint8_t)(mid & 0xFFU);
		frame[6] = fid;
		frame[7] = fflags;
		if (chunk > 0U)
			memcpy(frame + ZMESH_1905_HDR_LEN, tlv_buf + off, chunk);
		frame[ZMESH_1905_HDR_LEN + chunk] = ZMESH_TLV_EOM;
		frame[ZMESH_1905_HDR_LEN + chunk + 1U] = 0x00U;
		frame[ZMESH_1905_HDR_LEN + chunk + 2U] = 0x00U;

		rc = zmeshd_net_send_l2(&st->net, dst_mac, ZMESH_ETH_P_1905,
					frame, ZMESH_1905_HDR_LEN + chunk + 3U);
		if (rc != ZMESH_OK)
			return (int)rc;

		off += chunk;
		fid++;
	} while (off < effective_len);

	return (int)ZMESH_OK;
}

ZMESHD_FUNC struct zmesh_node_ir *host_find_node(void *host_ctx, const uint8_t al_mac[6])
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	int idx = find_node_idx(st, al_mac);

	return (idx >= 0) ? &st->nodes[idx] : NULL;
}

ZMESHD_FUNC struct zmesh_node_ir *host_find_or_add_node(void *host_ctx,
						   const uint8_t al_mac[6],
						   const char *proto_id)
{
	struct zmeshd_state *st = (struct zmeshd_state *)host_ctx;
	struct zmesh_node_ir *nd;
	int idx;

	if (!st || !al_mac || zmesh_mac_is_zero(al_mac))
		return NULL;
	if (host_is_node_unbound(st, al_mac)) {
		if (zmesh_mono_ms() < st->pair_until_ms)
			clear_node_unbound(st, al_mac);
		else
			return NULL;
	}
	idx = find_node_idx(st, al_mac);
	if (idx >= 0) {
		nd = &st->nodes[idx];
		if (can_override_node_proto(st, nd, proto_id))
			node_set_proto(st, (size_t)idx, proto_id);
		nd->online = true;
		nd->rx_packets++;
		nd->last_seen_ms = zmesh_mono_ms();
		return nd;
	}
	if (st->node_count >= ZMESH_MAX_NODES)
		return NULL;
	nd = &st->nodes[st->node_count];
	memset(nd, 0, sizeof(*nd));
	memcpy(nd->al_mac, al_mac, 6U);
	if (proto_id && proto_id[0])
		(void)snprintf(nd->proto_id, sizeof(nd->proto_id), "%s", proto_id);
	nd->role = ZMESH_ROLE_AGENT;
	nd->light_state = -1;
	nd->online = true;
	nd->rx_packets = 1U;
	nd->last_seen_ms = zmesh_mono_ms();
	node_slot_init(st, st->node_count);
	st->node_count++;
	return nd;
}

