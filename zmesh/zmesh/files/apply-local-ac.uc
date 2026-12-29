#!/usr/bin/env ucode
'use strict';
/*
 * SPDX-License-Identifier: GPL-2.0-only
 * apply-local-ac.uc — Idempotent Local AC Effective Plan Applier (v3.1 M3)
 *
 * Translates /var/run/zmesh/local_effective_plan.json into OpenWrt 25.12 UCI:
 *  1. 802.1Q bridge-vlan filtering on br-lan with WAN/uplink anti-lockout (FG-AC-05)
 *  2. Optional L3 isolated VLAN subnet + DHCP + REJECT->WAN firewall zone (FG-AC-07)
 *  3. Multi-SSID per-radio wifi-iface provisioning with orthogonal MDID/KH (FG-AC-04)
 *  4. L2 VLAN/VAP tc rate-limit hook invocation (FG-AC-08, zero NPU coupling)
 */

const fs = require('fs');
let uci_mod = null;
try {
	uci_mod = require('uci');
} catch (e) {
	uci_mod = null;
}

const dry_run = (getenv('ZMESH_DRY_RUN') === '1');
const confdir = getenv('ZMESH_UCI_CONFDIR');
const qos_hook = getenv('ZMESH_QOS_HOOK') || '/usr/libexec/zmesh/hooks.d/qos.d/10-ac-ratelimit.sh';

/* Pure-ucode UCI file cursor fallback for host-side digital-twin unit testing */
function make_file_uci_cursor(dir) {
	let pkgs = {};
	let anon_seq = 0;

	function unq(s) {
		s = trim(s);
		if (length(s) >= 2 &&
		    ((substr(s, 0, 1) === "'" && substr(s, -1) === "'") ||
		     (substr(s, 0, 1) === '"' && substr(s, -1) === '"')))
			return replace(substr(s, 1, length(s) - 2), "'\\''", "'");
		return s;
	}

	function sq(s) {
		return "'" + replace('' + s, "'", "'\\''") + "'";
	}

	return {
		load: function(pkg) {
			if (pkgs[pkg])
				return true;
			let path = `${dir}/${pkg}`;
			let txt = fs.readfile(path) || '';
			let secs = [];
			let cur = null;
			for (let raw_line in split(txt, /\r?\n/)) {
				let line = trim(raw_line);
				if (!length(line) || substr(line, 0, 1) === '#')
					continue;
				let mc = match(line, /^config[ \t]+([A-Za-z0-9_-]+)([ \t]+(.+))?$/);
				if (mc) {
					let stype = mc[1];
					let sname = mc[3] ? unq(mc[3]) : `@${stype}_${++anon_seq}`;
					cur = { '.type': stype, '.name': sname, '.anon': !mc[3] };
					push(secs, cur);
					continue;
				}
				if (!cur)
					continue;
				let mo = match(line, /^option[ \t]+([A-Za-z0-9_.-]+)[ \t]+(.+)$/);
				if (mo) {
					cur[mo[1]] = unq(mo[2]);
					continue;
				}
				let ml = match(line, /^list[ \t]+([A-Za-z0-9_.-]+)[ \t]+(.+)$/);
				if (ml) {
					if (type(cur[ml[1]]) !== 'array')
						cur[ml[1]] = [];
					push(cur[ml[1]], unq(ml[2]));
				}
			}
			pkgs[pkg] = secs;
			return true;
		},
		get: function(pkg, sec, opt) {
			this.load(pkg);
			for (let s in pkgs[pkg]) {
				if (s['.name'] === sec)
					return opt ? s[opt] : s['.type'];
			}
			return null;
		},
		foreach: function(pkg, stype, cb) {
			this.load(pkg);
			for (let s in [...pkgs[pkg]]) {
				if (!stype || s['.type'] === stype)
					cb(s);
			}
		},
		set: function(pkg, sec, opt_or_type, val) {
			this.load(pkg);
			let found = null;
			for (let s in pkgs[pkg]) {
				if (s['.name'] === sec) {
					found = s;
					break;
				}
			}
			if (val == null) {
				if (!found) {
					found = { '.type': opt_or_type, '.name': sec, '.anon': false };
					push(pkgs[pkg], found);
				} else {
					found['.type'] = opt_or_type;
				}
				return true;
			}
			if (!found)
				return false;
			found[opt_or_type] = val;
			return true;
		},
		delete: function(pkg, sec, opt) {
			this.load(pkg);
			let next = [];
			for (let s in pkgs[pkg]) {
				if (s['.name'] === sec) {
					if (opt) {
						delete s[opt];
						push(next, s);
					}
				} else {
					push(next, s);
				}
			}
			pkgs[pkg] = next;
			return true;
		},
		commit: function(pkg) {
			this.load(pkg);
			let out = [];
			for (let s in pkgs[pkg]) {
				if (s['.anon'])
					push(out, `config ${s['.type']}`);
				else
					push(out, `config ${s['.type']} ${sq(s['.name'])}`);
				for (let k in sort(keys(s))) {
					if (substr(k, 0, 1) === '.')
						continue;
					let v = s[k];
					if (type(v) === 'array') {
						for (let item in v)
							push(out, `\tlist ${k} ${sq(item)}`);
					} else if (v !== null && v != null) {
						push(out, `\toption ${k} ${sq(v)}`);
					}
				}
				push(out, '');
			}
			fs.writefile(`${dir}/${pkg}`, join('\n', out));
			return true;
		}
	};
}

