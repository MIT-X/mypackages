/* SPDX-License-Identifier: GPL-2.0-only */
/* zmeshd_main.c — ZMesh Controller Resident Daemon event loop & IPC entry */
#include "zmeshd_internal.h"

#ifdef ZMESHD_NO_MAIN
#include "zmeshd_cfg_nodes.c"
#include "zmeshd_roam_ctrl.c"
#include "zmeshd_1905_wsc.c"
#include "zmesh_rpc.c"
#endif

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_reload = 0;

static void on_signal(int sig)
{
	if (sig == SIGHUP)
		g_reload = 1;
	else if (sig == SIGCHLD)
		(void)0; /* Interrupt poll() so main loop reaps exited children immediately */
	else
		g_stop = 1;
}


static int open_ipc_socket(const char *sock_path)
{
	int fd;
	struct sockaddr_un addr;
	size_t plen;

	ensure_parent_dir(sock_path);
	(void)unlink(sock_path);

	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	plen = strlen(sock_path);
	if (plen >= sizeof(addr.sun_path)) {
		(void)close(fd);
		return -1;
	}
	memcpy(addr.sun_path, sock_path, plen + 1U);
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 8) != 0) {
		(void)close(fd);
		return -1;
	}
	(void)chmod(sock_path, 0660);
	return fd;
}

static void write_all(int fd, const char *buf, size_t len)
{
	size_t off = 0U;

	while (off < len) {
		ssize_t w = send(fd, buf + off, len - off, 0);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (w == 0)
			break;
		off += (size_t)w;
	}
}

static void serve_client(struct zmeshd_state *st, int cfd)
{
	char *req = (char *)malloc(ZMESH_IPC_MAX_REQ);
	char *resp = (char *)malloc(ZMESH_IPC_MAX_RESP);
	ssize_t n;

	if (!req || !resp) {
		free(req);
		free(resp);
		return;
	}
	do {
		n = recv(cfd, req, ZMESH_IPC_MAX_REQ - 1U, 0);
	} while (n < 0 && errno == EINTR);
	if (n > 0) {
		req[n] = '\0';
		resp[0] = '\0';
		handle_rpc(st, req, resp, ZMESH_IPC_MAX_RESP);
		write_all(cfd, resp, strlen(resp));
	}
	free(req);
	free(resp);
}

static void print_usage(const char *prog)
{
	fprintf(stderr,
		"Usage: %s [options]\n"
		"  --sock <path>         Unix JSON-RPC socket (default %s)\n"
		"  --config <path>       JSON runtime config (default %s)\n"
		"  --mod-dir <dir>       Dynamic .so modules dir (default %s)\n"
		"  --profile-dir <dir>   JSON device profiles dir (default %s)\n"
		"  --hook-dir <dir>      Roam hooks dir (default %s)\n"
		"  --bridge <ifname>     LAN bridge interface (default br-lan)\n"
		"  --role <role>         controller | agent | auto\n"
		"  --ssid <ssid>         Cluster Wi-Fi SSID (default ZMesh)\n"
		"  --psk <passphrase>    Cluster Wi-Fi WPA2/WPA3 passphrase\n"
		"  --encryption <mode>   sae-mixed | psk2 | sae | none (default sae-mixed)\n"
		"  --ubus-user <user>    Default OpenWrt/QWRT ubus username (default root)\n"
		"  --ubus-pass <pass>    Default OpenWrt/QWRT ubus password\n"
		"  --udp-port <port>     Optional UDP fallback port (0=disabled, e.g. 19051)\n"
		"  --mgmt-only           Mesh off: only IPC and module device management\n"
		"  --dump-modules        Print loaded modules & profiles JSON and exit\n",
		prog, ZMESH_DEFAULT_SOCK_PATH, ZMESH_DEFAULT_CONF_PATH,
		ZMESH_DEFAULT_MOD_DIR, ZMESH_DEFAULT_PROFILE_DIR, ZMESH_DEFAULT_HOOK_DIR);
}

