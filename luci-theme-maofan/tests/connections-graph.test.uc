'use strict';
import {
	classify_remote_scope,
	target_group_key,
	resolve_target_label,
	parse_rate_state_tsv,
	serialize_rate_state_tsv,
	compute_flow_deltas,
	create_graph_accumulator,
	build_connections_graph
} from '../packages/maofan-data/root/usr/share/maofan/connections-graph.uc';
import { canon_ip } from '../packages/maofan-data/root/usr/share/maofan/iputil.uc';

let passed = 0;
function assert_eq(actual, expected, name) {
	if (actual !== expected) {
		warn(sprintf('FAIL [%s]: expected=%J actual=%J\n', name, expected, actual));
		exit(1);
	}
	passed++;
}

function assert_num(actual, expected, name) {
	if (actual != expected) {
		warn(sprintf('FAIL [%s]: expected=%J actual=%J\n', name, expected, actual));
		exit(1);
	}
	passed++;
}

function assert_true(cond, name) {
	if (!cond) {
		warn(sprintf('FAIL [%s]: expected truthy\n', name));
		exit(1);
	}
	passed++;
}

let router_ips = {
	'192.168.1.1': true,
	'100.64.0.10': true,
	'0000:0000:0000:0000:0000:0000:0000:0001': true
};
let ip_map = {
	'192.168.1.10': { ip: '192.168.1.10', mac: '02:00:00:00:00:05', name: 'MyNAS' },
	'192.168.1.20': { ip: '192.168.1.20', mac: '02:00:00:00:00:20', name: 'MacBook' }
};
let hosts_map = {
	'203.0.113.10': 'my-vps.example'
};

// 1. Scope classification
assert_eq(classify_remote_scope('223.5.5.5', router_ips, ip_map), 'wan', 'wan ipv4');
assert_eq(classify_remote_scope(canon_ip('2001:db8:1::1'), router_ips, ip_map), 'wan', 'wan ipv6');
assert_eq(classify_remote_scope('192.168.1.10', router_ips, ip_map), 'lan', 'lan known device');
assert_eq(classify_remote_scope('10.0.0.8', router_ips, ip_map), 'lan', 'lan private 10/8');
assert_eq(classify_remote_scope(canon_ip('fd00:1234:5678::5'), router_ips, ip_map), 'lan', 'lan ula ipv6');
assert_eq(classify_remote_scope('192.168.1.1', router_ips, ip_map), 'router', 'router lan ip');
assert_eq(classify_remote_scope('198.18.0.42', router_ips, ip_map), 'fakeip', 'fakeip 198.18');
assert_eq(classify_remote_scope('127.0.0.1', router_ips, ip_map), 'noise', 'loopback v4');
assert_eq(classify_remote_scope(canon_ip('::1'), router_ips, ip_map), 'noise', 'loopback v6');
assert_eq(classify_remote_scope('224.0.0.251', router_ips, ip_map), 'noise', 'multicast v4');
assert_eq(classify_remote_scope(canon_ip('ff02::fb'), router_ips, ip_map), 'noise', 'multicast v6');

// 2. Target grouping & labels
let gk_ip = target_group_key('223.5.5.5', '223.5.5.5', 443, 'ip');
assert_eq(gk_ip.key, '223.5.5.5', 'ip mode ignores port');
assert_eq(gk_ip.display, '223.5.5.5', 'ip mode display');

let gk_ipp = target_group_key('223.5.5.5', '223.5.5.5', 443, 'ip_port');
assert_eq(gk_ipp.key, '223.5.5.5|443', 'ip_port key');
assert_eq(gk_ipp.display, '223.5.5.5:443', 'ip_port display');

let gk_sub4 = target_group_key('198.51.100.42', '198.51.100.42', 443, 'subnet');
assert_eq(gk_sub4.display, '198.51.100.0/24', 'subnet v4 display');
assert_eq(gk_sub4.filter_q, '198.51.100.', 'subnet v4 filter_q');

let gk_sub6 = target_group_key(canon_ip('2001:db8:1::a'), '2001:db8:1::a', 443, 'subnet');
assert_eq(gk_sub6.display, '2001:db8:1::/48', 'subnet v6 display');
assert_eq(gk_sub6.filter_q, '2001:db8:1:', 'subnet v6 filter_q');

let lbl_dns = resolve_target_label('223.5.5.5', '223.5.5.5', '223.5.5.5', 'wan', 'ip', ip_map, hosts_map, 53);
assert_eq(lbl_dns.label, 'AliDNS', 'well-known DNS label');
assert_eq(lbl_dns.sublabel, '223.5.5.5', 'well-known DNS sublabel');

let lbl_hosts = resolve_target_label('203.0.113.10', '203.0.113.10', '203.0.113.10:22', 'wan', 'ip_port', ip_map, hosts_map, 22);
assert_eq(lbl_hosts.label, 'my-vps.example:22', 'hosts label with port in ip_port mode');