let plan_path = '/var/run/zmesh/local_effective_plan.json';
for (let i = 0; i < length(ARGV); i++) {
	if (ARGV[i] === '--plan' && i + 1 < length(ARGV))
		plan_path = ARGV[++i];
}

let raw = fs.readfile(plan_path);
if (!raw)
	exit(1);

let plan = null;
try {
	plan = json(raw);
} catch (e) {
	exit(1);
}
if (type(plan) !== 'object')
	exit(1);

let ctx = uci_mod ? (confdir ? uci_mod.cursor(confdir) : uci_mod.cursor())
		  : (confdir ? make_file_uci_cursor(confdir) : null);
if (!ctx)
	exit(1);

function ensure_pkg(pkg) {
	if (confdir) {
		let p = `${confdir}/${pkg}`;
		if (!fs.access(p))
			fs.writefile(p, '');
	}
	ctx.load(pkg);
}

function prefix_to_netmask(plen) {
	let p = int(plen);
	if (p < 8 || p > 30)
		p = 24;
	let octs = [];
	for (let i = 0; i < 4; i++) {
		let bits = (p >= 8) ? 8 : ((p > 0) ? p : 0);
		p -= bits;
		push(octs, `${bits === 0 ? 0 : (256 - (1 << (8 - bits)))}`);
	}
	return join('.', octs);
}

function parse_cidr(cidr, vid) {
	let def_ip = `10.250.${(int(vid) % 250) + 1}.1`;
	if (type(cidr) !== 'string' || !length(cidr))
		return { ipaddr: def_ip, netmask: '255.255.255.0' };
	let m = match(cidr, /^([0-9]+\.[0-9]+\.[0-9]+\.)([0-9]+)\/([0-9]+)$/);
	if (!m)
		return { ipaddr: def_ip, netmask: '255.255.255.0' };
	let host = int(m[2]);
	if (host === 0 || host === 255)
		host = 1;
	return {
		ipaddr: `${m[1]}${host}`,
		netmask: prefix_to_netmask(int(m[3]))
	};
}

function akm_to_uci(akm_mask, is_6g) {
	let akm = int(akm_mask || 1);
	if (is_6g) {
		if (akm & 0x04)
			return { enc: 'owe', ieee80211w: '2', need_key: false, is_sae: false };
		return { enc: 'sae', ieee80211w: '2', need_key: true, is_sae: true };
	}
	if (akm & 0x04)
		return { enc: 'none', ieee80211w: '0', need_key: false, is_sae: false };
	if (akm & 0x08)
		return { enc: 'owe', ieee80211w: '2', need_key: false, is_sae: false };
	if ((akm & 0x03) === 0x03)
		return { enc: 'sae-mixed', ieee80211w: '1', need_key: true, is_sae: true };
	if (akm & 0x02)
		return { enc: 'sae', ieee80211w: '2', need_key: true, is_sae: true };
	return { enc: 'psk2+ccmp', ieee80211w: '0', need_key: true, is_sae: false };
}

