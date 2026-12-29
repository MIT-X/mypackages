/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zmesh_reconcile.c — Six-Domain Three-State Anti-Oscillation Device-Shadow
 *                     Reconciler for Enterprise AC v3.1 (FG-AC-01..10).
 *
 * Strictly POSIX C11, zero external libraries, zero floating-point types.
 * Uses off-stack scratch buffers in `struct zmeshd_state` so every function
 * frame stays <= 640 B on AArch64 GCC 14.3.0 -Os.
 */
#include "zmesh_reconcile.h"
#include "zmesh_wire_defs.h"
#include "zmeshd_internal.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef ZMESH_CAP_8021Q_VAP
#define ZMESH_CAP_8021Q_VAP  (1U << 9)
#endif
#ifndef ZMESH_CAP_PORT_VLAN
#define ZMESH_CAP_PORT_VLAN  (1U << 10)
#endif
#ifndef ZMESH_CAP_QOS_LIMIT
#define ZMESH_CAP_QOS_LIMIT  (1U << 11)
#endif

static const uint32_t k_retry_backoff_ms[5] = {
	2000U, 5000U, 15000U, 45000U, 180000U
};

static uint32_t crc32_step(uint32_t crc, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	size_t i;
	int b;

	for (i = 0U; i < len; ++i) {
		crc ^= (uint32_t)p[i];
		for (b = 0; b < 8; ++b)
			crc = (crc & 1U) ? ((crc >> 1) ^ 0xEDB88320U) : (crc >> 1);
	}
	return crc;
}

static uint32_t crc32_u8(uint32_t crc, uint8_t v)
{
	return crc32_step(crc, &v, 1U);
}

static uint32_t crc32_u16(uint32_t crc, uint16_t v)
{
	uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)(v & 0xFFU) };
	return crc32_step(crc, b, 2U);
}

static uint32_t crc32_u32(uint32_t crc, uint32_t v)
{
	uint8_t b[4] = {
		(uint8_t)(v >> 24), (uint8_t)(v >> 16),
		(uint8_t)(v >> 8),  (uint8_t)(v & 0xFFU)
	};
	return crc32_step(crc, b, 4U);
}

static uint32_t crc32_str(uint32_t crc, const char *s)
{
	size_t len = s ? strlen(s) : 0U;
	crc = crc32_step(crc, s ? s : "", len);
	return crc32_u8(crc, 0U);
}

static uint32_t crc32_finish_nonzero(uint32_t crc)
{
	crc ^= 0xFFFFFFFFU;
	return crc ? crc : 1U;
}

static const char *reconcile_err_str(zmesh_err_t rc)
{
	switch (rc) {
	case ZMESH_OK:              return "";
	case ZMESH_ERR_UNSUPPORTED: return "unsupported_by_proto";
	case ZMESH_ERR_INVAL:       return "invalid_config";
	case ZMESH_ERR_CHANNEL:     return "channel_unsupported";
	case ZMESH_ERR_MODE:        return "htmode_unsupported";
	case ZMESH_ERR_AUTH:        return "auth_failed";
	case ZMESH_ERR_NOT_READY:   return "caps_not_ready";
	default:                    return "io_retry";
	}
}

bool zmesh_node_supports_tagged_vlan(const struct zmesh_node_ir *nd,
				     uint32_t ext_caps,
				     char *reason_out,
				     size_t reason_sz)
{
	if (reason_out && reason_sz > 0U)
		reason_out[0] = '\0';
	if (!nd) {
		if (reason_out && reason_sz > 0U)
			(void)snprintf(reason_out, reason_sz, "no_node");
		return false;
	}

	/* FG-AC-03: Non-4Addr wireless backhaul (3-Addr MAT / L2TUN) drops 802.1Q tags */
	if (nd->backhaul == ZMESH_LINK_WIFI_MTK_IE ||
	    nd->backhaul == ZMESH_LINK_L2TUN) {
		if (reason_out && reason_sz > 0U)
			(void)snprintf(reason_out, reason_sz, "backhaul_no_vlan");
		return false;
	}
	if (nd->backhaul == ZMESH_LINK_80211S &&
	    (nd->caps_mask & ZMESH_CAP_8021Q_VAP) == 0U &&
	    (ext_caps & ZMESH_EXT_CAP_AC_VAP_VLAN) == 0U) {
		if (reason_out && reason_sz > 0U)
			(void)snprintf(reason_out, reason_sz, "backhaul_no_vlan");
		return false;
	}

	/* FG-AC-01 / FG-AC-02 / FG-AC-06: Honest protocol capability gating */
	if ((nd->caps_mask & ZMESH_CAP_8021Q_VAP) != 0U)
		return true;

	if (strcmp(nd->proto_id, "zmesh_ext") == 0) {
		if ((ext_caps & ZMESH_EXT_CAP_MIWIFI_BACKEND) != 0U &&
		    (ext_caps & ZMESH_EXT_CAP_AC_VAP_VLAN) == 0U) {
			if (reason_out && reason_sz > 0U)
				(void)snprintf(reason_out, reason_sz, "miwifi_no_vlan");
			return false;
		}
		if ((ext_caps & ZMESH_EXT_CAP_AC_VAP_VLAN) != 0U || ext_caps != 0U)
			return true;
		/* Newly pre-enrolled zmesh_ext OpenWrt agent */
		return true;
	}
	if (strcmp(nd->proto_id, "owrt_ubus") == 0)
		return true;

	if (strcmp(nd->proto_id, "easymesh") == 0) {
		/* EasyMesh R1 (Profile-1) lacks TLV 0xB5/0xB6 Traffic Separation */
		if (reason_out && reason_sz > 0U)
			(void)snprintf(reason_out, reason_sz, "easymesh_r1_no_vlan");
		return false;
	}

	if (reason_out && reason_sz > 0U)
		(void)snprintf(reason_out, reason_sz, "proto_no_vlan");
	return false;
}

static bool node_supports_ft_11r(const struct zmeshd_state *st,
				 const struct zmesh_node_ir *nd,
				 const struct zmesh_wlan_profile *prof)
{
	bool is_whitebox;

	if (!prof || prof->roam_11r_mode == ZMESH_11R_OFF)
		return false;
	if ((prof->akm_mask & (ZMESH_AKM_OPEN | ZMESH_AKM_OWE)) != 0U)
		return false;
	if (!nd)
		return (prof->roam_11r_mode == ZMESH_11R_ON) ? true : st->effective_11r;

	is_whitebox = (strcmp(nd->proto_id, "zmesh_ext") == 0 ||
		       strcmp(nd->proto_id, "owrt_ubus") == 0);
	if (strcmp(nd->proto_id, "zte_oem") == 0)
		return st->zte_ft && (prof->akm_mask == ZMESH_AKM_PSK2) && (prof->vlan_id == 0U);
	if (!is_whitebox && (nd->caps_mask & ZMESH_CAP_11R_FT) == 0U)
		return false;
	if (prof->roam_11r_mode == ZMESH_11R_ON)
		return true;
	return st->effective_11r;
}

