'use strict';
import { expand_ipv6, canon_ip, compress_ipv6, format_display_ip } from '../packages/maofan-data/root/usr/share/maofan/iputil.uc';
import { parse_cli_devices, parse_cli_info, parse_cli_assoclist } from '../packages/maofan-data/root/usr/share/maofan/wifi.uc';

let passed = 0;
function assert_eq(actual, expected, name) {
	if (actual !== expected) {
		warn(sprintf('FAIL [%s]: expected=%J actual=%J\n', name, expected, actual));
		exit(1);
	}
	passed++;
}

// 1. IPv6 canonicalization & compression tests
assert_eq(canon_ip('192.168.1.50'), '192.168.1.50', 'ipv4 passthrough');
assert_eq(
	canon_ip('2408:8215:1::1'),
	'2408:8215:0001:0000:0000:0000:0000:0001',
	'compressed ipv6 -> expanded'
);
assert_eq(
	canon_ip('2408:8215:0001:0000:0000:0000:0000:0001'),
	canon_ip('2408:8215:1::1'),
	'conntrack expanded matches ip neigh compressed'
);
assert_eq(canon_ip('::1'), '0000:0000:0000:0000:0000:0000:0000:0001', 'loopback ::1');
assert_eq(canon_ip('FE80::1%br-lan'), 'fe80:0000:0000:0000:0000:0000:0000:0001', 'strip zone + lowercase');
assert_eq(canon_ip('::ffff:192.168.1.1'), '0000:0000:0000:0000:0000:ffff:c0a8:0101', 'ipv4-mapped ipv6');
assert_eq(compress_ipv6('2408:8215:0001:0000:0000:0000:0000:0001'), '2408:8215:1::1', 'compress ipv6');
assert_eq(compress_ipv6('0000:0000:0000:0000:0000:0000:0000:0001'), '::1', 'compress ::1');
assert_eq(format_display_ip('192.168.1.50'), '192.168.1.50', 'display ipv4');
assert_eq(format_display_ip('2408:8215:0001:0000:0000:0000:0000:000a'), '2408:8215:1::a', 'display compressed ipv6');

// 2. CLI iwinfo parsing tests (Issue #11)
let sample_list =
	'wlan13    ESSID: "MaoFan_5G"\n' +
	'          Access Point: AA:BB:CC:11:22:33\n' +
	'mld-wifi0 ESSID: "MaoFan_MLO"\n' +
	'          Mode: Master\n';
let devs = parse_cli_devices(sample_list);
assert_eq(length(devs), 2, 'cli devices count');
assert_eq(devs[0], 'wlan13', 'cli dev 0');
assert_eq(devs[1], 'mld-wifi0', 'cli dev 1');

let sample_info =
	'phy1-ap0  ESSID: "Home_5G"\n' +
	'          Access Point: AA:BB:CC:DD:EE:FF\n' +
	'          Mode: Master  Channel: 36 (5.180 GHz)  HT Mode: HE160\n' +
	'          Encryption: mixed WPA2/WPA3 PSK/SAE (CCMP)\n';
let info = parse_cli_info(sample_info);
assert_eq(info.ssid, 'Home_5G', 'cli ssid');
assert_eq(info.mode, 'Master', 'cli mode');
assert_eq(info.channel, 36, 'cli channel');
assert_eq(info.frequency, 5180, 'cli frequency MHz');
assert_eq(info.htmode, 'HE160', 'cli htmode');
assert_eq(info.encryption?.enabled, true, 'cli enc enabled');

let sample_assoc =
	'AA:11:22:33:44:55  -52 dBm / -95 dBm (SNR 43)  120 ms ago\n' +
	'\tRX: 2401.9 Mbit/s, EHT-MCS 11, 160MHz, 2 spatial streams\n' +
	'\tTX: 1200.8 Mbit/s, HE-MCS 11, 80MHz, 2 spatial streams\n';
let stas = parse_cli_assoclist(sample_assoc);
assert_eq(length(stas), 1, 'cli assoc count');
assert_eq(stas[0].mac, 'aa:11:22:33:44:55', 'cli assoc mac');
assert_eq(stas[0].signal, -52, 'cli assoc signal');
assert_eq(stas[0].rx.rate, 2401900, 'cli assoc rx kbit/s');
assert_eq(stas[0].rx.mhz, 160, 'cli assoc rx mhz');
assert_eq(stas[0].rx.nss, 2, 'cli assoc rx nss');
assert_eq(stas[0].rx.eht, true, 'cli assoc wifi 7 eht');
assert_eq(stas[0].tx.rate, 1200800, 'cli assoc tx kbit/s');
assert_eq(stas[0].tx.he, true, 'cli assoc wifi 6 he');

assert_eq(length(parse_cli_assoclist('No station connected\n')), 0, 'cli assoc empty');

print(sprintf('Passed %d v1.2.0 iputil & wifi tests\n', passed));
