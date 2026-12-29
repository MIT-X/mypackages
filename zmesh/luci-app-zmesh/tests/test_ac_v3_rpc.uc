'use strict';
/* M6 RPC Counter-Proof Suite for luci.zmesh Enterprise AC v3.1 methods */
import { readfile, writefile } from 'fs';

const m = loadfile(ARGV[0])()['luci.zmesh'];
const D = ARGV[1];
let fails = 0;

function check(cond, what) {
	print((cond ? 'ok    ' : 'FAIL  ') + what + '\n');
	if (!cond) fails++;
}

writefile(D + '/etc/zmesh', "config zmesh 'global'\n\toption enabled '1'\n\toption role 'controller'\n\toption ssid 'ZTE-Legacy'\n\toption passphrase 'LegacySecret88'\n\toption encryption 'sae-mixed'\n");

/* 1. FG-AC-16 legacy synthesis + zero passphrase leakage in get_ac_overview */
let ov = m.get_ac_overview.call({});
check(ov.ok === true && length(ov.uci_profiles) == 1 && ov.uci_profiles[0].ssid == 'ZTE-Legacy', 'FG-AC-16 legacy profile synthesized');
check(ov.uci_profiles[0].has_passphrase === true && ov.uci_profiles[0].passphrase == null, 'zero plaintext passphrase leak in get_ac_overview');

/* 2. save_ac_profile + VLAN 20 L3 auto_subnet */
let sp = m.save_ac_profile.call({ args: { payload: {
	id: 'guest_v20', ssid: 'ZTE-Guest-V20', encryption: 'psk2', passphrase: 'GuestPass2026',
	vlan_id: 20, bands: '2g 5g', l2_isolate: true, auto_subnet: true, subnet_cidr: '192.168.20.1/24'
} } });
check(sp.ok === true && sp.id == 'guest_v20', 'save_ac_profile creates VLAN 20 profile');
let bad_vid = m.save_ac_profile.call({ args: { payload: { ssid: 'Bad', encryption: 'none', vlan_id: 4095 } } });
check(bad_vid.ok === false, 'save_ac_profile rejects VLAN 4095');

/* 3. save_ac_group + soft load balance + default non-deletable guard */
let sg = m.save_ac_group.call({ args: { payload: {
	id: 'floor2', name: '2F Office', profiles: [ 'guest_v20' ], balance_enable: true, soft_max_sta: 28, chan_util_limit: 70
} } });
check(sg.ok === true && sg.id == 'floor2', 'save_ac_group creates floor2 group');
check(m.delete_ac_group.call({ args: { payload: { id: 'default' } } }).ok === false, 'delete_ac_group refuses deleting default group');

/* 4. save_ac_node offline pre-provision + FG-AC-05 anti-lockout uplink VLAN rejection */
writefile(D + '/ac_overview.json', '{"jsonrpc":"2.0","result":{"generation":3,"online_nodes":1,"active_wids_alerts":1,' +
	'"devices":[{"al_mac":"02:5a:00:00:00:10","name":"AP1","online":true,"ports":[' +
	'{"slot":1,"ifname":"lan1","role":"uplink","is_uplink":true,"up":true,"speed_mbps":2500},' +
	'{"slot":2,"ifname":"lan2","role":"lan","is_uplink":false,"up":true,"speed_mbps":1000}]}],' +
	'"wids_alerts":[{"rogue_bssid":"de:ad:be:ef:00:01","spoofed_ssid":"ZTE-Guest-V20","channel":36,"rssi_dbm":-50,"consecutive_hits":2,"active":true,"acknowledged":false}]}}');

let lock_rej = m.save_ac_node.call({ args: { payload: {
	al_mac: '02:5a:00:00:00:10', group_id: 'floor2', port_vlans: [ 'lan1:access:pvid=20' ]
} } });
check(lock_rej.ok === false, 'FG-AC-05: save_ac_node refuses rewriting uplink port lan1 VLAN');

let lan_ok = m.save_ac_node.call({ args: { payload: {
	al_mac: '02:5a:00:00:00:10', alias: '2F-East', group_id: 'floor2', port_vlans: [ 'lan2:access:pvid=20' ],
	poe_pse_node: 'local', poe_port: 3, poe_watchdog: true
} } });
check(lan_ok.ok === true, 'save_ac_node accepts access port lan2 VLAN & PoE watchdog');

let pre_ok = m.save_ac_node.call({ args: { payload: {
	al_mac: '02:99:00:00:00:88', alias: 'Offline-Warehouse', group_id: 'floor2'
} } });
check(pre_ok.ok === true, 'save_ac_node pre-provisions offline AP');

ov = m.get_ac_overview.call({});
check(length(ov.devices) == 2 && ov.active_wids_alerts == 1, 'get_ac_overview merges 1 online + 1 offline pre-provisioned AP');

/* 5. save_ac_guard + RRM / PoE / WIDS RPC forwarding */
let gd = m.save_ac_guard.call({ args: { payload: {
	mgmt_vlan: 1, acl_mode: 'deny', acl_macs: '02:11:22:33:44:55 02:aa:bb:cc:dd:ee\n02:33:44:55:66:77', wids_passive_enable: true, poe_watchdog_max_resets_24h: 3
} } });
check(gd.ok === true && gd.acl_count == 3, 'CP-FINAL-02: save_ac_guard splits space+newline separated unicast MAC ACLs cleanly');
check(m.ac_rrm_plan.call({ args: { payload: { allow_dfs: false, apply: true } } }).ok === true, 'ac_rrm_plan dispatches cleanly');
check(m.ac_poe_action.call({ args: { payload: { action: 'cycle', target: '02:5a:00:00:00:10' } } }).ok === true, 'ac_poe_action dispatches cleanly');
check(m.ac_wids_ack.call({ args: { payload: { bssid: 'de:ad:be:ef:00:01' } } }).ok === true, 'ac_wids_ack dispatches cleanly');

exit(fails ? 1 : 0);