static void build_effective_rcfg(const struct zmeshd_state *st,
				 const struct zmesh_ac_store *ac,
				 const uint8_t *al_mac,
				 const struct zmesh_node_desired *desired,
				 struct zmesh_node_plan *plan)
{
	static const uint8_t slots[ZMESH_MAX_RADIO_CFG][2] = {
		{ 0U, 0U }, { 1U, 0U }, { 1U, 1U }, { 2U, 0U }
	};
	uint8_t bands_off = (uint8_t)(ac->global_bands_off | st->bands_off);
	const struct zmesh_radio_cfg_ir *src = NULL;
	uint8_t src_cnt = 0U, s, i;

	if (desired && desired->rcfg_count > 0U) {
		src = desired->rcfg;
		src_cnt = desired->rcfg_count;
	} else if (al_mac) {
		size_t k;
		for (k = 0U; k < st->node_rcfg_count; ++k) {
			if (memcmp(st->node_rcfg[k].al_mac, al_mac, 6U) == 0) {
				src = st->node_rcfg[k].r;
				src_cnt = st->node_rcfg[k].count;
				break;
			}
		}
	}

	plan->rcfg_count = 0U;
	for (s = 0U; s < ZMESH_MAX_RADIO_CFG; ++s) {
		uint8_t band = slots[s][0], sub = slots[s][1];
		const struct zmesh_radio_cfg_ir *found = NULL;
		bool force_off = ((bands_off & (1U << band)) != 0U);

		for (i = 0U; src && i < src_cnt; ++i) {
			if (src[i].band == band && src[i].subband == sub && src[i].set != 0U) {
				found = &src[i];
				break;
			}
		}
		if (!found && !force_off)
			continue;
		if (plan->rcfg_count >= ZMESH_MAX_RADIO_CFG)
			break;
		if (found) {
			plan->rcfg[plan->rcfg_count] = *found;
		} else {
			memset(&plan->rcfg[plan->rcfg_count], 0,
			       sizeof(plan->rcfg[plan->rcfg_count]));
			plan->rcfg[plan->rcfg_count].band = band;
			plan->rcfg[plan->rcfg_count].subband = sub;
		}
		if (force_off) {
			plan->rcfg[plan->rcfg_count].disabled = true;
			plan->rcfg[plan->rcfg_count].set |= ZMESH_SET_DISABLED;
		}
		plan->rcfg_count++;
	}
}

ZMESH_NOINLINE
void zmesh_reconcile_build_node_plan(const struct zmeshd_state *st,
				     const struct zmesh_node_ir *nd,
				     uint32_t ext_caps,
				     struct zmesh_node_plan *plan)
{
	const struct zmesh_ac_store *ac;
	const uint8_t *al_mac = nd ? nd->al_mac : (st ? st->net.local_mac : NULL);
	char vlan_reason[40] = "";
	bool can_vlan;
	uint8_t gi;

	if (!plan)
		return;
	memset(plan, 0, sizeof(*plan));
	if (!st || !st->mgmt || !st->mgmt->active)
		return;

	ac = st->mgmt->active;
	plan->group = zmesh_mgmt_group_for_node(ac, al_mac);
	plan->desired = al_mac ? zmesh_mgmt_find_desired(ac, al_mac) : NULL;
	can_vlan = nd ? zmesh_node_supports_tagged_vlan(nd, ext_caps,
							vlan_reason, sizeof(vlan_reason))
		      : true; /* Local controller always supports bridge-vlan */

	/* 1. Expand group profiles -> Effective VAP Plan */
	if (plan->group) {
		for (gi = 0U; gi < plan->group->profile_count &&
		     plan->vap_count < ZMESH_AC_MAX_PROFILES; ++gi) {
			uint8_t pidx = plan->group->profile_indices[gi];
			const struct zmesh_wlan_profile *p;
			struct zmesh_effective_vap *ev;

			if (pidx >= ac->profile_count)
				continue;
			p = &ac->profiles[pidx];
			if (!p->enabled || !p->ssid[0])
				continue;
			/* Skip untouched factory default "ZMesh" with empty passphrase */
			if (nd && p->passphrase[0] == '\0' &&
			    (p->akm_mask & ZMESH_AKM_OPEN) == 0U &&
			    strcmp(p->ssid, "ZMesh") == 0)
				continue;

			if (p->vlan_id >= 2U && !can_vlan) {
				plan->vap_degraded = true;
				if (!p->legacy_l2_ok) {
					(void)snprintf(plan->vap_degrade_reason,
						       sizeof(plan->vap_degrade_reason),
						       "%s", vlan_reason[0] ? vlan_reason : "proto_no_vlan");
					continue;
				}
				(void)snprintf(plan->vap_degrade_reason,
					       sizeof(plan->vap_degrade_reason),
					       "legacy_l2_downgrade");
			}

			ev = &plan->vaps[plan->vap_count++];
			memset(ev, 0, sizeof(*ev));
			ev->prof = p;
			ev->vlan_id = (p->vlan_id >= 2U && can_vlan) ? p->vlan_id : 0U;
			ev->l2_isolate = p->l2_isolate || (p->vlan_id >= 2U && !can_vlan);
			ev->degraded = (p->vlan_id >= 2U && !can_vlan);
			ev->derived_mdid = p->derived_mdid;
			ev->ft_11r_en = node_supports_ft_11r(st, nd, p);
		}
	}

	if (plan->vap_count > 0U) {
		uint32_t crc = 0xFFFFFFFFU;
		uint8_t k;
		crc = crc32_u8(crc, ac->wifi5_compat ? 1U : 0U);
		crc = crc32_u16(crc, ac->beacon_int_ms);
		for (k = 0U; k < plan->vap_count; ++k) {
			const struct zmesh_effective_vap *ev = &plan->vaps[k];
			const struct zmesh_wlan_profile *p = ev->prof;
			crc = crc32_str(crc, p->id);
			crc = crc32_str(crc, p->ssid);
			crc = crc32_str(crc, p->passphrase);
			crc = crc32_u8(crc, p->akm_mask);
			crc = crc32_u16(crc, ev->vlan_id);
			crc = crc32_u8(crc, p->band_mask);
			crc = crc32_u8(crc, (uint8_t)((p->hidden ? 1U : 0U) |
						      (ev->l2_isolate ? 2U : 0U) |
						      (p->roam_11k ? 4U : 0U) |
						      (p->roam_11v ? 8U : 0U)));
		}
		plan->hashes[ZMESH_DOM_VAP_PLAN] = crc32_finish_nonzero(crc);
	} else if (plan->vap_degraded) {
		uint32_t crc = crc32_str(0xFFFFFFFFU, "DEGRADED_VAP_EMPTY");
		crc = crc32_str(crc, plan->vap_degrade_reason);
		plan->hashes[ZMESH_DOM_VAP_PLAN] = crc32_finish_nonzero(crc);
	}

	/* 2. Effective Radio Config Domain */
	build_effective_rcfg(st, ac, al_mac, plan->desired, plan);
	if (plan->rcfg_count > 0U) {
		uint32_t crc = 0xFFFFFFFFU;
		uint8_t r;
		for (r = 0U; r < plan->rcfg_count; ++r) {
			const struct zmesh_radio_cfg_ir *rc = &plan->rcfg[r];
			crc = crc32_u8(crc, rc->band);
			crc = crc32_u8(crc, rc->subband);
			crc = crc32_u8(crc, rc->set);
			crc = crc32_u8(crc, rc->channel);
			crc = crc32_str(crc, rc->htmode);
			crc = crc32_u8(crc, (uint8_t)rc->txpower_dbm);
			crc = crc32_u8(crc, rc->power_level);
			crc = crc32_u8(crc, rc->disabled ? 1U : 0U);
		}
		plan->hashes[ZMESH_DOM_RADIO_CFG] = crc32_finish_nonzero(crc);
	}