/* Modules keep their files next to the IPC socket (/var/run/zmesh). */
static void set_run_dir(struct zmeshd_state *st)
{
	char *slash;

	(void)snprintf(st->run_dir, sizeof(st->run_dir), "%s", st->sock_path);
	slash = strrchr(st->run_dir, '/');
	if (slash && slash != st->run_dir)
		*slash = '\0';
	else
		(void)snprintf(st->run_dir, sizeof(st->run_dir), "/var/run/zmesh");
}

/*
 * Management-only loop (Mesh off): the IPC socket and the module poll
 * entries, nothing that talks 1905 or touches Wi-Fi. Module timers run
 * from on_pollfds; on_tick is not called (no node table to work on).
 */
static void run_mgmt_only(struct zmeshd_state *st, int lfd)
{
	fprintf(stderr, "zmeshd: management-only mode (Mesh off): no 1905, no Wi-Fi\n");
	while (!g_stop) {
		struct pollfd *pfds = st->poll_pfds;
		size_t mcnt, i;
		int tmo = 500, prc;

		if (g_reload) {
			g_reload = 0;
			(void)load_json_config(st, st->conf_path);
			st->conf_gen++;
		}
		pfds[0].fd = lfd;
		pfds[0].events = POLLIN;
		pfds[0].revents = 0;
		mcnt = zmeshd_ir_fill_pollfds(&st->ir, pfds + 1, ZMESHD_IR_MAX_MOD_PFDS, &tmo);
		if (tmo < 0 || tmo > 500)
			tmo = 500;
		prc = poll(pfds, (nfds_t)(1U + mcnt), tmo);
		if (prc <= 0)
			for (i = 0U; i < 1U + mcnt; ++i)
				pfds[i].revents = 0;
		build_host_api(st, &st->poll_host_api);
		zmeshd_ir_dispatch_pollfds(&st->ir, &st->poll_host_api, pfds + 1, mcnt);
		if (pfds[0].revents & POLLIN) {
			int cfd = accept(lfd, NULL, NULL);

			if (cfd >= 0) {
				serve_client(st, cfd);
				(void)close(cfd);
			}
		}
		reap_roam_hooks(st);
	}
}

static struct zmeshd_state *zmeshd_state_alloc(void)
{
	struct zmeshd_state *st = (struct zmeshd_state *)calloc(1U, sizeof(*st));

	if (!st)
		return NULL;
	zmeshd_ir_init(&st->ir);
	init_default_roam_cfg(&st->roam_cfg);
	(void)snprintf(st->sock_path, sizeof(st->sock_path), "%s", ZMESH_DEFAULT_SOCK_PATH);
	(void)snprintf(st->run_dir, sizeof(st->run_dir), "/var/run/zmesh");
	(void)snprintf(st->conf_path, sizeof(st->conf_path), "%s", ZMESH_DEFAULT_CONF_PATH);
	(void)snprintf(st->mod_dir, sizeof(st->mod_dir), "%s", ZMESH_DEFAULT_MOD_DIR);
	(void)snprintf(st->profile_dir, sizeof(st->profile_dir), "%s", ZMESH_DEFAULT_PROFILE_DIR);
	(void)snprintf(st->hook_dir, sizeof(st->hook_dir), "%s", ZMESH_DEFAULT_HOOK_DIR);
	(void)snprintf(st->bridge, sizeof(st->bridge), "br-lan");
	(void)snprintf(st->default_user, sizeof(st->default_user), "root");
	(void)snprintf(st->ft_block_reason, sizeof(st->ft_block_reason), "none");
	st->wps_gate = true;
	{
		const char *sdir = getenv("ZMESH_STATE_DIR");
		(void)snprintf(st->enroll_path, sizeof(st->enroll_path), "%s/enrolled",
			       (sdir && sdir[0]) ? sdir : "/etc/zmesh");
	}
	memset(st->node_ft_pushed, -1, sizeof(st->node_ft_pushed));
#ifndef ZMESHD_NO_MAIN
	(void)snprintf(st->ft_runtime_path, sizeof(st->ft_runtime_path),
		       "/var/run/zmesh/ft_runtime.json");
	(void)snprintf(st->cluster_state_path, sizeof(st->cluster_state_path),
		       "/etc/zmesh/roam_cluster_state.json");
	st->allow_local_wifi_exec = true;
#endif
	st->role = ZMESH_ROLE_CONTROLLER;
	st->boot_ms = zmesh_mono_ms();
	(void)snprintf(st->intent.ssid, sizeof(st->intent.ssid), "ZMesh");
	st->intent.akm_mask = parse_encryption_akm("sae-mixed");
	st->intent.band_steering = true;
	st->intent.roam_11k = true;
	st->intent.roam_11v = true;
	st->intent.mdid = 0x5A4DU;

