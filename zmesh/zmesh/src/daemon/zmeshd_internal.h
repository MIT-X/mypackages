/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ZMESHD_INTERNAL_H
#define ZMESHD_INTERNAL_H

#include "zmesh_1905.h"
#include "zmeshd_datapath.h"
#include "zmeshd_ipc.h"
#include "zmeshd_ir.h"
#include "zmeshd_local_hapd.h"
#include "zmeshd_net.h"
#include "zmesh_mgmt.h"
#include "zmesh_reconcile.h"
#include "zmesh_rrm_wids.h"
#include "zmeshd_roam.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__GNUC__) || defined(__clang__)
#define ZMESH_NOINLINE __attribute__((noinline))
#else
#define ZMESH_NOINLINE
#endif

/* Standard EasyMesh TLV 0x96 helper provided by zmesh_1905.c */
extern bool zmesh_1905_parse_sta_link_metrics(const uint8_t *val, size_t len,
					      struct zmesh_client_ir *out);

#define ZMESH_BEACON_INTERVAL_MS     10000ULL
#define ZMESH_TOPO_QUERY_INTERVAL_MS 30000ULL
#define ZMESH_NODE_TIMEOUT_MS        60000ULL
#define ZMESH_TICK_INTERVAL_MS       500ULL
#define ZMESH_MAX_REMOTE_CLIENTS     64U
#define ZMESH_REASM_SLOTS            8U
#define ZMESH_REASM_BUF_SZ           16384U
#define ZMESH_REASM_TIMEOUT_MS       4000ULL
#define ZMESH_1905_FRAG_MAX          1470U
#define ZMESH_UNBIND_HOLD_MS         3600000ULL
#define ZMESHD_CONF_MAX              262144U
#define ZMESH_MAX_HOOK_PROCS         4U
#define ZMESH_NR_DEBOUNCE_MS         3000ULL
/* Unicast Renews to a node that has not fetched the Wi-Fi profile (renew_tick) */
#define ZMESH_RENEW_TRIES_EXT        10U  /* zmesh-agent */
#define ZMESH_RENEW_TRIES_STD        3U   /* any other 1905 agent */
#define ZMESH_RENEW_WAIT_MS          10000U
#define ZMESH_RENEW_HEARD_MS         (ZMESH_TOPO_QUERY_INTERVAL_MS + 5000ULL)
#define ZMESH_RENEW_2G               0x01U  /* as WSC RF Bands */
#define ZMESH_RENEW_5G               0x02U
#define ZMESH_RENEW_BANDS            (ZMESH_RENEW_2G | ZMESH_RENEW_5G)
#define ZMESH_FT_MDID_ZTE            0x5254U
#define ZMESH_FT_ZTE_RESEND_MS       30000ULL


struct zmeshd_roam_cfg {
	bool             smart_connect;
	bool             band_steering;
	bool             roam_11k;
	bool             roam_11v;
	zmesh_11r_mode_t roam_11r_mode;
	uint16_t         mobility_domain;
	int8_t           roam_rssi_2g;
	int8_t           roam_rssi_5g;
	int8_t           roam_rssi_threshold;
	int8_t           roam_hysteresis;
	uint16_t         roam_cooldown_sec;
	uint32_t         roam_assoc_grace_ms;
	uint32_t         roam_accept_lock_ms;
	uint8_t          roam_weak_samples;
	bool             roam_cooldown_enable;
	bool             roam_anti_pingpong;
	uint32_t         roam_anti_pingpong_ms;
	int8_t           roam_anti_pingpong_rssi;
	uint32_t         roam_reject_backoff_ms;
	bool             roam_auto_steer;
	bool             roam_force;
	bool             fast_roam_offload;
};

#define ZMESH_SIGNAL_STALE_MS   15000U
#define ZMESH_CLIENT_TIMEOUT_MS 90000U
#define ZMESH_METRICS_KEEP_MS   15000U

struct zmesh_remote_sta {
	struct zmesh_client_ir info;
	uint64_t               last_seen_ms;
	uint64_t               signal_ms;    /* when info.signal_dbm was measured */
	uint64_t               metrics_ms;   /* last 1905 metrics report, 0 = none */
	int64_t                assoc_ms;     /* when it associated, 0 = not known */
	uint8_t                source_mask;
};