	/* 3. Switch Port VLAN Domain (with FG-AC-05 Uplink Anti-Lockout Interlock) */
	if (plan->desired && plan->desired->pvlan_count > 0U) {
		uint32_t crc = 0xFFFFFFFFU;
		uint8_t p, t;
		plan->pvlan_count = plan->desired->pvlan_count;
		memcpy(plan->pvlans, plan->desired->pvlans,
		       (size_t)plan->pvlan_count * sizeof(plan->pvlans[0]));
		if (zmesh_ac_validate_node_port_vlans(nd, ac->mgmt_vlan,
						      plan->pvlans, plan->pvlan_count,
						      plan->pvlan_err,
						      sizeof(plan->pvlan_err)) != ZMESH_OK) {
			plan->pvlan_invalid = true;
		}
		crc = crc32_u16(crc, ac->mgmt_vlan);
		for (p = 0U; p < plan->pvlan_count; ++p) {
			const struct zmesh_port_vlan_cfg *pv = &plan->pvlans[p];
			crc = crc32_str(crc, pv->port_name);
			crc = crc32_u8(crc, (uint8_t)pv->mode);
			crc = crc32_u16(crc, pv->pvid);
			crc = crc32_u8(crc, pv->tagged_count);
			for (t = 0U; t < pv->tagged_count && t < ZMESH_AC_MAX_TRUNK_VIDS; ++t)
				crc = crc32_u16(crc, pv->tagged_vids[t]);
		}
		plan->hashes[ZMESH_DOM_PORT_VLAN] = crc32_finish_nonzero(crc);
	}

	/* 4. Hierarchical QoS Rate-Limit Domain */
	if (plan->desired) {
		plan->node_up_kbps = plan->desired->up_limit_kbps;
		plan->node_down_kbps = plan->desired->down_limit_kbps;
	}
	{
		bool any_qos = (plan->node_up_kbps > 0U || plan->node_down_kbps > 0U);
		uint8_t k;
		for (k = 0U; k < plan->vap_count; ++k) {
			if (plan->vaps[k].prof->up_limit_kbps > 0U ||
			    plan->vaps[k].prof->down_limit_kbps > 0U)
				any_qos = true;
		}
		plan->has_qos = any_qos;
		if (any_qos) {
			uint32_t crc = 0xFFFFFFFFU;
			crc = crc32_u32(crc, plan->node_up_kbps);
			crc = crc32_u32(crc, plan->node_down_kbps);
			for (k = 0U; k < plan->vap_count; ++k) {
				crc = crc32_str(crc, plan->vaps[k].prof->id);
				crc = crc32_u32(crc, plan->vaps[k].prof->up_limit_kbps);
				crc = crc32_u32(crc, plan->vaps[k].prof->down_limit_kbps);
			}
			plan->hashes[ZMESH_DOM_QOS_LIMIT] = crc32_finish_nonzero(crc);
		}
	}

	/* 5. MAC ACL Domain */
	plan->acl_mode = ac->guard.acl_mode;
	plan->acl_count = ac->guard.acl_count;
	if (plan->acl_mode != ZMESH_HOST_ACL_OFF && plan->acl_count > 0U) {
		uint32_t crc = crc32_u8(0xFFFFFFFFU, plan->acl_mode);
		crc = crc32_step(crc, ac->guard.acl_macs,
				 (size_t)plan->acl_count * 6U);
		plan->hashes[ZMESH_DOM_MAC_ACL] = crc32_finish_nonzero(crc);
	}

	/* 6. Per-Profile Orthogonal 802.11r FT Domain (FG-AC-04) */
	if (plan->vap_count > 0U) {
		uint32_t crc = 0xFFFFFFFFU;
		uint8_t k;
		for (k = 0U; k < plan->vap_count; ++k) {
			const struct zmesh_effective_vap *ev = &plan->vaps[k];
			crc = crc32_str(crc, ev->prof->id);
			crc = crc32_u8(crc, ev->ft_11r_en ? 1U : 0U);
			crc = crc32_u16(crc, ev->derived_mdid);
		}
		plan->hashes[ZMESH_DOM_FT_11R] = crc32_finish_nonzero(crc);
	}
}

/*
 * Post-convergence hardware DFS / EEPROM TxPower clamping detector (FG-AC-10).
 * Never clears `ds->pushed_hash` — strictly 0 re-push oscillation!
 */
static void observe_radio_clamp(const struct zmesh_node_ir *nd,
				const struct zmesh_node_plan *plan,
				struct zmesh_dom_shadow *ds)
{
	uint8_t i, r;
	bool clamped = false;
	char detail[40] = "";

	if (!nd || !nd->online || !plan || !ds || ds->pushed_hash == 0U)
		return;

	for (i = 0U; i < plan->rcfg_count; ++i) {
		const struct zmesh_radio_cfg_ir *rc = &plan->rcfg[i];
		for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
			const struct zmesh_radio_ir *rd = &nd->radios[r];
			bool ch_diff, txp_diff;

			if (rd->band != rc->band || rd->subband != rc->subband)
				continue;
			if (rd->cfg_known && rd->cfg_err != ZMESH_RCFG_OK &&
			    rd->cfg_err != ZMESH_RCFG_WAIT) {
				ds->state = ZMESH_SYNC_REJECTED;
				(void)snprintf(ds->detail, sizeof(ds->detail),
					       "agent_cfg_err:%u", (unsigned)rd->cfg_err);
				return;
			}
			ch_diff = ((rc->set & ZMESH_SET_CHANNEL) != 0U &&
				   rc->channel != 0U &&
				   ((rd->valid & ZMESH_RV_CHANNEL) != 0U || rd->channel != 0U) &&
				   rd->channel != 0U && rd->channel != rc->channel);
			txp_diff = ((rc->set & ZMESH_SET_TXPOWER) != 0U &&
				    rc->txpower_dbm != 0 &&
				    ((rd->valid & ZMESH_RV_TXPOWER) != 0U || rd->txpower != 0) &&
				    rd->txpower != 0 && rd->txpower != rc->txpower_dbm);
			if (ch_diff && txp_diff) {
				clamped = true;
				(void)snprintf(detail, sizeof(detail),
					       "clamped:ch=%u->%u,txp=%d->%d",
					       (unsigned)rc->channel, (unsigned)rd->channel,
					       (int)rc->txpower_dbm, (int)rd->txpower);
			} else if (ch_diff) {
				clamped = true;
				(void)snprintf(detail, sizeof(detail),
					       "clamped:dfs_ch=%u->%u",
					       (unsigned)rc->channel, (unsigned)rd->channel);
			} else if (txp_diff) {
				clamped = true;
				(void)snprintf(detail, sizeof(detail),
					       "clamped:txp=%d->%d",
					       (int)rc->txpower_dbm, (int)rd->txpower);
			}
		}
	}

	if (clamped) {
		ds->state = ZMESH_SYNC_CLAMPED;
		(void)snprintf(ds->detail, sizeof(ds->detail), "%s", detail);
	} else if (ds->state == ZMESH_SYNC_CLAMPED) {
		ds->state = ZMESH_SYNC_APPLIED;
		ds->detail[0] = '\0';
	}
}