ensure_pkg('network');
ensure_pkg('dhcp');
ensure_pkg('firewall');
ensure_pkg('wireless');

let bridge = plan.bridge || 'br-lan';
let mgmt_vid = int(plan.mgmt_vlan || 1);
if (mgmt_vid < 1 || mgmt_vid > 4094)
	mgmt_vid = 1;

let vaps = (type(plan.vaps) === 'array') ? plan.vaps : [];
let port_vlans = (type(plan.port_vlans) === 'array') ? plan.port_vlans : [];

/* Discover WAN devices for FG-AC-05 local uplink anti-lockout */
let wan_devs = {};
for (let wsec in ['wan', 'wan6', 'wanb']) {
	let wd = ctx.get('network', wsec, 'device') || ctx.get('network', wsec, 'ifname');
	if (type(wd) === 'string' && length(wd))
		wan_devs[wd] = true;
}

/* Find bridge device section and member ports */
let br_sec = null;
let br_ports = [];
ctx.foreach('network', 'device', function(s) {
	if (s.name === bridge) {
		br_sec = s['.name'];
		if (type(s.ports) === 'array')
			br_ports = [...s.ports];
		else if (type(s.ports) === 'string' && length(s.ports))
			br_ports = split(trim(s.ports), /[ \t]+/);
	}
});

/* Validate port_vlans against WAN/uplink anti-lockout (FG-AC-05) */
let port_cfg_map = {};
for (let pv in port_vlans) {
	if (type(pv) !== 'object' || type(pv.port) !== 'string' || !length(pv.port))
		continue;
	let pvid = int(pv.pvid || mgmt_vid);
	if (wan_devs[pv.port] && pvid !== mgmt_vid) {
		warn(`apply-local-ac: refused uplink/WAN port ${pv.port} PVID=${pvid} != mgmt_vid=${mgmt_vid}\n`);
		exit(2);
	}
	port_cfg_map[pv.port] = {
		mode: pv.mode || 'default',
		pvid: pvid,
		tagged_vids: (type(pv.tagged_vids) === 'array') ? map(pv.tagged_vids, (x) => int(x)) : []
	};
}

/* Collect active VLANs >= 2 */
let active_vids = {};
let vap_vid_info = {};
for (let v in vaps) {
	let vid = int(v.vlan_id || 0);
	if (vid >= 2 && vid <= 4094) {
		active_vids[`${vid}`] = vid;
		if (!vap_vid_info[`${vid}`]) {
			vap_vid_info[`${vid}`] = {
				vid: vid,
				auto_subnet: !!v.auto_subnet,
				subnet_cidr: v.subnet_cidr || '',
				up_limit_kbps: int(v.up_limit_kbps || 0),
				down_limit_kbps: int(v.down_limit_kbps || 0)
			};
		}
	}
}
for (let pname in port_cfg_map) {
	let pc = port_cfg_map[pname];
	if (pc.pvid >= 2 && pc.pvid <= 4094)
		active_vids[`${pc.pvid}`] = pc.pvid;
	for (let tv in pc.tagged_vids) {
		if (tv >= 2 && tv <= 4094)
			active_vids[`${tv}`] = tv;
	}
}

let has_vlan_filtering = (length(keys(active_vids)) > 0 || length(keys(port_cfg_map)) > 0);

/* Remove stale zmesh_bv_* bridge-vlan sections before rebuilding idempotently */
let old_bvs = [];
ctx.foreach('network', 'bridge-vlan', function(s) {
	if (index(s['.name'], 'zmesh_bv_') === 0)
		push(old_bvs, s['.name']);
});
for (let sname in old_bvs)
	ctx.delete('network', sname);