	zmeshd_datapath_init(&st->dp, st->bridge, st->roam_cfg.fast_roam_offload);
	st->dp.ignore_mac_cb = dp_should_ignore_mac;
	st->dp.ignore_mac_ctx = st;
	st->dp.on_port_roam_cb = dp_on_port_roam;
	st->dp.on_port_roam_ctx = st;
	zmeshd_local_hapd_init(&st->local_hapd, "/var/run/hostapd", "/var/run/zmesh");
	st->local_hapd.on_sta_ev = on_local_hapd_sta_ev;
	st->local_hapd.on_btm_resp = on_local_hapd_btm_resp;
	st->local_hapd.on_beacon_resp = on_local_hapd_beacon_resp;
	st->local_hapd.cb_ctx = st;
	zmeshd_roam_init(&st->roam);
	st->mgmt = zmesh_mgmt_create();
	st->may_reconcile_fn = node_may_get_profile;
	st->build_host_api_fn = build_host_api;
#ifndef ZMESH_NO_WSC
	st->renew_node_fn = renew_one_node;
#endif
	st->send_l2_fn = zmeshd_net_send_l2;
	st->on_wids_report_fn = zmesh_wids_on_report_cb;
	st->steer_sta_fn = zmeshd_dispatch_unicast_steer;
	return st;
}

static void zmeshd_state_free(struct zmeshd_state *st)
{
	if (!st)
		return;
	reap_roam_hooks(st);
	zmeshd_local_hapd_close(&st->local_hapd);
	zmeshd_datapath_close(&st->dp);
	zmeshd_net_close(&st->net);
#ifndef ZMESH_NO_WSC
	zmesh_wsc_session_clear(&st->wsc_sess);
#endif
	zmesh_wipe_secret(st->default_pass, sizeof(st->default_pass));
	zmesh_wipe_secret(st->creds, sizeof(st->creds));
	zmesh_mgmt_destroy(st->mgmt);
	st->mgmt = NULL;
	zmeshd_ir_destroy(&st->ir);
	free(st);
}

#ifndef ZMESHD_NO_MAIN
ZMESH_NOINLINE
static void install_daemon_signals(void)
{
	struct sigaction sa_chld;

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGPIPE, SIG_IGN);
	memset(&sa_chld, 0, sizeof(sa_chld));
	sa_chld.sa_handler = on_signal;
	sigemptyset(&sa_chld.sa_mask);
	sa_chld.sa_flags = SA_NOCLDSTOP;
	(void)sigaction(SIGCHLD, &sa_chld, NULL);
}