ZMESH_NOINLINE
bool zmesh_reconcile_write_local_plan(struct zmeshd_state *st,
				      char *path_out,
				      size_t path_sz)
{
	const struct zmesh_ac_store *ac;
	struct zmesh_node_plan *plan;
	struct zmesh_jbuf jb;
	char *buf;
	const size_t buf_cap = 16384U;
	char fpath[192], tmppath[208];
	int fd;
	uint8_t i, p, t;
	bool ok = false;

	if (!st || !st->mgmt || !st->mgmt->active)
		return false;
	ac = st->mgmt->active;
	plan = &st->ac_plan_scratch;
	zmesh_reconcile_build_node_plan(st, NULL, 0xFFFFFFFFU, plan);

	buf = (char *)malloc(buf_cap);
	if (!buf)
		return false;

	zmesh_jbuf_init(&jb, buf, buf_cap);
	zmesh_jbuf_obj_open(&jb);
	zmesh_jbuf_kv_u32(&jb, "generation", ac->generation);
	zmesh_jbuf_kv_str(&jb, "bridge", st->bridge[0] ? st->bridge : ac->bridge);
	zmesh_jbuf_kv_u32(&jb, "mgmt_vlan", ac->mgmt_vlan);
	zmesh_jbuf_kv_bool(&jb, "wifi5_compat", ac->wifi5_compat);
	zmesh_jbuf_kv_u32(&jb, "beacon_int_ms", ac->beacon_int_ms);
	zmesh_jbuf_kv_u32(&jb, "global_bands_off",
			  (uint32_t)(ac->global_bands_off | st->bands_off));

	zmesh_jbuf_key_arr_open(&jb, "vaps");
	for (i = 0U; i < plan->vap_count; ++i) {
		const struct zmesh_effective_vap *ev = &plan->vaps[i];
		const struct zmesh_wlan_profile *pr = ev->prof;
		char mdid_hex[8], kh_hex[33] = "";

		(void)snprintf(mdid_hex, sizeof(mdid_hex), "%04x", (unsigned)ev->derived_mdid);
		(void)zmesh_ac_derive_profile_kh_key(pr, kh_hex);

		zmesh_jbuf_obj_open(&jb);
		zmesh_jbuf_kv_str(&jb, "id", pr->id);
		zmesh_jbuf_kv_str(&jb, "ssid", pr->ssid);
		zmesh_jbuf_kv_str(&jb, "passphrase", pr->passphrase);
		zmesh_jbuf_kv_u32(&jb, "akm_mask", pr->akm_mask);
		zmesh_jbuf_kv_u32(&jb, "vlan_id", ev->vlan_id);
		zmesh_jbuf_kv_u32(&jb, "band_mask", pr->band_mask);
		zmesh_jbuf_kv_bool(&jb, "hidden", pr->hidden);
		zmesh_jbuf_kv_bool(&jb, "l2_isolate", ev->l2_isolate);
		zmesh_jbuf_kv_bool(&jb, "roam_11k", pr->roam_11k);
		zmesh_jbuf_kv_bool(&jb, "roam_11v", pr->roam_11v);
		zmesh_jbuf_kv_bool(&jb, "ft_11r", ev->ft_11r_en);
		zmesh_jbuf_kv_str(&jb, "derived_mdid", mdid_hex);
		zmesh_jbuf_kv_str(&jb, "kh_key", kh_hex);
		zmesh_jbuf_kv_u32(&jb, "up_limit_kbps", pr->up_limit_kbps);
		zmesh_jbuf_kv_u32(&jb, "down_limit_kbps", pr->down_limit_kbps);
		zmesh_jbuf_kv_bool(&jb, "auto_subnet", pr->auto_subnet);
		zmesh_jbuf_kv_str(&jb, "subnet_cidr", pr->subnet_cidr);
		zmesh_jbuf_obj_close(&jb);
		zmesh_wipe_secret(kh_hex, sizeof(kh_hex));
	}
	zmesh_jbuf_arr_close(&jb);

	zmesh_jbuf_key_arr_open(&jb, "port_vlans");
	for (p = 0U; p < plan->pvlan_count && !plan->pvlan_invalid; ++p) {
		const struct zmesh_port_vlan_cfg *pv = &plan->pvlans[p];
		zmesh_jbuf_obj_open(&jb);
		zmesh_jbuf_kv_str(&jb, "port", pv->port_name);
		zmesh_jbuf_kv_str(&jb, "mode",
				  pv->mode == ZMESH_PVLAN_MODE_TRUNK ? "trunk" :
				  pv->mode == ZMESH_PVLAN_MODE_ACCESS ? "access" : "default");
		zmesh_jbuf_kv_u32(&jb, "pvid", pv->pvid);
		zmesh_jbuf_key_arr_open(&jb, "tagged_vids");
		for (t = 0U; t < pv->tagged_count && t < ZMESH_AC_MAX_TRUNK_VIDS; ++t)
			zmesh_jbuf_u32(&jb, pv->tagged_vids[t]);
		zmesh_jbuf_arr_close(&jb);
		zmesh_jbuf_obj_close(&jb);
	}
	zmesh_jbuf_arr_close(&jb);

	zmesh_jbuf_kv_str(&jb, "acl_mode",
			  plan->acl_mode == ZMESH_HOST_ACL_ALLOW ? "allow" :
			  plan->acl_mode == ZMESH_HOST_ACL_DENY ? "deny" : "off");
	zmesh_jbuf_key_arr_open(&jb, "acl_macs");
	for (size_t ak = 0U; ak < (size_t)plan->acl_count && ak < ZMESH_HOST_ACL_MAX; ++ak) {
		char ms[18];
		zmesh_format_mac(ac->guard.acl_macs[ak], ms);
		zmesh_jbuf_str(&jb, ms);
	}
	zmesh_jbuf_arr_close(&jb);
	zmesh_jbuf_obj_close(&jb);

	if (!zmesh_jbuf_finish(&jb) || jb.truncated) {
		zmesh_wipe_secret(buf, buf_cap);
		free(buf);
		return false;
	}

	(void)snprintf(fpath, sizeof(fpath), "%.140s/local_effective_plan.json",
		       st->run_dir[0] ? st->run_dir : "/var/run/zmesh");
	(void)snprintf(tmppath, sizeof(tmppath), "%s.tmp", fpath);
	(void)mkdir(st->run_dir[0] ? st->run_dir : "/var/run/zmesh", 0755);

	fd = open(tmppath, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd >= 0) {
		ssize_t w = write(fd, buf, jb.len);
		if (w == (ssize_t)jb.len && close(fd) == 0 && rename(tmppath, fpath) == 0) {
			ok = true;
			if (path_out && path_sz > 0U)
				(void)snprintf(path_out, path_sz, "%s", fpath);
		} else {
			(void)close(fd);
			(void)unlink(tmppath);
		}
	}

	zmesh_wipe_secret(buf, buf_cap);
	free(buf);
	return ok;
}