struct zmesh_cmdu_reasm {
	bool     active;
	uint8_t  src_mac[6];
	uint16_t msg_type;
	uint16_t mid;
	uint8_t  next_fid;
	uint64_t ts_ms;
	size_t   len;
	size_t   mid_tlv_rem;
	uint8_t  buf[ZMESH_REASM_BUF_SZ];
};

struct zmesh_cred_entry {
	bool                   used;
	uint8_t                al_mac[6];
	struct zmesh_node_cred cred;
};

struct zmesh_unbind_entry {
	bool     active;
	uint8_t  al_mac[6];
	uint64_t until_ms;
};

/* Has the node fetched the current Wi-Fi profile? See renew_tick(). */
struct zmesh_node_renew {
	uint8_t  bands;     /* ZMESH_RENEW_BANDS it got an M2 for since the profile was loaded */
	bool     all_bss;   /* stock ZTE: with zte_acd its M2s carry Guest and IoT too */
	bool     bh;        /* its M2s carry the wireless backhaul settings */
	bool     rcfg;      /* its M2s carry the radio settings and 11k/11v */
	bool     acl;       /* its M2s carry the MAC list */
	bool     online;    /* as of the last tick */
	uint8_t  tries;     /* unicast Renews since the profile was loaded */
	uint64_t next_ms;
};

/* Radio settings of a node (zmeshd.json, zmesh.node.action), by AL-MAC */
struct zmesh_node_rcfg {
	uint8_t                   al_mac[6];
	uint8_t                   count;
	struct zmesh_radio_cfg_ir r[ZMESH_MAX_RADIO_CFG];
};

/* More about a node than struct zmesh_node_ir has */
struct zmesh_node_ext {
	uint32_t caps;         /* ZMESH_EXT_CAP_* it announced */
	uint32_t policy;       /* intent_policy() of the last INTENT_DELTA, 0 = none */
	bool     radio_state;  /* sends RADIO_STATE: no other frame describes its radios */
	bool     down;         /* age_nodes() has seen it offline */
};