let lbl_lan = resolve_target_label('192.168.1.10', '192.168.1.10', '192.168.1.10', 'lan', 'ip', ip_map, hosts_map, 445);
assert_eq(lbl_lan.label, 'MyNAS', 'known lan device label');

// 3. TSV rate state serialization (omits zero-byte flows)
let tsv = serialize_rate_state_tsv(123.456, false, {
	'f1': [1000, 200],
	'f0': [0, 0]
});
assert_true(index(tsv, 'f0') < 0, 'zero-byte flows omitted from tsv');
let parsed_tsv = parse_rate_state_tsv(tsv);
assert_true(parsed_tsv != null && parsed_tsv.truncated === false, 'tsv parsed header');
assert_eq(parsed_tsv.flows['f1'][0], 1000, 'tsv rx restored');
assert_eq(parsed_tsv.flows['f1'][1], 200, 'tsv tx restored');

// 4. Flow delta computation
let cur1 = { 'a': [1000, 500], 'z': [0, 0] };
let d1 = compute_flow_deltas(cur1, null, 100.0);
assert_eq(d1.rate_ready, false, 'first call not ready');
assert_eq(d1.save_state, true, 'first call saves baseline');

let d_rapid = compute_flow_deltas(cur1, { mono: 100.0, truncated: false, flows: cur1 }, 100.2);
assert_eq(d_rapid.rate_ready, false, 'rapid call <0.4s not ready');
assert_eq(d_rapid.save_state, false, 'rapid call keeps existing baseline');

let d_ok = compute_flow_deltas(
	{ 'a': [5000, 1500], 'newf': [600, 200] },
	{ mono: 100.0, truncated: false, flows: { 'a': [1000, 500] } },
	102.0
);
assert_eq(d_ok.rate_ready, true, '2s window ready');
assert_num(d_ok.rates['a'][0], 2000, 'steady rx bps');
assert_num(d_ok.rates['a'][1], 500, 'steady tx bps');
assert_num(d_ok.rates['newf'][0], 300, 'new flow counted when !truncated');

let d_reset = compute_flow_deltas(
	{ 'a': [800, 200] },
	{ mono: 100.0, truncated: false, flows: { 'a': [5000, 1500] } },
	102.0
);
assert_num(d_reset.rates['a'][0], 400, 'nlbwmon counter reset recovers current bytes');

let d_trunc = compute_flow_deltas(
	{ 'newf': [600, 200] },
	{ mono: 100.0, truncated: true, flows: {} },
	102.0
);
assert_num(d_trunc.rates['newf'][0], 0, 'new flow 0 when prev was truncated');

let d_stale = compute_flow_deltas(cur1, { mono: 100.0, truncated: false, flows: cur1 }, 120.0);
assert_eq(d_stale.rate_ready, false, 'stale >15s not ready');
assert_eq(d_stale.save_state, true, 'stale saves fresh baseline');

// 5. Graph builder & accumulator
function mk_flow(over) {
	return {
		dev_key: over.dev_key ?? '02:00:00:00:00:20',
		dev_name: over.dev_name ?? 'MacBook',
		dev_ip: over.dev_ip ?? '192.168.1.20',
		dev_mac: over.dev_mac ?? '02:00:00:00:00:20',
		dev_icon: over.dev_icon ?? 'laptop',
		is_router: over.is_router ?? false,
		remote_canon: over.remote_canon ?? '1.1.1.1',
		remote_disp: over.remote_disp ?? '1.1.1.1',
		remote_port: over.remote_port ?? 443,
		proto: over.proto ?? 'tcp',
		state_group: over.state_group ?? 'established',
		raw_state: over.raw_state ?? 'ESTABLISHED',
		assured: over.assured ?? true,
		unreplied: over.unreplied ?? false,
		offload: over.offload ?? false,
		direction: over.direction ?? 'out',
		svc: over.svc ?? 'HTTPS',
		bytes: over.bytes ?? 1024,
		rx_bytes: over.rx_bytes ?? 700,
		tx_bytes: over.tx_bytes ?? 324,
		rx_bps: over.rx_bps ?? 0,
		tx_bps: over.tx_bps ?? 0
	};
}

let merged_g = build_connections_graph([
	mk_flow({ remote_canon: '1.1.1.1', remote_disp: '1.1.1.1', remote_port: 443, proto: 'tcp', svc: 'HTTPS', rx_bps: 4000 }),
	mk_flow({ remote_canon: '1.1.1.1', remote_disp: '1.1.1.1', remote_port: 443, proto: 'udp', svc: 'QUIC', rx_bps: 2000 }),
	mk_flow({ remote_canon: '1.1.1.1', remote_disp: '1.1.1.1', remote_port: 80, proto: 'tcp', svc: 'HTTP', offload: true }),
	mk_flow({ remote_canon: '224.0.0.251', remote_disp: '224.0.0.251', remote_port: 5353, proto: 'udp', svc: 'mDNS' })
], { group_by: 'ip', scope: 'external', weight: 'rate', has_bytes: true, rate_ready: true, router_ips, ip_map, hosts_map });