static void spawn_apply_local_ac_nonblocking(const struct zmeshd_state *st,
					     const char *plan_path)
{
	pid_t pid;

	if (!st || !st->allow_local_wifi_exec)
		return;
	if (access("/usr/libexec/zmesh/apply-local-ac", X_OK) != 0)
		return;
	pid = fork();
	if (pid == 0) {
		char *av[4] = {
			"/usr/libexec/zmesh/apply-local-ac",
			"--plan",
			(char *)(plan_path ? plan_path : "/var/run/zmesh/local_effective_plan.json"),
			NULL
		};
		char *ev[2] = { "PATH=/usr/sbin:/sbin:/usr/bin:/bin", NULL };
		(void)setsid();
		execve(av[0], av, ev);
		_exit(127);
	}
}

static void reconcile_local_controller(struct zmeshd_state *st, uint64_t now_ms)
{
	struct zmesh_node_plan *plan = &st->ac_plan_scratch;
	bool changed = false;
	unsigned int d;
	char plan_path[192] = "";

	if (!st || !st->mgmt || !st->mgmt->active)
		return;

	zmesh_reconcile_build_node_plan(st, NULL, 0xFFFFFFFFU, plan);
	for (d = 0U; d < (unsigned int)ZMESH_DOM_COUNT; ++d) {
		struct zmesh_dom_shadow *lds = &st->mgmt->local_dom[d];
		if (lds->desired_hash != plan->hashes[d]) {
			lds->desired_hash = plan->hashes[d];
			lds->state = (plan->hashes[d] == 0U && lds->pushed_hash == 0U) ?
				     ZMESH_SYNC_IDLE : ZMESH_SYNC_PENDING;
		}
		if (lds->pushed_hash != lds->desired_hash)
			changed = true;
	}

	if (!changed)
		return;

	/* Only write local runtime files when allow_local_wifi_exec or explicit run_dir exists */
	if (st->allow_local_wifi_exec) {
		if (zmesh_reconcile_write_local_plan(st, plan_path, sizeof(plan_path)))
			spawn_apply_local_ac_nonblocking(st, plan_path);
	}
	for (d = 0U; d < (unsigned int)ZMESH_DOM_COUNT; ++d) {
		struct zmesh_dom_shadow *lds = &st->mgmt->local_dom[d];
		lds->pushed_hash = lds->desired_hash;
		lds->retry_count = 0U;
		lds->next_retry_ms = now_ms;
		lds->state = (lds->desired_hash == 0U) ? ZMESH_SYNC_IDLE : ZMESH_SYNC_APPLIED;
	}
}

ZMESH_NOINLINE
static zmesh_err_t push_node_domain(struct zmeshd_state *st,
				    const struct zmesh_mod_host_api *hapi,
				    struct zmesh_node_ir *nd,
				    size_t node_idx,
				    zmesh_reconcile_dom_t dom,
				    const struct zmesh_node_plan *plan,
				    struct zmesh_dom_shadow *ds)
{
	struct zmesh_action_ir *act = &st->ac_act_scratch;
	bool is_wsc_ext;
	uint8_t i, r;

	memset(act, 0, sizeof(*act));

	/* Validate FG-AC-05 Uplink Anti-Lockout BEFORE any callback or wire dispatch! */
	if (dom == ZMESH_DOM_PORT_VLAN && plan->pvlan_invalid) {
		(void)snprintf(ds->detail, sizeof(ds->detail), "%.39s", plan->pvlan_err);
		return ZMESH_ERR_INVAL;
	}

	/* Validate known radio channel/htmode capabilities upfront (FG-AC-10) */
	if (dom == ZMESH_DOM_RADIO_CFG) {
		for (i = 0U; i < plan->rcfg_count; ++i) {
			const struct zmesh_radio_cfg_ir *rc = &plan->rcfg[i];
			for (r = 0U; r < nd->radio_count && r < ZMESH_MAX_RADIOS; ++r) {
				const struct zmesh_radio_ir *rd = &nd->radios[r];
				zmesh_err_t chk;
				if (rd->band != rc->band || rd->subband != rc->subband)
					continue;
				chk = zmesh_radio_cfg_check(
					rd, rc->set,
					(rc->set & ZMESH_SET_CHANNEL) != 0U ? rc->channel : 0U,
					(rc->set & ZMESH_SET_HTMODE) != 0U ? rc->htmode : "");
				if (chk != ZMESH_OK && chk != ZMESH_ERR_NOT_READY)
					return chk;
			}
		}
	}

	/* Degraded VAP plan where all profiles were VLAN >= 2 and excluded */
	if (dom == ZMESH_DOM_VAP_PLAN && plan->vap_count == 0U && plan->vap_degraded) {
		ds->state = ZMESH_SYNC_DEGRADED;
		(void)snprintf(ds->detail, sizeof(ds->detail), "%.39s", plan->vap_degrade_reason);
		return ZMESH_OK;
	}

	/* Deterministic test / instrumentation hook when installed */
	if (st->reconcile_exec_cb) {
		zmesh_err_t hrc = st->reconcile_exec_cb(st, nd, dom, plan, st->reconcile_exec_ctx);
		if (hrc == ZMESH_OK && dom == ZMESH_DOM_VAP_PLAN && plan->vap_degraded) {
			ds->state = ZMESH_SYNC_DEGRADED;
			(void)snprintf(ds->detail, sizeof(ds->detail), "%.39s",
				       plan->vap_degrade_reason);
		}
		return hrc;
	}

	is_wsc_ext = (strcmp(nd->proto_id, "zmesh_ext") == 0 &&
		      (st->node_ext[node_idx].caps & ZMESH_EXT_CAP_WSC_M1M2) != 0U);