struct zmeshd_state {
	struct zmeshd_ir_ctx       ir;
	struct zmeshd_net          net;
	struct zmeshd_datapath     dp;
	struct zmeshd_local_hapd   local_hapd;
	struct zmeshd_roam_engine  roam;
	struct zmeshd_roam_cfg     roam_cfg;
	struct zmesh_wsc_session   wsc_sess;
	char                       sock_path[160];
	char                       conf_path[160];
	char                       mod_dir[160];
	char                       profile_dir[160];
	char                       hook_dir[160];
	char                       bridge[32];
	char                       local_ip[46];
	char                       default_user[32];
	char                       default_pass[65];
	bool                       cli_psk_set;
	bool                       cli_ubus_pass_set;
	bool                       wps_gate;
	char                       trusted_ports[8][16];
	size_t                     trusted_port_count;
	uint8_t                    enrolled[ZMESH_MAX_NODES][6];
	size_t                     enrolled_count;
	char                       enroll_path[160];
	uint8_t                    wsc_deny_macs[4][6];
	uint64_t                   wsc_deny_ts[4];
	struct zmesh_cred_entry    creds[ZMESH_MAX_NODES];
	struct zmesh_unbind_entry  unbound[ZMESH_MAX_NODES];
	uint64_t                   last_ip_refresh_ms;
	uint16_t                   udp_port;
	zmesh_role_t               role;
	uint64_t                   boot_ms;
	uint64_t                   last_beacon_ms;
	uint64_t                   last_topo_query_ms;
	uint64_t                   last_tick_ms;
	uint64_t                   pair_until_ms;
	uint16_t                   mid_seq;
	struct zmesh_cmdu_reasm    reasm[ZMESH_REASM_SLOTS];
	uint8_t                    tx_frag_buf[4096];
	uint8_t                    topo_resp_tlvs[4096];
	struct zmesh_radio_ir      topo_radios[ZMESH_MAX_RADIOS];
	struct zmesh_nr_entry_ir   nr_scratch[ZMESH_MAX_NR_ENTRIES];
	uint32_t                   last_topo_nr_sig;
	uint64_t                   nr_dirty_since_ms;
	bool                       nr_sync_pending;
	bool                       effective_11r;
	bool                       has_hetero_11r;
	bool                       boot_had_hetero;
	bool                       ft_state_inited;
	bool                       allow_local_wifi_exec;
	bool                       ft_files_persisted;
	bool                       last_persisted_11r;
	bool                       last_persisted_hetero;
	uint16_t                   last_persisted_mdid;
	char                       ft_block_reason[64];
	char                       last_persisted_reason[64];
	char                       ft_runtime_path[160];
	char                       cluster_state_path[160];
	int8_t                     node_ft_pushed[ZMESH_MAX_NODES];
	uint16_t                   node_ft_mdid[ZMESH_MAX_NODES];
	/*
	 * 802.11r on stock ZTE slaves: zte_ft = on now, zte_ft_used = they got
	 * it at some time (kept over restarts, also fixes the mobility domain).
	 */
	bool                       zte_ft;
	bool                       zte_ft_used;
	bool                       last_persisted_zte_ft;
	uint64_t                   zte_ft_next_ms;
	struct zmesh_node_renew    node_renew[ZMESH_MAX_NODES]; /* parallel to nodes[] */
	uint32_t                   profile_crc; /* names and keys node_renew[] is about */
	uint32_t                   profile_crc_all; /* the same with what zte_acd adds */
	uint32_t                   profile_crc_bh; /* wireless backhaul settings */
	uint32_t                   profile_policy; /* 11k, 11v and mobility domain */
	uint32_t                   profile_crc_acl; /* MAC list */
	struct zmesh_node_ext      node_ext[ZMESH_MAX_NODES]; /* parallel to nodes[] */
	struct zmesh_node_rcfg     node_rcfg[ZMESH_MAX_NODES];
	size_t                     node_rcfg_count;
	uint8_t                    bands_off;	/* bit per band: off on every node */
	uint64_t                   ft_transitions;
	uint64_t                   last_hapd_poll_ms;
	uint64_t                   nr_sync_pushes;
	struct zmesh_node_ir       nodes[ZMESH_MAX_NODES];
	struct zmesh_remote_sta    node_clients[ZMESH_MAX_NODES][ZMESH_MAX_REMOTE_CLIENTS];
	uint8_t                    node_client_cnt[ZMESH_MAX_NODES];
	size_t                     node_count;
	struct zmesh_intent_ir     intent;

	/*
	 * Fronthaul handed to agents: per-band BSS list in M2 TLV order and
	 * the primary BSS policy, read by OEM modules through the host API.
	 * fh.band[] is rebuilt from intent + fh_cfg by fronthaul_rebuild().
	 */
	struct zmesh_host_fronthaul fh;
	struct {
		char                   essid_suffix[17]; /* split-band 5G default suffix */
		struct zmesh_host_bss  guest;    /* ssid[0] == 0: off */
		struct zmesh_host_bss  iot;      /* ssid[0] == 0: off */
		bool                   hidden;
		uint8_t                acl_policy;
		/*
		 * zte_acd (default off): stock ZTE agents get the multi-BSS M2
		 * with their own M1 Manufacturer, which starts their ACD
		 * vendor queries, and answers to those. Off: neither, every
		 * agent gets the single-TLV M2 and ACD queries are ignored.
		 */
		bool                   zte_acd;
		bool                   easymesh_std;
		bool                   zte_peer_seen;
		char                   local_model[64];
	} fh_cfg;
	uint8_t                    m2_tlv_buf[2560];
	struct zmesh_intent_ir     m2_intents[ZMESH_HOST_BSS_MAX];

	/* Async roam.d child PID slots (WNOHANG reaped, capped at 4) */
	pid_t                      hook_pids[ZMESH_MAX_HOOK_PROCS];
	uint64_t                   hook_drops;

	/* Off-stack scratch buffers keeping all functions <= 1536 B stack frame */
	uint8_t                    rx_pkt_buf[1600];
	struct zmesh_tlv_index     rx_tlvs;
	struct zmesh_ir_event      rx_ev;
	struct zmesh_node_ir       rx_wnode;
	struct zmesh_tx_frame      rpc_tx;
	char                       rpc_hex_buf[3200];

