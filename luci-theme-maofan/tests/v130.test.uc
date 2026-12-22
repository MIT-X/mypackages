'use strict';
import { canon_ip, format_display_ip } from '../packages/maofan-data/root/usr/share/maofan/iputil.uc';
import { resolve_wans } from '../packages/maofan-data/root/usr/share/maofan/wan.uc';

let passed = 0, failed = 0;
function eq(name, actual, expected) {
	if (actual === expected) {
		passed++;
	} else {
		failed++;
		warn(sprintf('FAIL [%s]: expected=%J actual=%J\n', name, expected, actual));
	}
}

// 1. #39 iputil fast-path tests
eq('ipv4 fast pass', canon_ip('192.168.1.10'), '192.168.1.10');
eq('ipv6 39-char fast pass', canon_ip('2001:0db8:0000:0000:0000:0000:0000:0001'), '2001:0db8:0000:0000:0000:0000:0000:0001');
eq('ipv6 uppercase 39-char normalizes lowercase', canon_ip('2001:0DB8:0000:0000:0000:0000:0000:0001'), '2001:0db8:0000:0000:0000:0000:0000:0001');
eq('ipv6 compressed expands cleanly', canon_ip('2001:db8::1'), '2001:0db8:0000:0000:0000:0000:0000:0001');
eq('ipv6 display compresses', format_display_ip('2001:0db8:0000:0000:0000:0000:0000:0001'), '2001:db8::1');

// 2. #37 USB tethering WAN auto-discovery when wired wan is DOWN
let dump_usb = [
	{ interface: 'loopback', up: true, device: 'lo', l3_device: 'lo', proto: 'static' },
	{
		interface: 'lan', up: true, device: 'br-lan', l3_device: 'br-lan', proto: 'static',
		'ipv4-address': [{ address: '192.168.1.1', mask: 24 }]
	},
	{
		interface: 'wan', up: false, device: 'eth1', l3_device: 'eth1', proto: 'dhcp', metric: 0
	},
	{
		interface: 'tethering', up: true, device: 'usb0', l3_device: 'usb0', proto: 'dhcp', metric: 20,
		'ipv4-address': [{ address: '172.20.10.2', mask: 28 }],
		route: [{ target: '0.0.0.0', mask: 0, nexthop: '172.20.10.1' }]
	}
];
let fw_zones = [
	{ name: 'lan', network: ['lan'] },
	{ name: 'wan', network: ['wan', 'wan6'] }
];

let res_auto = resolve_wans('auto', dump_usb, fw_zones);
eq('usb auto primary is tethering', res_auto.primary?.name, 'tethering');
eq('usb auto primary is up', res_auto.primary?.up, true);
eq('usb auto any_up true', res_auto.any_up, true);
eq('usb auto role wan', res_auto.role, 'wan');

// Legacy default option wan 'wan' should also seamlessly fall back when wan is down and tethering is up
let res_legacy = resolve_wans('wan', dump_usb, fw_zones);
eq('usb legacy primary is tethering', res_legacy.primary?.name, 'tethering');
eq('usb legacy any_up true', res_legacy.any_up, true);

// When wired wan comes back UP with lower metric, wan becomes primary again
let dump_both_up = [
	dump_usb[0],
	dump_usb[1],
	{
		interface: 'wan', up: true, device: 'eth1', l3_device: 'eth1', proto: 'dhcp', metric: 10,
		'ipv4-address': [{ address: '198.51.100.2', mask: 24 }],
		route: [{ target: '0.0.0.0', mask: 0, nexthop: '198.51.100.1' }]
	},
	dump_usb[3]
];
let res_both = resolve_wans('auto', dump_both_up, fw_zones);
eq('both up prefers lower metric wan', res_both.primary?.name, 'wan');
eq('both up reports 2 wans', length(res_both.wans), 2);

// 3. Unplugged hotplug USBWAN (available=false / NO_DEVICE) in wan firewall zone must be hidden when main wan is up
let fw_with_usbwan = [
	{ name: 'lan', network: ['lan'] },
	{ name: 'wan', network: ['wan', 'wan6', 'usbwan'] }
];
let dump_unplugged_usb = [
	dump_usb[0],
	dump_usb[1],
	{
		interface: 'wan', up: true, available: true, device: 'eth0', l3_device: 'eth0', proto: 'dhcp', metric: 10,
		'ipv4-address': [{ address: '192.168.66.61', mask: 24 }],
		route: [{ target: '0.0.0.0', mask: 0, nexthop: '192.168.66.1' }]
	},
	{
		interface: 'usbwan', up: false, available: false, device: 'usb0', proto: 'dhcp',
		errors: [{ subsystem: 'interface', code: 'NO_DEVICE' }]
	}
];
let res_unplugged = resolve_wans('auto', dump_unplugged_usb, fw_with_usbwan);
eq('unplugged usbwan hidden from multi-wan', length(res_unplugged.wans), 1);
eq('unplugged usbwan keeps wan as primary', res_unplugged.primary?.name, 'wan');
eq('unplugged usbwan online count 1/1', res_unplugged.online_count, 1);

// Once USB device is attached (available=true), usbwan appears again
let dump_plugged_usb = [
	dump_unplugged_usb[0],
	dump_unplugged_usb[1],
	dump_unplugged_usb[2],
	{
		interface: 'usbwan', up: true, available: true, device: 'usb0', l3_device: 'usb0', proto: 'dhcp', metric: 20,
		'ipv4-address': [{ address: '172.20.10.2', mask: 28 }],
		route: [{ target: '0.0.0.0', mask: 0, nexthop: '172.20.10.1' }]
	}
];
let res_plugged = resolve_wans('auto', dump_plugged_usb, fw_with_usbwan);
eq('plugged usbwan shows in multi-wan', length(res_plugged.wans), 2);

print(sprintf('v130.test.uc: %d passed, %d failed\n', passed, failed));
exit(failed ? 1 : 0);