	switch (dom) {
	case ZMESH_DOM_VAP_PLAN: {
		zmesh_err_t rc;
		if (plan->vap_degraded) {
			ds->state = ZMESH_SYNC_DEGRADED;
			(void)snprintf(ds->detail, sizeof(ds->detail), "%.39s",
				       plan->vap_degrade_reason);
		}

		/* 1. ZMesh-Ext v3.1 (0x14 AC_VAP_PLAN) & owrt_ubus multi-VAP 802.1Q lowering */
		if (plan->vap_count > 0U &&
		    ((strcmp(nd->proto_id, "zmesh_ext") == 0 &&
		      ((st->node_ext[node_idx].caps & ZMESH_EXT_CAP_AC_VAP_VLAN) != 0U ||
		       (nd->caps_mask & ZMESH_CAP_8021Q_VAP) != 0U)) ||
		     strcmp(nd->proto_id, "owrt_ubus") == 0)) {
			struct zmesh_ext_ac_vap_plan_msg *vmsg = &st->ac_vap_msg_scratch;
			uint8_t k, cnt = (plan->vap_count > ZMESH_WIRE_MAX_AC_VAPS) ?
					 ZMESH_WIRE_MAX_AC_VAPS : plan->vap_count;

			memset(vmsg, 0, sizeof(*vmsg));
			vmsg->tx_id       = ++st->ac_tx_seq;
			vmsg->cfg_rev     = st->mgmt->active->generation;
			vmsg->primary_vid = st->mgmt->active->mgmt_vlan;
			vmsg->vap_count   = cnt;
			for (k = 0U; k < cnt; ++k) {
				const struct zmesh_effective_vap *ev = &plan->vaps[k];
				const struct zmesh_wlan_profile *pr = ev->prof;
				struct zmesh_wire_ac_vap *wv = &vmsg->vaps[k];

				wv->slot_idx     = k;
				wv->band_mask    = pr->band_mask ? pr->band_mask : 0x07U;
				wv->akm_mask     = pr->akm_mask;
				wv->vap_flags    = (uint8_t)(
					(pr->hidden ? ZMESH_VAP_F_HIDDEN : 0U) |
					(ev->l2_isolate ? ZMESH_VAP_F_L2_ISOLATE : 0U) |
					(pr->roam_11k ? ZMESH_VAP_F_11K : 0U) |
					(pr->roam_11v ? ZMESH_VAP_F_11V : 0U) |
					(ev->ft_11r_en ? ZMESH_VAP_F_11R : 0U));
				wv->vlan_id      = ev->vlan_id;
				wv->mdid         = ev->derived_mdid;
				wv->max_sta      = 0U;
				wv->rate_ul_kbps = pr->up_limit_kbps;
				wv->rate_dl_kbps = pr->down_limit_kbps;
				(void)snprintf(wv->ssid, sizeof(wv->ssid), "%s", pr->ssid);
				(void)snprintf(wv->passphrase, sizeof(wv->passphrase),
					       "%s", pr->passphrase);
			}
			act->kind       = ZMESH_ACT_APPLY_VAP_PLAN;
			act->ac_payload = vmsg;
			act->mgmt_vid   = st->mgmt->active->mgmt_vlan;
			rc = zmeshd_ir_exec_action(&st->ir, hapi, nd, act);
			zmesh_wipe_secret(vmsg, sizeof(*vmsg));
			if (rc == ZMESH_OK)
				return ZMESH_OK;
		}

		/* 2. Standard WFA EasyMesh R2: paired 0x8003 Policy Config (TLV 0xB5 + 0xB6, FG-AC-02) */
		if (strcmp(nd->proto_id, "easymesh") == 0 &&
		    (nd->caps_mask & (ZMESH_CAP_EASYMESH_R2 | ZMESH_CAP_8021Q_VAP)) != 0U) {
			struct zmesh_1905_tsep_ssid tsep[ZMESH_WIRE_MAX_TSEP_SSIDS];
			size_t tcnt = 0U, plen = 0U;
			bool has_tagged = false;
			uint8_t k;

			for (k = 0U; k < plan->vap_count && tcnt < ZMESH_WIRE_MAX_TSEP_SSIDS; ++k) {
				memset(&tsep[tcnt], 0, sizeof(tsep[tcnt]));
				(void)snprintf(tsep[tcnt].ssid, sizeof(tsep[tcnt].ssid),
					       "%s", plan->vaps[k].prof->ssid);
				tsep[tcnt].vlan_id = (plan->vaps[k].vlan_id >= 2U) ?
						     plan->vaps[k].vlan_id :
						     st->mgmt->active->mgmt_vlan;
				if (plan->vaps[k].vlan_id >= 2U)
					has_tagged = true;
				tcnt++;
			}
			if (has_tagged &&
			    zmesh_1905_build_policy_cfg_req(
				    st->rpc_tx.buf, sizeof(st->rpc_tx.buf), &plen,
				    ++st->mid_seq, nd->radios, nd->radio_count,
				    10U, st->roam_cfg.roam_rssi_5g,
				    (uint8_t)st->roam_cfg.roam_hysteresis) == ZMESH_OK &&
			    plen >= ZMESH_1905_HDR_LEN + 3U) {
				struct zmesh_cmdu_writer pw;
				pw.buf = st->rpc_tx.buf;
				pw.cap = sizeof(st->rpc_tx.buf);
				pw.len = plen - 3U; /* strip trailing EOM before appending 0xB5+0xB6 */
				pw.overflow = false;
				if (zmesh_1905_append_traffic_sep_tlvs(
					    &pw, st->mgmt->active->mgmt_vlan, 0U,
					    tsep, tcnt) == ZMESH_OK &&
				    zmesh_cmdu_finish(&pw, &plen) == ZMESH_OK) {
					if (st->send_l2_fn)
						(void)st->send_l2_fn(&st->net, nd->al_mac,
								     ZMESH_ETH_P_1905,
								     st->rpc_tx.buf, plen);
					else if (st->net.l2_fd >= 0)
						(void)zmeshd_net_send_l2(&st->net, nd->al_mac,
									 ZMESH_ETH_P_1905,
									 st->rpc_tx.buf, plen);
				}
			}
			if (st->renew_node_fn && st->renew_node_fn(st, node_idx))
				return ZMESH_OK;
			memset(&st->node_renew[node_idx], 0, sizeof(st->node_renew[node_idx]));
			if (!st->send_l2_fn && st->net.l2_fd < 0)
				return ZMESH_OK;
		}

		if (is_wsc_ext && (st->node_ext[node_idx].caps & ZMESH_EXT_CAP_AC_VAP_VLAN) == 0U) {
			if (st->renew_node_fn && st->renew_node_fn(st, node_idx))
				return ZMESH_OK;
			/* Without live L2 socket yet, mark queued/OK if renew state reset */
			memset(&st->node_renew[node_idx], 0, sizeof(st->node_renew[node_idx]));
			return (st->net.l2_fd >= 0) ? ZMESH_ERR_IO : ZMESH_OK;
		}
		act->kind = ZMESH_ACT_WIRELESS_SYNC;
		rc = zmeshd_ir_exec_action(&st->ir, hapi, nd, act);
		if (rc == ZMESH_OK)
			return ZMESH_OK;
		if (zmeshd_ir_lower_intent(&st->ir, nd, &st->intent, &st->rpc_tx) == ZMESH_OK) {
			zmesh_err_t lrc = st->send_l2_fn ?
				st->send_l2_fn(&st->net, st->rpc_tx.dst_mac, st->rpc_tx.ethertype,
					       st->rpc_tx.buf, st->rpc_tx.len) :
				zmeshd_net_send_l2(&st->net, st->rpc_tx.dst_mac, st->rpc_tx.ethertype,
						   st->rpc_tx.buf, st->rpc_tx.len);
			return lrc;
		}
		if (st->renew_node_fn && st->renew_node_fn(st, node_idx))
			return ZMESH_OK;
		return rc;
	}

	case ZMESH_DOM_RADIO_CFG: {
		zmesh_err_t last_rc = ZMESH_OK;
		if (is_wsc_ext && (st->node_ext[node_idx].caps & ZMESH_EXT_CAP_RADIO_CFG) != 0U) {
			if (st->renew_node_fn && st->renew_node_fn(st, node_idx))
				return ZMESH_OK;
			memset(&st->node_renew[node_idx], 0, sizeof(st->node_renew[node_idx]));
			return (st->net.l2_fd >= 0) ? ZMESH_ERR_IO : ZMESH_OK;
		}
		for (i = 0U; i < plan->rcfg_count; ++i) {
			const struct zmesh_radio_cfg_ir *rc = &plan->rcfg[i];
			memset(act, 0, sizeof(*act));
			act->kind = ZMESH_ACT_RADIO_CFG;
			act->band = rc->band;
			act->subband = rc->subband;
			act->set = rc->set;
			act->channel = rc->channel;
			(void)snprintf(act->htmode, sizeof(act->htmode), "%s", rc->htmode);
			act->txpower_dbm = rc->txpower_dbm;
			if ((rc->set & ZMESH_SET_POWER_LEVEL) != 0U) {
				(void)snprintf(act->power_level, sizeof(act->power_level), "%s",
					       rc->power_level == 3U ? "low" :
					       rc->power_level == 2U ? "middle" : "high");
			}
			act->disabled = rc->disabled;
			last_rc = zmeshd_ir_exec_action(&st->ir, hapi, nd, act);
			if (last_rc != ZMESH_OK)
				return last_rc;
		}
		return last_rc;
	}

	case ZMESH_DOM_PORT_VLAN: {
		struct zmesh_ext_ac_port_vlan_msg *pmsg = &st->ac_pv_msg_scratch;
		bool can_pv = ((strcmp(nd->proto_id, "zmesh_ext") == 0 &&
				((st->node_ext[node_idx].caps & ZMESH_EXT_CAP_AC_PORT_VLAN) != 0U ||
				 (nd->caps_mask & ZMESH_CAP_PORT_VLAN) != 0U)) ||
			       strcmp(nd->proto_id, "owrt_ubus") == 0);
		uint8_t k, t, pcnt;

		if (!can_pv)
			return ZMESH_ERR_UNSUPPORTED;
		memset(pmsg, 0, sizeof(*pmsg));
		pmsg->tx_id    = ++st->ac_tx_seq;
		pmsg->mgmt_vid = st->mgmt->active->mgmt_vlan;
		pcnt = (plan->pvlan_count > ZMESH_WIRE_MAX_AC_PORTS) ?
		       ZMESH_WIRE_MAX_AC_PORTS : plan->pvlan_count;
		pmsg->port_count = pcnt;
		for (k = 0U; k < pcnt; ++k) {
			const struct zmesh_port_vlan_cfg *src = &plan->pvlans[k];
			struct zmesh_wire_ac_port_vlan *dst = &pmsg->ports[k];
			uint8_t pi;

			dst->port_slot = (uint8_t)(k + 1U);
			(void)snprintf(dst->ifname, sizeof(dst->ifname), "%s", src->port_name);
			for (pi = 0U; pi < nd->port_count && pi < ZMESH_MAX_PORTS; ++pi) {
				if (strcasecmp(nd->ports[pi].ifname, src->port_name) == 0 ||
				    strcasecmp(nd->ports[pi].label, src->port_name) == 0) {
					dst->port_slot = nd->ports[pi].slot ?
							 nd->ports[pi].slot : (uint8_t)(pi + 1U);
					if (nd->ports[pi].ifname[0])
						(void)snprintf(dst->ifname, sizeof(dst->ifname),
							       "%s", nd->ports[pi].ifname);
					break;
				}
			}
			dst->mode = (uint8_t)src->mode;
			dst->pvid = src->pvid ? src->pvid : pmsg->mgmt_vid;
			dst->tagged_count = (src->tagged_count > 8U) ? 8U : src->tagged_count;
			for (t = 0U; t < dst->tagged_count; ++t)
				dst->tagged_vids[t] = src->tagged_vids[t];
		}
		act->kind       = ZMESH_ACT_APPLY_PORT_VLAN;
		act->ac_payload = pmsg;
		act->mgmt_vid   = pmsg->mgmt_vid;
		return zmeshd_ir_exec_action(&st->ir, hapi, nd, act);
	}

	case ZMESH_DOM_QOS_LIMIT: {
		struct zmesh_ext_ac_qos_limit_msg *qmsg = &st->ac_qos_msg_scratch;
		bool can_qos = (strcmp(nd->proto_id, "zmesh_ext") == 0 &&
				((st->node_ext[node_idx].caps & ZMESH_EXT_CAP_AC_RATELIMIT) != 0U ||
				 (nd->caps_mask & ZMESH_CAP_QOS_LIMIT) != 0U));
		zmesh_err_t qrc = ZMESH_OK;
		uint8_t k;

		if (!can_qos)
			return ZMESH_ERR_UNSUPPORTED;
		memset(qmsg, 0, sizeof(*qmsg));
		qmsg->tx_id   = ++st->ac_tx_seq;
		qmsg->scope   = 0U;
		qmsg->ul_kbps = plan->node_up_kbps;
		qmsg->dl_kbps = plan->node_down_kbps;
		memset(act, 0, sizeof(*act));
		act->kind       = ZMESH_ACT_APPLY_QOS_LIMIT;
		act->ac_payload = qmsg;
		qrc = zmeshd_ir_exec_action(&st->ir, hapi, nd, act);
		if (qrc != ZMESH_OK)
			return qrc;
		for (k = 0U; k < plan->vap_count && k < ZMESH_WIRE_MAX_AC_VAPS; ++k) {
			const struct zmesh_wlan_profile *pr = plan->vaps[k].prof;
			if (pr->up_limit_kbps == 0U && pr->down_limit_kbps == 0U)
				continue;
			memset(qmsg, 0, sizeof(*qmsg));
			qmsg->tx_id    = ++st->ac_tx_seq;
			qmsg->scope    = 1U;
			qmsg->vap_slot = k;
			qmsg->ul_kbps  = pr->up_limit_kbps;
			qmsg->dl_kbps  = pr->down_limit_kbps;
			memset(act, 0, sizeof(*act));
			act->kind       = ZMESH_ACT_APPLY_QOS_LIMIT;
			act->ac_payload = qmsg;
			qrc = zmeshd_ir_exec_action(&st->ir, hapi, nd, act);
			if (qrc != ZMESH_OK)
				return qrc;
		}
		return ZMESH_OK;
	}

	case ZMESH_DOM_MAC_ACL:
		if (is_wsc_ext && (st->node_ext[node_idx].caps & ZMESH_EXT_CAP_ACL) != 0U) {
			if (st->renew_node_fn && st->renew_node_fn(st, node_idx))
				return ZMESH_OK;
			memset(&st->node_renew[node_idx], 0, sizeof(st->node_renew[node_idx]));
			return (st->net.l2_fd >= 0) ? ZMESH_ERR_IO : ZMESH_OK;
		}
		if (strcmp(nd->proto_id, "owrt_ubus") == 0) {
			act->kind = ZMESH_ACT_WIRELESS_SYNC;
			return zmeshd_ir_exec_action(&st->ir, hapi, nd, act);
		}
		if (strcmp(nd->proto_id, "zte_oem") == 0 && st->fh_cfg.zte_acd)
			return ZMESH_OK; /* Served via passive ZTE ACD policy queries */
		return ZMESH_ERR_UNSUPPORTED;

	case ZMESH_DOM_FT_11R: {
		bool want_ft = (plan->vap_count > 0U) ? plan->vaps[0].ft_11r_en : false;
		uint16_t mdid = (plan->vap_count > 0U) ? plan->vaps[0].derived_mdid : 0x5A4DU;
		if (strcmp(nd->proto_id, "zmesh_ext") != 0 &&
		    strcmp(nd->proto_id, "owrt_ubus") != 0 &&
		    !(strcmp(nd->proto_id, "zte_oem") == 0 && st->zte_ft_used))
			return ZMESH_ERR_UNSUPPORTED;
		act->kind = ZMESH_ACT_SYNC_FT;
		act->ft_enable = want_ft;
		act->mdid = mdid;
		if (plan->vap_count > 0U)
			(void)zmesh_ac_derive_profile_kh_key(plan->vaps[0].prof, act->kh_key_hex);
		return zmeshd_ir_exec_action(&st->ir, hapi, nd, act);
	}

	default:
		return ZMESH_ERR_INVAL;
	}
}