	uint64_t                   rpc_count;
	uint64_t                   roam_events;
	uint64_t                   roam_hooks_ran;
	char                       last_roam_mac[20];
	uint64_t                   last_roam_ms;
	uint64_t                   wsc_handshakes;
	uint64_t                   sync_count;
	/* For modules (host API): runtime dir, reload count, unit state */
	char                       run_dir[160];
	uint32_t                   conf_gen;
	bool                       fttr_master;
	/*
	 * Mesh off, zmeshd runs only for modules that manage devices on their
	 * own sockets (--mgmt-only): no 1905 L2/UDP, no datapath, no local
	 * hostapd, no Renew; IPC and module poll entries only.
	 */
	bool                       mgmt_only;
	uint8_t                    bh_policy; /* ZMESH_BH_MODE_*: survives st->bh wipe for EasyMesh WDS */
	struct zmesh_wsc_backhaul  bh;	/* for the slaves, present: not wired only */

	/* Enterprise AC v3.1 store, 6-domain reconciler scratch & off-stack poll buffers */
	struct zmesh_mgmt_ctx             *mgmt;
	struct zmesh_node_plan             ac_plan_scratch;
	struct zmesh_action_ir             ac_act_scratch;
	struct zmesh_ext_ac_vap_plan_msg   ac_vap_msg_scratch;
	struct zmesh_ext_ac_port_vlan_msg  ac_pv_msg_scratch;
	struct zmesh_ext_ac_qos_limit_msg  ac_qos_msg_scratch;
	uint32_t                           ac_tx_seq;
	struct pollfd                      poll_pfds[4U + ZMESHD_LOCAL_MAX_VAPS + ZMESHD_IR_MAX_MOD_PFDS];
	int                                poll_hapd_fds[ZMESHD_LOCAL_MAX_VAPS];
	struct zmesh_mod_host_api          poll_host_api;
	bool (*may_reconcile_fn)(struct zmeshd_state *st, const struct zmesh_node_ir *nd);
	void (*build_host_api_fn)(struct zmeshd_state *st, struct zmesh_mod_host_api *host);
	bool (*renew_node_fn)(struct zmeshd_state *st, size_t idx);
	zmesh_err_t (*send_l2_fn)(struct zmeshd_net *net, const uint8_t dst_mac[6],
				  uint16_t ethertype, const uint8_t *payload, size_t len);
	void (*on_wids_report_fn)(struct zmeshd_state *st, const uint8_t node_al[6],
				  const struct zmesh_ext_ac_wids_report_msg *rpt);
	zmesh_err_t (*steer_sta_fn)(struct zmeshd_state *st, uint8_t src_slot,
				    uint8_t src_band, const uint8_t dst_owner_al[6],
				    const struct zmesh_roam_req_ir *rreq, uint64_t now_ms);
	zmesh_err_t (*reconcile_exec_cb)(struct zmeshd_state *st,
					 struct zmesh_node_ir *nd,
					 zmesh_reconcile_dom_t dom,
					 const struct zmesh_node_plan *plan,
					 void *user_ctx);
	void                      *reconcile_exec_ctx;
};