int main(int argc, char **argv)
{
	struct zmeshd_state *st;
	int i, lfd;
	bool dump_only = false;
	uint16_t extra_ets[16];
	size_t extra_cnt;

	st = zmeshd_state_alloc();
	if (!st)
		return 1;

	/* Pass 1: Locate --config early so explicit CLI flags override JSON defaults */
	for (i = 1; i + 1 < argc; ++i) {
		if (strcmp(argv[i], "--config") == 0)
			(void)snprintf(st->conf_path, sizeof(st->conf_path), "%s", argv[++i]);
	}
	(void)load_json_config(st, st->conf_path);
#ifndef ZMESH_NO_WSC
	enrolled_load(st);
#endif

	/* Pass 2: Apply CLI arguments */
	for (i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--sock") == 0 && i + 1 < argc)
			(void)snprintf(st->sock_path, sizeof(st->sock_path), "%s", argv[++i]);
		else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc)
			++i;
		else if (strcmp(argv[i], "--mod-dir") == 0 && i + 1 < argc)
			(void)snprintf(st->mod_dir, sizeof(st->mod_dir), "%s", argv[++i]);
		else if (strcmp(argv[i], "--profile-dir") == 0 && i + 1 < argc)
			(void)snprintf(st->profile_dir, sizeof(st->profile_dir), "%s", argv[++i]);
		else if (strcmp(argv[i], "--hook-dir") == 0 && i + 1 < argc)
			(void)snprintf(st->hook_dir, sizeof(st->hook_dir), "%s", argv[++i]);
		else if (strcmp(argv[i], "--bridge") == 0 && i + 1 < argc)
			(void)snprintf(st->bridge, sizeof(st->bridge), "%s", argv[++i]);
		else if (strcmp(argv[i], "--ssid") == 0 && i + 1 < argc)
			(void)snprintf(st->intent.ssid, sizeof(st->intent.ssid), "%s", argv[++i]);
		else if (strcmp(argv[i], "--psk") == 0 && i + 1 < argc) {
			(void)snprintf(st->intent.passphrase, sizeof(st->intent.passphrase), "%s", argv[++i]);
			st->cli_psk_set = true;
		} else if (strcmp(argv[i], "--encryption") == 0 && i + 1 < argc)
			st->intent.akm_mask = parse_encryption_akm(argv[++i]);
		else if (strcmp(argv[i], "--ubus-user") == 0 && i + 1 < argc)
			(void)snprintf(st->default_user, sizeof(st->default_user), "%s", argv[++i]);
		else if (strcmp(argv[i], "--ubus-pass") == 0 && i + 1 < argc) {
			(void)snprintf(st->default_pass, sizeof(st->default_pass), "%s", argv[++i]);
			st->cli_ubus_pass_set = true;
		} else if (strcmp(argv[i], "--udp-port") == 0 && i + 1 < argc)
			st->udp_port = (uint16_t)atoi(argv[++i]);
		else if (strcmp(argv[i], "--role") == 0 && i + 1 < argc) {
			const char *r = argv[++i];
			if (strcmp(r, "agent") == 0)
				st->role = ZMESH_ROLE_AGENT;
			else if (strcmp(r, "auto") == 0)
				st->role = ZMESH_ROLE_AUTO;
			else
				st->role = ZMESH_ROLE_CONTROLLER;
		} else if (strcmp(argv[i], "--dump-modules") == 0)
			dump_only = true;
		else if (strcmp(argv[i], "--mgmt-only") == 0)
			st->mgmt_only = true;
		else {
			print_usage(argv[0]);
			zmeshd_state_free(st);
			return 2;
		}
	}

	set_run_dir(st);

	zmeshd_ir_register_builtins(&st->ir);
	(void)zmeshd_ir_scan_module_dir(&st->ir, st->mod_dir);
	(void)zmeshd_ir_scan_profile_dir(&st->ir, st->profile_dir);

	if (dump_only) {
		char *buf = (char *)malloc(32768U);
		if (buf) {
			(void)zmeshd_ir_dump_json(&st->ir, buf, 32768U);
			printf("%s\n", buf);
			free(buf);
		}
		zmeshd_state_free(st);
		return 0;
	}

	install_daemon_signals();

	if (st->mgmt_only) {
		/* sockets stay closed (-1); only the fields are set */
		zmeshd_net_init(&st->net, st->bridge, st->udp_port);
		lfd = open_ipc_socket(st->sock_path);
		if (lfd < 0) {
			fprintf(stderr, "zmeshd: failed to bind %s: %s\n", st->sock_path,
				strerror(errno));
			zmeshd_state_free(st);
			return 1;
		}
		run_mgmt_only(st, lfd);
		(void)close(lfd);
		(void)unlink(st->sock_path);
		zmeshd_state_free(st);
		return 0;
	}

	zmeshd_load_cluster_ft_state(st);
	zmeshd_reconcile_ft_state(st, st->boot_ms);
	(void)snprintf(st->dp.bridge, sizeof(st->dp.bridge), "%s", st->bridge);
	extra_cnt = zmeshd_ir_collect_ethertypes(&st->ir, extra_ets, 16U);
	zmeshd_net_init(&st->net, st->bridge, st->udp_port);
	(void)zmeshd_net_open(&st->net, extra_ets, extra_cnt);
	(void)zmeshd_datapath_open(&st->dp, &st->net);

	lfd = open_ipc_socket(st->sock_path);
	if (lfd < 0) {
		fprintf(stderr, "zmeshd: failed to bind %s: %s\n", st->sock_path, strerror(errno));
		zmeshd_state_free(st);
		return 1;
	}

	if (st->role == ZMESH_ROLE_CONTROLLER &&
	    (st->intent.passphrase[0] != '\0' || strcmp(st->intent.ssid, "ZMesh") != 0))
		(void)broadcast_autocfg_renew(st);