if (has_vlan_filtering && br_sec) {
	let all_vids = [ mgmt_vid ];
	for (let vk in sort(keys(active_vids), (a, b) => int(a) - int(b))) {
		let vnum = active_vids[vk];
		if (vnum !== mgmt_vid)
			push(all_vids, vnum);
	}
	for (let vid in all_vids) {
		let plist = [];
		for (let bp in br_ports) {
			let pc = port_cfg_map[bp];
			if (!pc || pc.mode === 'default') {
				if (vid === mgmt_vid)
					push(plist, `${bp}:u*`);
			} else if (pc.mode === 'access') {
				if (pc.pvid === vid)
					push(plist, `${bp}:u*`);
			} else if (pc.mode === 'trunk') {
				if (pc.pvid === vid)
					push(plist, `${bp}:u*`);
				else if (vid in pc.tagged_vids)
					push(plist, `${bp}:t`);
			}
		}
		let bv_sec = `zmesh_bv_${vid}`;
		ctx.set('network', bv_sec, 'bridge-vlan');
		ctx.set('network', bv_sec, 'device', bridge);
		ctx.set('network', bv_sec, 'vlan', `${vid}`);
		if (length(plist) > 0)
			ctx.set('network', bv_sec, 'ports', plist);
	}
}

/* Reconcile network.zmesh_vlan_<vid>, dhcp.zmesh_vlan_<vid>, firewall.zmesh_z_<vid> */
let stale_net = [];
ctx.foreach('network', 'interface', function(s) {
	if (index(s['.name'], 'zmesh_vlan_') === 0) {
		let svid = substr(s['.name'], 11);
		if (!vap_vid_info[svid])
			push(stale_net, s['.name']);
	}
});
for (let sn in stale_net)
	ctx.delete('network', sn);

let stale_dhcp = [];
ctx.foreach('dhcp', 'dhcp', function(s) {
	if (index(s['.name'], 'zmesh_vlan_') === 0) {
		let svid = substr(s['.name'], 11);
		if (!vap_vid_info[svid] || !vap_vid_info[svid].auto_subnet)
			push(stale_dhcp, s['.name']);
	}
});
for (let sd in stale_dhcp)
	ctx.delete('dhcp', sd);

let stale_fw = [];
for (let stype in ['zone', 'forwarding', 'rule']) {
	ctx.foreach('firewall', stype, function(s) {
		if (index(s['.name'], 'zmesh_') === 0) {
			let m = match(s['.name'], /^zmesh_[a-z]+_([0-9]+)$/);
			if (m && (!vap_vid_info[m[1]] || !vap_vid_info[m[1]].auto_subnet))
				push(stale_fw, s['.name']);
		}
	});
}
for (let sf in stale_fw)
	ctx.delete('firewall', sf);

for (let vk in sort(keys(vap_vid_info), (a, b) => int(a) - int(b))) {
	let vi = vap_vid_info[vk];
	let vid = vi.vid;
	let net_sec = `zmesh_vlan_${vid}`;
	let vlan_dev = `${bridge}.${vid}`;

	ctx.set('network', net_sec, 'interface');
	ctx.set('network', net_sec, 'device', vlan_dev);
	if (vi.auto_subnet) {
		let sub = parse_cidr(vi.subnet_cidr, vid);
		ctx.set('network', net_sec, 'proto', 'static');
		ctx.set('network', net_sec, 'ipaddr', sub.ipaddr);
		ctx.set('network', net_sec, 'netmask', sub.netmask);

		ctx.set('dhcp', net_sec, 'dhcp');
		ctx.set('dhcp', net_sec, 'interface', net_sec);
		ctx.set('dhcp', net_sec, 'start', '100');
		ctx.set('dhcp', net_sec, 'limit', '150');
		ctx.set('dhcp', net_sec, 'leasetime', '12h');

		let zname = `zmv${vid}`;
		let zsec = `zmesh_z_${vid}`;
		ctx.set('firewall', zsec, 'zone');
		ctx.set('firewall', zsec, 'name', zname);
		ctx.set('firewall', zsec, 'network', [ net_sec ]);
		ctx.set('firewall', zsec, 'input', 'REJECT');
		ctx.set('firewall', zsec, 'output', 'ACCEPT');
		ctx.set('firewall', zsec, 'forward', 'REJECT');

		let fsec = `zmesh_fwd_${vid}`;
		ctx.set('firewall', fsec, 'forwarding');
		ctx.set('firewall', fsec, 'src', zname);
		ctx.set('firewall', fsec, 'dest', 'wan');

		let rdns = `zmesh_dns_${vid}`;
		ctx.set('firewall', rdns, 'rule');
		ctx.set('firewall', rdns, 'name', `Allow-ZMesh-VLAN${vid}-DNS`);
		ctx.set('firewall', rdns, 'src', zname);
		ctx.set('firewall', rdns, 'dest_port', '53');
		ctx.set('firewall', rdns, 'target', 'ACCEPT');

		let rdhcp = `zmesh_dhcp_${vid}`;
		ctx.set('firewall', rdhcp, 'rule');
		ctx.set('firewall', rdhcp, 'name', `Allow-ZMesh-VLAN${vid}-DHCP`);
		ctx.set('firewall', rdhcp, 'src', zname);
		ctx.set('firewall', rdhcp, 'proto', 'udp');
		ctx.set('firewall', rdhcp, 'dest_port', '67-68');
		ctx.set('firewall', rdhcp, 'target', 'ACCEPT');
	} else {
		ctx.set('network', net_sec, 'proto', 'none');
		ctx.delete('network', net_sec, 'ipaddr');
		ctx.delete('network', net_sec, 'netmask');
	}
}