#ifdef ZMESHD_NO_MAIN
#define ZMESHD_FUNC static
#else
#define ZMESHD_FUNC __attribute__((visibility("hidden")))
#define age_nodes zmeshd_priv_age_nodes
#define band_name zmeshd_priv_band_name
#define broadcast_autocfg_renew zmeshd_priv_broadcast_autocfg_renew
#define bssid_channel zmeshd_priv_bssid_channel
#define build_host_api zmeshd_priv_build_host_api
#define clear_node_unbound zmeshd_priv_clear_node_unbound
#define decode_hex zmeshd_priv_decode_hex
#define dp_on_port_roam zmeshd_priv_dp_on_port_roam
#define dp_should_ignore_mac zmeshd_priv_dp_should_ignore_mac
#define effective_radio_ssid zmeshd_priv_effective_radio_ssid
#define enrolled_load zmeshd_priv_enrolled_load
#define enrolled_remove zmeshd_priv_enrolled_remove
#define ensure_parent_dir zmeshd_priv_ensure_parent_dir
#define find_node_idx zmeshd_priv_find_node_idx
#define find_node_idx_by_host zmeshd_priv_find_node_idx_by_host
#define fronthaul_rebuild zmeshd_priv_fronthaul_rebuild
#define ft_push_forget zmeshd_priv_ft_push_forget
#define get_bridge_ipv4 zmeshd_priv_get_bridge_ipv4
#define handle_rpc zmeshd_priv_handle_rpc
#define host_find_node zmeshd_priv_host_find_node
#define host_find_or_add_node zmeshd_priv_host_find_or_add_node
#define host_get_node_cred zmeshd_priv_host_get_node_cred
#define host_is_node_unbound zmeshd_priv_host_is_node_unbound
#define host_next_mid zmeshd_priv_host_next_mid
#define host_peer_admitted zmeshd_priv_host_peer_admitted
#define host_report_client zmeshd_priv_host_report_client
#define host_send_autocfg_resp zmeshd_priv_host_send_autocfg_resp
#define host_send_cmdu_frag zmeshd_priv_host_send_cmdu_frag
#define host_send_ctrl_topo_resp zmeshd_priv_host_send_ctrl_topo_resp
#define host_send_l2 zmeshd_priv_host_send_l2
#define host_send_topo_query zmeshd_priv_host_send_topo_query
#define init_default_roam_cfg zmeshd_priv_init_default_roam_cfg
#define is_valid_wireless_steer_target zmeshd_priv_is_valid_wireless_steer_target
#define json_get_bool zmeshd_priv_json_get_bool
#define json_get_int zmeshd_priv_json_get_int
#define json_get_str zmeshd_priv_json_get_str
#define load_json_config zmeshd_priv_load_json_config
#define mark_node_unbound zmeshd_priv_mark_node_unbound
#define node_has_11r zmeshd_priv_node_has_11r
#define node_has_verified_radio_bssids zmeshd_priv_node_has_verified_radio_bssids
#define node_is_wsc_agent zmeshd_priv_node_is_wsc_agent
#define node_is_zte_oem zmeshd_priv_node_is_zte_oem
#define node_matches_radio_bssid zmeshd_priv_node_matches_radio_bssid
#define node_may_get_profile zmeshd_priv_node_may_get_profile
#define node_slot_remove zmeshd_priv_node_slot_remove
#define nr_crc32_step zmeshd_priv_nr_crc32_step
#define nr_push_forget zmeshd_priv_nr_push_forget
#define on_local_hapd_beacon_resp zmeshd_priv_on_local_hapd_beacon_resp
#define on_local_hapd_btm_resp zmeshd_priv_on_local_hapd_btm_resp
#define on_local_hapd_sta_ev zmeshd_priv_on_local_hapd_sta_ev
#define parse_band_str zmeshd_priv_parse_band_str
#define parse_encryption_akm zmeshd_priv_parse_encryption_akm
#define parse_radio_keys zmeshd_priv_parse_radio_keys
#define process_rx_cmdu zmeshd_priv_process_rx_cmdu
#define profile_is_set zmeshd_priv_profile_is_set
#define radio_keys_to_cfg zmeshd_priv_radio_keys_to_cfg
#define rcfg_band zmeshd_priv_rcfg_band
#define rcfg_effective zmeshd_priv_rcfg_effective
#define rcfg_find zmeshd_priv_rcfg_find
#define rcfg_put zmeshd_priv_rcfg_put
#define reap_roam_hooks zmeshd_priv_reap_roam_hooks
#define renew_one_node zmeshd_priv_renew_one_node
#define renew_profile_loaded zmeshd_priv_renew_profile_loaded
#define renew_tick zmeshd_priv_renew_tick
#define resolve_verified_node_src_bssid zmeshd_priv_resolve_verified_node_src_bssid
#define roam_11r_mode_str zmeshd_priv_roam_11r_mode_str
#define run_roam_hooks zmeshd_priv_run_roam_hooks
#define send_autocfg_renew zmeshd_priv_send_autocfg_renew
#define send_periodic_discovery zmeshd_priv_send_periodic_discovery
#define send_topo_query_to zmeshd_priv_send_topo_query_to
#define set_node_cred zmeshd_priv_set_node_cred
#define topo_local_radios zmeshd_priv_topo_local_radios
#define upsert_node_idx zmeshd_priv_upsert_node_idx
#define wipe_node_cred zmeshd_priv_wipe_node_cred
#define zmeshd_collect_roam_cand_pool zmeshd_priv_zmeshd_collect_roam_cand_pool
#define zmeshd_dispatch_unicast_steer zmeshd_priv_zmeshd_dispatch_unicast_steer
#define zmeshd_ft_mdid zmeshd_priv_zmeshd_ft_mdid
#define zmeshd_load_cluster_ft_state zmeshd_priv_zmeshd_load_cluster_ft_state
#define zmeshd_locate_sta_owner zmeshd_priv_zmeshd_locate_sta_owner
#define zmeshd_reconcile_11k_neighbors zmeshd_priv_zmeshd_reconcile_11k_neighbors
#define zmeshd_reconcile_ft_state zmeshd_priv_zmeshd_reconcile_ft_state
#define zmeshd_run_roam_arbitrator_tick zmeshd_priv_zmeshd_run_roam_arbitrator_tick
#endif