ZMESH_NOINLINE
void zmesh_reconcile_tick(struct zmeshd_state *st, uint64_t now_ms)
{
	size_t i, budget = ZMESH_RECONCILE_BUDGET_PER_TICK;

	if (!st || st->mgmt_only || st->role != ZMESH_ROLE_CONTROLLER)
		return;
	if (!st->mgmt) {
		st->mgmt = zmesh_mgmt_create();
		if (!st->mgmt)
			return;
	}
	if (!st->mgmt->active)
		return;

	/* 1. Reconcile local controller radios & bridge-vlans */
	reconcile_local_controller(st, now_ms);

	/* 2. Reconcile all admitted online controlled APs across 6 orthogonal domains */
	if (st->build_host_api_fn)
		st->build_host_api_fn(st, &st->poll_host_api);

	for (i = 0U; i < st->node_count; ++i) {
		struct zmesh_node_ir *nd = &st->nodes[i];
		struct zmesh_node_shadow *sh;
		struct zmesh_node_plan *plan = &st->ac_plan_scratch;
		bool node_touched = false;
		bool admitted;
		unsigned int d;

		sh = zmesh_mgmt_get_shadow(st->mgmt, nd->al_mac, true);
		if (!sh)
			continue;

		if (!nd->online) {
			if (sh->was_online) {
				sh->was_online = false;
				sh->offline_since_ms = now_ms;
			}
			continue;
		}
		if (!sh->was_online) {
			sh->was_online = true;
			sh->offline_since_ms = 0ULL;
		}

		admitted = st->may_reconcile_fn ? st->may_reconcile_fn(st, nd) : true;
		if (!admitted)
			continue;

		zmesh_reconcile_build_node_plan(st, nd, st->node_ext[i].caps, plan);

		/* Auto-apply offline pre-provisioned alias upon node online */
		if (plan->desired && plan->desired->alias[0] && !nd->name[0])
			(void)snprintf(nd->name, sizeof(nd->name), "%s", plan->desired->alias);

		for (d = 0U; d < (unsigned int)ZMESH_DOM_COUNT; ++d) {
			struct zmesh_dom_shadow *ds = &sh->dom[d];
			uint32_t want = plan->hashes[d];
			zmesh_err_t rc;

			if (ds->desired_hash != want) {
				ds->desired_hash = want;
				ds->retry_count = 0U;
				ds->next_retry_ms = now_ms;
				ds->detail[0] = '\0';
				ds->state = (want == 0U && ds->pushed_hash == 0U) ?
					    ZMESH_SYNC_IDLE : ZMESH_SYNC_PENDING;
			}

			if (ds->pushed_hash == ds->desired_hash) {
				if (d == (unsigned int)ZMESH_DOM_RADIO_CFG &&
				    ds->desired_hash != 0U)
					observe_radio_clamp(nd, plan, ds);
				continue;
			}

			if (budget == 0U || ds->state == ZMESH_SYNC_REJECTED ||
			    now_ms < ds->next_retry_ms)
				continue;

			ds->state = ZMESH_SYNC_INFLIGHT;
			rc = push_node_domain(st, &st->poll_host_api, nd, i,
					      (zmesh_reconcile_dom_t)d, plan, ds);
			node_touched = true;

			if (rc == ZMESH_OK) {
				ds->pushed_hash = ds->desired_hash;
				ds->retry_count = 0U;
				if (ds->desired_hash == 0U) {
					ds->state = ZMESH_SYNC_IDLE;
					ds->detail[0] = '\0';
				} else if (ds->state != ZMESH_SYNC_DEGRADED &&
					   ds->state != ZMESH_SYNC_CLAMPED) {
					ds->state = ZMESH_SYNC_APPLIED;
					ds->detail[0] = '\0';
				}
				if (d == (unsigned int)ZMESH_DOM_RADIO_CFG &&
				    ds->desired_hash != 0U)
					observe_radio_clamp(nd, plan, ds);
			} else if (rc == ZMESH_ERR_CHANNEL || rc == ZMESH_ERR_MODE ||
				   rc == ZMESH_ERR_INVAL) {
				/* Terminal hardware/config rejection: DO NOT loop-reload Wi-Fi! */
				ds->state = ZMESH_SYNC_REJECTED;
				if (!ds->detail[0])
					(void)snprintf(ds->detail, sizeof(ds->detail),
						       "%s", reconcile_err_str(rc));
			} else if (rc == ZMESH_ERR_UNSUPPORTED) {
				ds->pushed_hash = ds->desired_hash;
				ds->retry_count = 0U;
				ds->state = ZMESH_SYNC_DEGRADED;
				(void)snprintf(ds->detail, sizeof(ds->detail),
					       "unsupported_by_proto");
			} else {
				uint8_t step = ds->retry_count < 4U ? ds->retry_count : 4U;
				ds->retry_count++;
				ds->state = ZMESH_SYNC_PENDING;
				ds->next_retry_ms = now_ms + k_retry_backoff_ms[step];
				(void)snprintf(ds->detail, sizeof(ds->detail),
					       "%s", reconcile_err_str(rc));
			}
		}

		if (node_touched && budget > 0U)
			budget--;
	}
}