/* Discover wifi-device sections & assign band bits (1=2G, 2=5G, 4=5GH, 8=6G) */
let radios = [];
let seen_5g = 0;
ctx.foreach('wireless', 'wifi-device', function(s) {
	let band_str = lc(s.band || '');
	let ch = int(s.channel || 0);
	let bbit = 1;
	let is_6g = false;
	if (band_str === '6g') {
		bbit = 8;
		is_6g = true;
	} else if (band_str === '5g' || ch >= 36) {
		bbit = (seen_5g === 0) ? 2 : 4;
		seen_5g++;
	} else {
		bbit = 1;
	}
	push(radios, {
		name: s['.name'],
		bbit: bbit,
		is_6g: is_6g
	});
});

let bands_off = int(plan.global_bands_off || 0);
let beacon_int = int(plan.beacon_int_ms || 100);
for (let r in radios) {
	let band_idx = (r.bbit === 8) ? 2 : ((r.bbit === 2 || r.bbit === 4) ? 1 : 0);
	if (bands_off & (1 << band_idx))
		ctx.set('wireless', r.name, 'disabled', '1');
	if (beacon_int >= 50 && beacon_int <= 1000)
		ctx.set('wireless', r.name, 'beacon_int', `${beacon_int}`);
}

/* Map existing primary LAN AP section per radio & purge stale zmesh_ac_* sections */
let primary_ap_by_dev = {};
let stale_vaps = [];
ctx.foreach('wireless', 'wifi-iface', function(s) {
	let sname = s['.name'];
	if (index(sname, 'zmesh_ac_') === 0) {
		push(stale_vaps, sname);
		return;
	}
	if (s.mode === 'ap' && s.device && !primary_ap_by_dev[s.device] &&
	    (!s.network || s.network === 'lan')) {
		primary_ap_by_dev[s.device] = sname;
	}
});
for (let sv in stale_vaps)
	ctx.delete('wireless', sv);

let acl_mode = plan.acl_mode || 'off';
let acl_macs = (type(plan.acl_macs) === 'array') ? plan.acl_macs : [];