ZMESHD_FUNC void age_nodes(struct zmeshd_state *st, uint64_t now_ms);
ZMESHD_FUNC const char * band_name(uint8_t b);
ZMESHD_FUNC bool broadcast_autocfg_renew(struct zmeshd_state *st);
ZMESHD_FUNC uint8_t bssid_channel(const struct zmeshd_state *st, const uint8_t bssid[6]);
ZMESHD_FUNC void build_host_api(struct zmeshd_state *st, struct zmesh_mod_host_api *host);
ZMESHD_FUNC void clear_node_unbound(struct zmeshd_state *st, const uint8_t al_mac[6]);
ZMESHD_FUNC size_t decode_hex(const char *hex, uint8_t *out, size_t out_cap);
ZMESHD_FUNC void dp_on_port_roam(const uint8_t sta_mac[6],
			    uint32_t old_ifindex, const char *old_ifname,
			    uint32_t new_ifindex, const char *new_ifname,
			    void *ctx);
ZMESHD_FUNC bool dp_should_ignore_mac(const uint8_t mac[6], void *ctx);
ZMESHD_FUNC const char * effective_radio_ssid(const struct zmeshd_state *st,
					const struct zmesh_radio_ir *r);
ZMESHD_FUNC void ensure_parent_dir(const char *path);
ZMESHD_FUNC int find_node_idx(const struct zmeshd_state *st, const uint8_t al_mac[6]);
ZMESHD_FUNC int find_node_idx_by_host(const struct zmeshd_state *st, const char *host_str);
ZMESHD_FUNC void fronthaul_rebuild(struct zmeshd_state *st);
ZMESHD_FUNC void ft_push_forget(struct zmeshd_state *st, size_t idx);
ZMESHD_FUNC void get_bridge_ipv4(const char *ifname, char out[46]);
ZMESHD_FUNC void handle_rpc(struct zmeshd_state *st, const char *req, char *resp, size_t resp_sz);
ZMESHD_FUNC struct zmesh_node_ir * host_find_node(void *host_ctx, const uint8_t al_mac[6]);
ZMESHD_FUNC struct zmesh_node_ir * host_find_or_add_node(void *host_ctx,
						   const uint8_t al_mac[6],
						   const char *proto_id);
ZMESHD_FUNC bool host_get_node_cred(void *host_ctx,
			       const uint8_t al_mac[6],
			       const char *mgmt_ip,
			       struct zmesh_node_cred *out);
ZMESHD_FUNC bool host_is_node_unbound(void *host_ctx, const uint8_t al_mac[6]);
ZMESHD_FUNC uint16_t host_next_mid(void *host_ctx);
ZMESHD_FUNC void host_report_client(void *host_ctx, const uint8_t node_al[6],
			       const struct zmesh_client_ir *cli);
ZMESHD_FUNC int host_send_cmdu_frag(void *host_ctx, const uint8_t dst_mac[6],
			       uint16_t msg_type, uint16_t mid, uint8_t flags,
			       const uint8_t *tlv_buf, size_t tlv_len);