assert_eq(length(merged_g.edges), 1, 'multi-port merges to 1 edge in ip mode');
assert_eq(merged_g.edges[0].count, 3, 'merged edge count');
assert_eq(merged_g.edges[0].status, 'downloading', 'active rx edge status');
assert_eq(merged_g.edges[0].offload, 1, 'offload count preserved');
assert_eq(merged_g.meta.hidden_noise, 1, 'multicast noise excluded');

let split_g = build_connections_graph([
	mk_flow({ remote_canon: '1.1.1.1', remote_disp: '1.1.1.1', remote_port: 443, proto: 'tcp', svc: 'HTTPS' }),
	mk_flow({ remote_canon: '1.1.1.1', remote_disp: '1.1.1.1', remote_port: 80, proto: 'tcp', svc: 'HTTP' })
], { group_by: 'ip_port', scope: 'external', weight: 'count', router_ips, ip_map, hosts_map });
assert_eq(length(split_g.nodes.right), 2, 'ip_port splits targets by port');

// Status priority: uploading, connecting, closing
let status_g = build_connections_graph([
	mk_flow({ remote_canon: '8.8.8.8', remote_disp: '8.8.8.8', tx_bps: 2500, rx_bps: 100 }),
	mk_flow({ remote_canon: '9.9.9.9', remote_disp: '9.9.9.9', state_group: 'other', raw_state: 'SYN_SENT', unreplied: true }),
	mk_flow({ remote_canon: '114.114.114.114', remote_disp: '114.114.114.114', state_group: 'closing', raw_state: 'TIME_WAIT' })
], { group_by: 'ip', scope: 'external', weight: 'rate', has_bytes: true, rate_ready: true, router_ips, ip_map, hosts_map });
let st_by_t = {};
for (let e in status_g.edges) st_by_t[e.target] = e.status;
assert_eq(st_by_t['8.8.8.8'], 'uploading', 'uploading status');
assert_eq(st_by_t['9.9.9.9'], 'connecting', 'connecting status');
assert_eq(st_by_t['114.114.114.114'], 'closing', 'closing status');

// Automatic external -> all fallback when only LAN flows exist
let fb_acc = create_graph_accumulator({ group_by: 'ip', scope: 'external', weight: 'count', router_ips, ip_map, hosts_map });
fb_acc.add(mk_flow({ remote_canon: '192.168.1.10', remote_disp: '192.168.1.10', remote_port: 445, svc: 'SMB' }));
let fb_g = fb_acc.finish();
assert_eq(fb_g.meta.effective_scope, 'all', 'external falls back to all when no wan');
assert_eq(length(fb_g.edges), 1, 'fallback preserves lan edge');

// Orphan prevention: 2 devices, max_targets=1, device2 only connects to target2
let orph_g = build_connections_graph([
	mk_flow({ dev_key: 'd1', dev_name: 'Dev1', remote_canon: '8.8.8.8', remote_disp: '8.8.8.8', rx_bps: 9000 }),
	mk_flow({ dev_key: 'd1', dev_name: 'Dev1', remote_canon: '8.8.4.4', remote_disp: '8.8.4.4', rx_bps: 8000 }),
	mk_flow({ dev_key: 'd2', dev_name: 'Dev2', remote_canon: '1.1.1.1', remote_disp: '1.1.1.1', rx_bps: 1000 })
], { group_by: 'ip', scope: 'external', weight: 'rate', has_bytes: true, rate_ready: true, max_devices: 2, max_targets: 1, router_ips, ip_map, hosts_map });
assert_eq(length(orph_g.nodes.left), 2, 'both devices kept');
assert_eq(length(orph_g.nodes.right), 2, 'orphan target promoted so d2 has edge');
assert_eq(length(orph_g.edges), 2, 'both devices have at least 1 edge');

// Tiered stable rate sorting: < 8192 B/s stays sorted by count; >= 8192 B/s leads
let tier_g = build_connections_graph([
	mk_flow({ remote_canon: '1.1.1.1', remote_disp: '1.1.1.1', rx_bps: 3000 }),
	mk_flow({ remote_canon: '8.8.8.8', remote_disp: '8.8.8.8', rx_bps: 500 }),
	mk_flow({ remote_canon: '8.8.8.8', remote_disp: '8.8.8.8', rx_bps: 500 }),
	mk_flow({ remote_canon: '9.9.9.9', remote_disp: '9.9.9.9', rx_bps: 12000 })
], { group_by: 'ip', scope: 'external', weight: 'rate', has_bytes: true, rate_ready: true, router_ips, ip_map, hosts_map });
assert_eq(tier_g.nodes.right[0].id, '9.9.9.9', 'hot >= 8192 B/s node ranks first');
assert_eq(tier_g.nodes.right[1].id, '8.8.8.8', 'sub-tier high-count node beats higher micro-bps');
assert_eq(tier_g.nodes.right[2].id, '1.1.1.1', 'sub-tier low-count node ranks third');

print(sprintf('Passed %d connections-graph tests\n', passed));