void zmesh_reconcile_force(struct zmeshd_state *st,
			   const uint8_t *opt_al_mac,
			   uint64_t now_ms)
{
	size_t i;
	unsigned int d;

	if (!st || !st->mgmt)
		return;

	if (!opt_al_mac || zmesh_mac_is_zero(opt_al_mac)) {
		for (d = 0U; d < (unsigned int)ZMESH_DOM_COUNT; ++d) {
			st->mgmt->local_dom[d].pushed_hash = 0U;
			st->mgmt->local_dom[d].retry_count = 0U;
			st->mgmt->local_dom[d].next_retry_ms = now_ms;
		}
	}

	for (i = 0U; i < ZMESH_AC_MAX_NODES; ++i) {
		struct zmesh_node_shadow *sh = &st->mgmt->shadows[i];
		if (!sh->used)
			continue;
		if (opt_al_mac && !zmesh_mac_is_zero(opt_al_mac) &&
		    memcmp(sh->al_mac, opt_al_mac, 6U) != 0)
			continue;
		for (d = 0U; d < (unsigned int)ZMESH_DOM_COUNT; ++d) {
			sh->dom[d].pushed_hash = 0U;
			sh->dom[d].retry_count = 0U;
			sh->dom[d].next_retry_ms = now_ms;
			if (sh->dom[d].state == ZMESH_SYNC_REJECTED)
				sh->dom[d].state = ZMESH_SYNC_PENDING;
			sh->dom[d].detail[0] = '\0';
		}
	}
}