ZMESHD_FUNC int host_send_l2(void *host_ctx, const uint8_t dst_mac[6], uint16_t ethertype,
			const uint8_t *payload, size_t len);
ZMESHD_FUNC void init_default_roam_cfg(struct zmeshd_roam_cfg *rc);
ZMESHD_FUNC bool is_valid_wireless_steer_target(const struct zmeshd_state *st,
					   const uint8_t dst_bssid[6]);
ZMESHD_FUNC bool json_get_bool(const char *json, const char *key, bool *out);
ZMESHD_FUNC bool json_get_int(const char *json, const char *key, int *out);
ZMESHD_FUNC bool json_get_str(const char *json, const char *key, char *out, size_t out_sz);
ZMESHD_FUNC bool load_json_config(struct zmeshd_state *st, const char *conf_path);
ZMESHD_FUNC void mark_node_unbound(struct zmeshd_state *st, const uint8_t al_mac[6]);
ZMESHD_FUNC bool node_has_11r(const struct zmeshd_state *st, const struct zmesh_node_ir *nd);
ZMESHD_FUNC bool node_has_verified_radio_bssids(const struct zmesh_node_ir *nd);
ZMESHD_FUNC bool node_is_zte_oem(const struct zmesh_node_ir *nd);
ZMESHD_FUNC bool node_matches_radio_bssid(const struct zmesh_node_ir *nd,
				     const uint8_t bssid[6]);
ZMESHD_FUNC bool node_may_get_profile(struct zmeshd_state *st, const struct zmesh_node_ir *nd);
ZMESHD_FUNC void node_slot_remove(struct zmeshd_state *st, size_t idx);
ZMESHD_FUNC uint32_t nr_crc32_step(uint32_t crc, const void *data, size_t len);
ZMESHD_FUNC void nr_push_forget(struct zmeshd_state *st, size_t idx);
ZMESHD_FUNC void on_local_hapd_beacon_resp(const uint8_t sta_mac[6], uint8_t token,
				      uint8_t mode, const uint8_t bssid[6],
				      uint8_t rcpi, void *ctx);
ZMESHD_FUNC void on_local_hapd_btm_resp(const uint8_t sta_mac[6],
				   const uint8_t src_bssid[6],
				   uint8_t status_code,
				   const uint8_t target_bssid[6],
				   void *ctx);
ZMESHD_FUNC void on_local_hapd_sta_ev(const uint8_t sta_mac[6],
				 const uint8_t bssid[6],
				 const char *ifname,
				 bool connected,
				 void *ctx);
ZMESHD_FUNC bool parse_band_str(const char *s, uint8_t *band, uint8_t *subband);
ZMESHD_FUNC uint8_t parse_encryption_akm(const char *enc);
ZMESHD_FUNC const char * parse_radio_keys(const char *json, struct zmesh_action_ir *act);
ZMESHD_FUNC zmesh_err_t process_rx_cmdu(struct zmeshd_state *st,
				   const uint8_t src_mac[6], const uint8_t dst_mac[6],
				   uint16_t ethertype,
				   const uint8_t *payload, size_t payload_len,
				   struct zmesh_ir_event *ev_out);
ZMESHD_FUNC bool profile_is_set(const struct zmeshd_state *st);
ZMESHD_FUNC const char * radio_keys_to_cfg(const struct zmesh_action_ir *act,
				     struct zmesh_radio_cfg_ir *rc);
ZMESHD_FUNC const struct zmesh_radio_cfg_ir * rcfg_band(const struct zmesh_node_rcfg *n,
						  uint8_t band, uint8_t subband);
ZMESHD_FUNC void rcfg_effective(const struct zmeshd_state *st, const uint8_t al_mac[6],
			   struct zmesh_node_rcfg *out);
ZMESHD_FUNC const struct zmesh_node_rcfg * rcfg_find(const struct zmesh_node_rcfg *tab, size_t cnt,
					       const uint8_t al_mac[6]);
ZMESHD_FUNC bool rcfg_put(struct zmesh_node_rcfg *tab, size_t *cnt, const uint8_t al_mac[6],
		     const struct zmesh_radio_cfg_ir *rc);