#ifndef ZMESH_NO_WSC
	renew_profile_loaded(st);
#endif

	while (!g_stop) {
		struct pollfd *pfds = st->poll_pfds;
		int *hapd_fds = st->poll_hapd_fds;
		size_t hapd_fd_cnt = 0U, hi, mod_pfd_cnt;
		nfds_t nfds = 0U, hapd_pfd_base = 0U, mod_pfd_base;
		int idx_ipc = -1, idx_l2 = -1, idx_udp = -1, idx_nl = -1;
		int poll_tmo = 500, prc;
		uint64_t now;

		if (g_reload) {
			g_reload = 0;
			(void)load_json_config(st, st->conf_path);
			st->conf_gen++;
#ifndef ZMESH_NO_WSC
			enrolled_load(st);
			renew_profile_loaded(st);
#endif
			zmesh_reconcile_tick(st, zmesh_mono_ms());
		}

		idx_ipc = (int)nfds;
		pfds[nfds].fd = lfd;
		pfds[nfds].events = POLLIN;
		pfds[nfds].revents = 0;
		nfds++;

		if (st->net.l2_active && st->net.l2_fd >= 0) {
			idx_l2 = (int)nfds;
			pfds[nfds].fd = st->net.l2_fd;
			pfds[nfds].events = POLLIN;
			pfds[nfds].revents = 0;
			nfds++;
		}
		if (st->net.udp_active && st->net.udp_fd >= 0) {
			idx_udp = (int)nfds;
			pfds[nfds].fd = st->net.udp_fd;
			pfds[nfds].events = POLLIN;
			pfds[nfds].revents = 0;
			nfds++;
		}
		if (st->dp.nl_ev_fd >= 0) {
			idx_nl = (int)nfds;
			pfds[nfds].fd = st->dp.nl_ev_fd;
			pfds[nfds].events = POLLIN;
			pfds[nfds].revents = 0;
			nfds++;
		}
		hapd_pfd_base = nfds;
		hapd_fd_cnt = zmeshd_local_hapd_fill_pfds(&st->local_hapd, hapd_fds,
							  ZMESHD_LOCAL_MAX_VAPS);
		for (hi = 0U; hi < hapd_fd_cnt; ++hi) {
			pfds[nfds].fd = hapd_fds[hi];
			pfds[nfds].events = POLLIN;
			pfds[nfds].revents = 0;
			nfds++;
		}
		mod_pfd_base = nfds;
		mod_pfd_cnt = zmeshd_ir_fill_pollfds(&st->ir, pfds + nfds,
						     ZMESHD_IR_MAX_MOD_PFDS, &poll_tmo);
		nfds += mod_pfd_cnt;
		if (poll_tmo < 0 || poll_tmo > 500)
			poll_tmo = 500;

		prc = poll(pfds, nfds, poll_tmo);
		build_host_api(st, &st->poll_host_api);
		if (prc <= 0)
			for (hi = 0U; hi < mod_pfd_cnt; ++hi)
				pfds[mod_pfd_base + hi].revents = 0;
		zmeshd_ir_dispatch_pollfds(&st->ir, &st->poll_host_api, pfds + mod_pfd_base,
					   mod_pfd_cnt);
		if (prc > 0) {
			now = zmesh_mono_ms();
			if (idx_nl >= 0 && (pfds[idx_nl].revents & POLLIN))
				zmeshd_datapath_pump_netlink(&st->dp, &st->net, now);
			for (hi = 0U; hi < hapd_fd_cnt; ++hi) {
				if (pfds[hapd_pfd_base + hi].revents &
				    (POLLIN | POLLERR | POLLHUP | POLLNVAL)) {
					zmeshd_local_hapd_pump_events(&st->local_hapd);
					break;
				}
			}

			if (idx_ipc >= 0 && (pfds[idx_ipc].revents & POLLIN)) {
				int cfd = accept(lfd, NULL, NULL);
				if (cfd >= 0) {
					serve_client(st, cfd);
					(void)close(cfd);
				}
			}
			if (idx_l2 >= 0 && (pfds[idx_l2].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) {
				if (pfds[idx_l2].revents & POLLIN) {
					uint8_t src[6], dst[6];
					uint16_t et = 0U;
					ssize_t rlen = zmeshd_net_recv_l2(&st->net, src, dst, &et,
									  st->rx_pkt_buf, 1536U);
					if (rlen > 0 && memcmp(src, st->net.local_mac, 6U) != 0)
						(void)process_rx_cmdu(st, src, dst, et,
								      st->rx_pkt_buf, (size_t)rlen, NULL);
				}
				if (pfds[idx_l2].revents & (POLLERR | POLLHUP | POLLNVAL)) {
					int serr = 0;
					socklen_t slen = sizeof(serr);
					(void)getsockopt(st->net.l2_fd, SOL_SOCKET, SO_ERROR, &serr, &slen);
					if (pfds[idx_l2].revents & (POLLHUP | POLLNVAL) ||
					    serr == ENETDOWN || serr == ENXIO || serr == ENODEV) {
						zmeshd_net_close(&st->net);
						zmeshd_net_init(&st->net, st->bridge, st->udp_port);
						(void)zmeshd_net_open(&st->net, extra_ets, extra_cnt);
						zmeshd_datapath_sync_bridge_ports(&st->dp, &st->net);
					}
					(void)poll(NULL, 0, 100);
				}
			}
			if (idx_udp >= 0 && (pfds[idx_udp].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) {
				if (pfds[idx_udp].revents & POLLIN) {
					uint8_t src_al[6];
					ssize_t clen = zmeshd_net_recv_udp(&st->net, src_al,
									   st->rx_pkt_buf, 1536U);
					if (clen > 0 && memcmp(src_al, st->net.local_mac, 6U) != 0)
						(void)process_rx_cmdu(st, src_al, st->net.local_mac,
								      ZMESH_ETH_P_1905,
								      st->rx_pkt_buf, (size_t)clen, NULL);
				}
				if (pfds[idx_udp].revents & (POLLERR | POLLHUP | POLLNVAL)) {
					int serr = 0;
					socklen_t slen = sizeof(serr);
					(void)getsockopt(st->net.udp_fd, SOL_SOCKET, SO_ERROR, &serr, &slen);
					(void)poll(NULL, 0, 100);
				}
			}
		}

		reap_roam_hooks(st);
		now = zmesh_mono_ms();
		{
			uint64_t hapd_iv = zmeshd_roam_calc_node_poll_ms(
				&st->roam, ZMESH_MAX_NODES, st->net.local_mac,
				st->roam_cfg.roam_rssi_2g, st->roam_cfg.roam_rssi_5g);
			if (hapd_iv <= ZMESH_ROAM_POLL_FAST_MS)
				hapd_iv = 1000ULL;
			else if (hapd_iv > 2000ULL)
				hapd_iv = 2000ULL;
			if (st->last_hapd_poll_ms == 0ULL || now - st->last_hapd_poll_ms >= hapd_iv) {
				uint8_t lc;
				zmeshd_local_hapd_poll(&st->local_hapd, now);
				for (lc = 0U; lc < st->local_hapd.client_count; ++lc) {
					(void)zmeshd_roam_observe_sta(
						&st->roam, st->net.local_mac, 0,
						&st->local_hapd.clients[lc],
						st->roam_cfg.roam_rssi_2g,
						st->roam_cfg.roam_rssi_5g, now);
				}
				st->last_hapd_poll_ms = now;
			}
		}
		if (now - st->last_tick_ms >= ZMESH_TICK_INTERVAL_MS) {
			size_t ni;
			build_host_api(st, &st->poll_host_api);
			zmeshd_ir_dispatch_tick(&st->ir, &st->poll_host_api, st->nodes, st->node_count);
			zmeshd_reconcile_ft_state(st, now);
			zmeshd_reconcile_11k_neighbors(st, now, false);
			zmesh_reconcile_tick(st, now);
			zmesh_rrm_wids_tick(st, now);
			if (st->net.l2_active && st->role == ZMESH_ROLE_CONTROLLER) {
				for (ni = 0U; ni < st->node_count; ++ni) {
					struct zmesh_node_ir *nd = &st->nodes[ni];
					struct zmesh_node_tel_sched *sc = &st->roam.node_sched[ni];
					uint64_t poll_iv;
					size_t ql = 0U;
					if (!nd->online)
						continue;
					if (strcmp(nd->proto_id, "easymesh") != 0 &&
					    strcmp(nd->proto_id, "zte_oem") != 0 &&
					    strcmp(nd->proto_id, "zmesh_ext") != 0)
						continue;
					bool has_ruid = false;	/* the request has no others */

					for (uint8_t k = 0U; k < nd->radio_count && k < ZMESH_MAX_RADIOS; ++k)
						has_ruid = has_ruid || !zmesh_mac_is_zero(nd->radios[k].ruid);
					if (!sc->policy_pushed && has_ruid) {
						if (zmesh_1905_build_policy_cfg_req(
								st->tx_frag_buf, sizeof(st->tx_frag_buf),
								&ql, host_next_mid(st),
								nd->radios, nd->radio_count, 10U,
								st->roam_cfg.roam_rssi_5g,
								(uint8_t)st->roam_cfg.roam_hysteresis) == ZMESH_OK) {
							sc->policy_pushed =
								zmeshd_net_send_l2(&st->net, nd->al_mac,
										   ZMESH_ETH_P_1905,
										   st->tx_frag_buf, ql) ==
								ZMESH_OK;
							sc->last_policy_ms = now;
							st->roam.telemetry_queries_sent++;
						}
					}
					poll_iv = zmeshd_roam_calc_node_poll_ms(
						&st->roam, ni, nd->al_mac,
						st->roam_cfg.roam_rssi_2g, st->roam_cfg.roam_rssi_5g);
					if (sc->last_poll_ms == 0ULL || now - sc->last_poll_ms >= poll_iv) {
						uint8_t ci;
						if (nd->radio_count > 0U &&
						    zmesh_1905_build_ap_metrics_query(
								st->tx_frag_buf, sizeof(st->tx_frag_buf),
								&ql, host_next_mid(st),
								nd->radios, nd->radio_count) == ZMESH_OK) {
							(void)zmeshd_net_send_l2(&st->net, nd->al_mac,
										 ZMESH_ETH_P_1905,
										 st->tx_frag_buf, ql);
							st->roam.telemetry_queries_sent++;
						}
						for (ci = 0U; ci < st->node_client_cnt[ni]; ++ci) {
							const struct zmesh_client_ir *cl =
								&st->node_clients[ni][ci].info;
							if (strcmp(cl->conn_type, "wired") == 0)
								continue;
							if (zmesh_1905_build_assoc_sta_metrics_query(
									st->tx_frag_buf,
									sizeof(st->tx_frag_buf),
									&ql, host_next_mid(st),
									cl->mac) == ZMESH_OK) {
								(void)zmeshd_net_send_l2(&st->net,
											 nd->al_mac,
											 ZMESH_ETH_P_1905,
											 st->tx_frag_buf,
											 ql);
								st->roam.telemetry_queries_sent++;
							}
						}
						sc->last_poll_ms = now;
					}
				}
			}
#ifndef ZMESH_NO_WSC
			renew_tick(st, now);
#endif
			zmeshd_run_roam_arbitrator_tick(st, now);
			if (st->role == ZMESH_ROLE_CONTROLLER && st->net.l2_active) {
				static uint64_t last_fdb_bh_ms;
				if (last_fdb_bh_ms == 0ULL || now - last_fdb_bh_ms >= 2000ULL) {
					size_t ni;
					last_fdb_bh_ms = now;
					for (ni = 0U; ni < st->node_count; ++ni) {
						struct zmesh_node_ir *nd = &st->nodes[ni];
						uint32_t ifidx = 0U;
						char ifn[IFNAMSIZ];
						if (!nd->online || nd->link_tier != 0U || nd->hops > 1U)
							continue;
						if (memcmp(nd->al_mac, st->net.local_mac, 6U) == 0)
							continue;
						if (nd->backhaul != ZMESH_LINK_WIRED &&
						    nd->backhaul != ZMESH_LINK_WIFI_4ADDR)
							continue;
						if (!zmeshd_datapath_lookup_fdb_port(&st->dp, &st->net,
										     nd->al_mac, &ifidx,
										     ifn, sizeof(ifn)) ||
						    !ifn[0])
							continue;
						if (zmeshd_datapath_is_wds_if(ifn)) {
							nd->backhaul = ZMESH_LINK_WIFI_4ADDR;
							(void)snprintf(nd->backhaul_port,
								       sizeof(nd->backhaul_port), "%s", ifn);
						} else if (!zmeshd_datapath_is_pure_local_ap_if(ifn) &&
							   strncasecmp(ifn, "mesh", 4U) != 0) {
							if (nd->backhaul == ZMESH_LINK_WIFI_4ADDR)
								nd->backhaul = ZMESH_LINK_WIRED;
							(void)snprintf(nd->backhaul_port,
								       sizeof(nd->backhaul_port), "%s", ifn);
						}
					}
				}
			}
			st->last_tick_ms = now;
		}
		if (st->net.l2_active && now - st->last_beacon_ms >= ZMESH_BEACON_INTERVAL_MS) {
			send_periodic_discovery(st);
			st->last_beacon_ms = now;
		}
		if (st->net.l2_active && st->role == ZMESH_ROLE_CONTROLLER &&
		    now - st->last_topo_query_ms >= ZMESH_TOPO_QUERY_INTERVAL_MS) {
			size_t ni;
			for (ni = 0U; ni < st->node_count; ++ni) {
				if (st->nodes[ni].online &&
				    strcmp(st->nodes[ni].proto_id, "tplink_tpds") != 0)
					send_topo_query_to(st, st->nodes[ni].al_mac);
			}
			st->last_topo_query_ms = now;
		}
		age_nodes(st, now);
	}

	(void)close(lfd);
	(void)unlink(st->sock_path);
	zmeshd_state_free(st);
	return 0;
}
#else
__attribute__((unused))
static void zmeshd_no_main_keep_refs(void)
{
	(void)on_signal;
	(void)age_nodes;
	(void)open_ipc_socket;
	(void)serve_client;
	(void)print_usage;
	(void)set_run_dir;
	(void)run_mgmt_only;
	(void)handle_rpc;
	(void)send_periodic_discovery;
	(void)send_topo_query_to;
	(void)broadcast_autocfg_renew;
	(void)zmeshd_load_cluster_ft_state;
	(void)zmeshd_reconcile_11k_neighbors;
	(void)zmeshd_run_roam_arbitrator_tick;
#ifndef ZMESH_NO_WSC
	(void)enrolled_load;
	(void)enrolled_remove;
	(void)renew_profile_loaded;
	(void)renew_tick;
#endif
}
#endif /* !ZMESHD_NO_MAIN */