function write_vap_section(sec, dev_name, is_6g, vap) {
	let vid = int(vap.vlan_id || 0);
	let net_name = (vid >= 2) ? `zmesh_vlan_${vid}` : 'lan';
	let sec_info = akm_to_uci(vap.akm_mask, is_6g);
	let pass = vap.passphrase || '';

	ctx.set('wireless', sec, 'wifi-iface');
	ctx.set('wireless', sec, 'device', dev_name);
	ctx.set('wireless', sec, 'mode', 'ap');
	ctx.set('wireless', sec, 'network', net_name);
	ctx.set('wireless', sec, 'ssid', vap.ssid || 'ZMesh');
	ctx.set('wireless', sec, 'encryption', sec_info.enc);
	ctx.set('wireless', sec, 'ieee80211w', sec_info.ieee80211w);
	if (sec_info.need_key && length(pass) >= 8)
		ctx.set('wireless', sec, 'key', pass);
	else
		ctx.delete('wireless', sec, 'key');

	ctx.set('wireless', sec, 'hidden', vap.hidden ? '1' : '0');
	ctx.set('wireless', sec, 'isolate', vap.l2_isolate ? '1' : '0');
	ctx.set('wireless', sec, 'disabled', '0');
	ctx.set('wireless', sec, 'wds', (vid === 0) ? '1' : '0');
	ctx.set('wireless', sec, 'ieee80211k', vap.roam_11k ? '1' : '0');
	ctx.set('wireless', sec, 'bss_transition', vap.roam_11v ? '1' : '0');

	if (acl_mode === 'allow' && length(acl_macs) > 0) {
		ctx.set('wireless', sec, 'macfilter', 'allow');
		ctx.set('wireless', sec, 'maclist', acl_macs);
	} else if (acl_mode === 'deny' && length(acl_macs) > 0) {
		ctx.set('wireless', sec, 'macfilter', 'deny');
		ctx.set('wireless', sec, 'maclist', acl_macs);
	} else {
		ctx.delete('wireless', sec, 'macfilter');
		ctx.delete('wireless', sec, 'maclist');
	}

	let use_ft = !!vap.ft_11r && sec_info.need_key && length(pass) >= 8;
	if (use_ft) {
		let mdid = vap.derived_mdid || '5a4d';
		ctx.set('wireless', sec, 'ieee80211r', '1');
		ctx.set('wireless', sec, 'mobility_domain', mdid);
		ctx.set('wireless', sec, 'ft_over_ds', '0');
		if (sec_info.is_sae && vap.kh_key && length(vap.kh_key) === 32) {
			ctx.set('wireless', sec, 'ft_psk_generate_local', '0');
			ctx.set('wireless', sec, 'r0kh', [ `ff:ff:ff:ff:ff:ff,*,${vap.kh_key}` ]);
			ctx.set('wireless', sec, 'r1kh', [ `00:00:00:00:00:00,00:00:00:00:00:00,${vap.kh_key}` ]);
		} else {
			ctx.set('wireless', sec, 'ft_psk_generate_local', '1');
			ctx.delete('wireless', sec, 'r0kh');
			ctx.delete('wireless', sec, 'r1kh');
		}
	} else {
		ctx.set('wireless', sec, 'ieee80211r', '0');
		ctx.delete('wireless', sec, 'mobility_domain');
		ctx.delete('wireless', sec, 'ft_psk_generate_local');
		ctx.delete('wireless', sec, 'r0kh');
		ctx.delete('wireless', sec, 'r1kh');
	}
}

for (let r in radios) {
	let r_vaps = [];
	for (let vi = 0; vi < length(vaps); vi++) {
		let bm = int(vaps[vi].band_mask || 0x07);
		if ((bm & r.bbit) || (r.bbit === 4 && (bm & 2)))
			push(r_vaps, { idx: vi, vap: vaps[vi] });
	}
	for (let k = 0; k < length(r_vaps); k++) {
		let entry = r_vaps[k];
		let sec_name;
		if (k === 0 && int(entry.vap.vlan_id || 0) === 0 && primary_ap_by_dev[r.name]) {
			sec_name = primary_ap_by_dev[r.name];
		} else {
			let clean_dev = replace(r.name, /[^A-Za-z0-9_]/g, '_');
			sec_name = `zmesh_ac_${entry.idx}_${clean_dev}`;
		}
		write_vap_section(sec_name, r.name, r.is_6g, entry.vap);
	}
}

ctx.commit('network');
ctx.commit('dhcp');
ctx.commit('firewall');
ctx.commit('wireless');

/* Apply L2 VLAN rate limits via 10-ac-ratelimit.sh (zero NPU coupling) */
if (fs.access(qos_hook)) {
	for (let vk in keys(vap_vid_info)) {
		let vi = vap_vid_info[vk];
		let vdev = `${bridge}.${vi.vid}`;
		system([ qos_hook, 'apply', vdev, `${vi.up_limit_kbps}`, `${vi.down_limit_kbps}` ]);
	}
}

if (!dry_run) {
	if (has_vlan_filtering) {
		system('/etc/init.d/network reload >/dev/null 2>&1');
		system('/etc/init.d/firewall reload >/dev/null 2>&1');
		system('/etc/init.d/dnsmasq reload >/dev/null 2>&1');
	}
	system('/sbin/wifi reload >/dev/null 2>&1');
}

exit(0);