ZMESHD_FUNC void reap_roam_hooks(struct zmeshd_state *st);
ZMESHD_FUNC bool renew_one_node(struct zmeshd_state *st, size_t idx);
ZMESHD_FUNC void resolve_verified_node_src_bssid(const struct zmesh_node_ir *nd,
					    const uint8_t hint_bssid[6],
					    uint8_t hint_band,
					    uint8_t out_bssid[6]);
ZMESHD_FUNC const char * roam_11r_mode_str(zmesh_11r_mode_t m);
ZMESHD_FUNC int run_roam_hooks(struct zmeshd_state *st,
			  const char *sta_mac, const char *dst_bssid,
			  const char *old_ifname, const char *new_ifname);
ZMESHD_FUNC int host_send_autocfg_resp(void *host_ctx, const uint8_t dst_mac[6],
				       uint16_t mid, uint8_t band, bool include_ext);
ZMESHD_FUNC int host_send_ctrl_topo_resp(void *host_ctx, const uint8_t dst_mac[6],
					 uint16_t mid, bool include_ext);
ZMESHD_FUNC int host_send_topo_query(void *host_ctx, const uint8_t dst_mac[6]);
ZMESHD_FUNC bool send_autocfg_renew(struct zmeshd_state *st, const uint8_t dst_mac[6], uint8_t rf);
ZMESHD_FUNC void send_periodic_discovery(struct zmeshd_state *st);
ZMESHD_FUNC void send_topo_query_to(struct zmeshd_state *st, const uint8_t dst_mac[6]);
ZMESHD_FUNC void set_node_cred(struct zmeshd_state *st,
			  const uint8_t al_mac[6],
			  const char *host_str,
			  uint16_t port,
			  const char *user,
			  const char *pass);
ZMESHD_FUNC size_t topo_local_radios(struct zmeshd_state *st);
ZMESHD_FUNC int upsert_node_idx(struct zmeshd_state *st,
			   const struct zmesh_node_ir *in,
			   bool *is_new_out);
ZMESHD_FUNC void wipe_node_cred(struct zmeshd_state *st,
			   const uint8_t al_mac[6],
			   const char *host_str);
ZMESHD_FUNC size_t zmeshd_collect_roam_cand_pool(struct zmeshd_state *st);
ZMESHD_FUNC zmesh_err_t zmeshd_dispatch_unicast_steer(struct zmeshd_state *st,
						 uint8_t src_slot,
						 uint8_t src_band,
						 const uint8_t dst_owner_al[6],
						 const struct zmesh_roam_req_ir *rreq,
						 uint64_t now_ms);
ZMESHD_FUNC uint16_t zmeshd_ft_mdid(const struct zmeshd_state *st);
ZMESHD_FUNC void zmeshd_load_cluster_ft_state(struct zmeshd_state *st);
ZMESHD_FUNC bool zmeshd_locate_sta_owner(const struct zmeshd_state *st,
				    const uint8_t sta_mac[6],
				    uint8_t *slot_out,
				    uint8_t src_bssid_out[6],
				    uint8_t *band_out);
ZMESHD_FUNC void zmeshd_reconcile_11k_neighbors(struct zmeshd_state *st,
					   uint64_t now_ms, bool force_now);
ZMESHD_FUNC void zmeshd_reconcile_ft_state(struct zmeshd_state *st, uint64_t now_ms);
ZMESHD_FUNC void zmeshd_run_roam_arbitrator_tick(struct zmeshd_state *st, uint64_t now_ms);
#ifndef ZMESH_NO_WSC
ZMESHD_FUNC void enrolled_load(struct zmeshd_state *st);
ZMESHD_FUNC void enrolled_remove(struct zmeshd_state *st, const uint8_t mac[6]);
ZMESHD_FUNC bool host_peer_admitted(void *host_ctx, const uint8_t src_mac[6]);
ZMESHD_FUNC bool node_is_wsc_agent(const struct zmesh_node_ir *nd);
ZMESHD_FUNC void renew_profile_loaded(struct zmeshd_state *st);
ZMESHD_FUNC void renew_tick(struct zmeshd_state *st, uint64_t now_ms);
#endif

#endif /* ZMESHD_INTERNAL_H */
