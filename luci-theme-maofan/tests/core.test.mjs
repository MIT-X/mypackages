import assert from 'node:assert/strict';
import fs from 'node:fs';
// Run with `node --test tests/core.test.mjs` after running `python3 scripts/check-js.py`.
import core from './core-runtime.mjs';

for (const ip of ['8.8.8.8', '1.1.1.1', '223.5.5.5'])
	assert.equal(core.public4(ip), true, ip);

for (const ip of [
	'0.0.0.0', '10.0.0.1', '100.64.0.1', '100.127.255.254', '127.0.0.1',
	'169.254.1.1', '172.16.0.1', '192.168.1.1', '192.0.2.1', '198.18.0.1',
	'198.51.100.1', '203.0.113.1', '224.0.0.1', '255.255.255.255',
	'300.1.1.1', '::1', 'bad'
])
	assert.equal(core.public4(ip), false, ip);

const wan = { up: true, ip: '8.8.8.8', device: 'pppoe-wan' };
const nat = { time: 100, wan_ip: '8.8.8.8', device: 'pppoe-wan', public_ip: '8.8.8.8' };
assert.equal(core.ipStatus(wan, nat, 110).kind, 'ok');
assert.equal(core.ipStatus(wan, { ...nat, public_ip: '1.1.1.1' }, 110).kind, 'warn');
assert.equal(core.ipStatus(wan, nat, 90000).kind, 'muted');
assert.equal(core.ipStatus(wan, { ...nat, device: 'eth0' }, 110).kind, 'muted');
assert.equal(core.ipStatus(wan, null, 110).kind, 'muted');
assert.equal(
	core.ipStatus({ ...wan, ip: '192.168.1.1' }, { ...nat, wan_ip: '192.168.1.1', public_ip: '192.168.1.1' }, 110).kind,
	'muted'
);
assert.equal(core.ipStatus({ role: 'lan', up: false }, null, 110).text, 'LAN IPv4 未连接');

// Uplink role labels: default WAN, LAN bypass router (旁路由), LAN without gateway
assert.deepEqual(
	((u) => ({ role: u.role, bypass: u.bypass, status: u.status, rxNote: u.rxNote, ipLabel: u.ipLabel }))(core.uplink(wan)),
	{ role: 'wan', bypass: false, status: '网络正常', rxNote: 'WAN 实际接收速率', ipLabel: 'WAN IPv4' }
);
assert.equal(core.uplink({ up: false }).status, 'WAN 未连接');
const bypass = core.uplink({ role: 'lan', bypass: true, up: true, ip: '192.168.1.2' });
assert.equal(bypass.status, '旁路由 · 已联网');
assert.equal(bypass.rxNote, 'LAN 实际接收速率');
assert.equal(bypass.txNote, 'LAN 实际发送速率');
assert.equal(bypass.ipLabel, 'LAN IPv4');
assert.equal(bypass.proto, '旁路由');
assert.equal(bypass.natTitle, '上游 NAT');
assert.equal(bypass.natNote, '上游');
assert.equal(core.uplink({ role: 'lan', up: true }).status, 'LAN 已连接');
assert.equal(core.uplink({ role: 'lan', up: false }).status, 'LAN 未连接');

// Cellular/CPE uplink is labelled "CPE" instead of wired "WAN" (PR #115)
const cpe = core.uplink({ role: 'wan', cellular: true, up: true, ip: '10.135.15.155' });
assert.equal(cpe.name, 'CPE');
assert.equal(cpe.status, '网络正常');
assert.equal(cpe.rxNote, 'CPE 实际接收速率');
assert.equal(cpe.txNote, 'CPE 实际发送速率');
assert.equal(cpe.ipLabel, 'CPE IPv4');
assert.equal(cpe.natNote, 'CPE');
assert.equal(core.uplink({ role: 'wan', cellular: true, up: false }).status, 'CPE 未连接');
assert.equal(core.ipStatus({ role: 'wan', cellular: true, up: false }, null, 110).text, 'CPE IPv4 未连接');
assert.equal(core.uplink({ role: 'lan', cellular: true, bypass: true, up: true }).name, 'LAN');

// Shared physical WAN rate_device override (PR #103)
const shared = {
	wan: { ...wan, rate_device: 'eth1' },
	wans: [
		{ name: 'wan', up: true, device: 'pppoe-wan' },
		{ name: 'wan2', up: true, device: 'pppoe-wan2' }
	]
};
const notes = core.uplink(shared.wans[1], shared.wan.rate_device);
assert.equal(notes.rxNote, '网口 eth1 接收速率');
assert.equal(notes.txNote, '网口 eth1 发送速率');
const auto = { ...shared, wan };
const partial = [shared.wans[0], { ...shared.wans[1], up: false }];
assert.notEqual(core.wanRateKey(shared), core.wanRateKey(auto));
assert.notEqual(core.wanRateKey(shared), core.wanRateKey({ wan: { rate_device: 'eth2' } }));
assert.equal(core.wanRateKey(shared), core.wanRateKey({ ...shared, wans: partial }));
assert.notEqual(core.wanRateKey(auto), core.wanRateKey({ ...auto, wans: partial }));

assert.equal(core.delta(10, 20, 3), null);
assert.equal(core.delta(20, 10, 0), null);
assert.equal(core.delta(40, 10, 3), 10);
assert.equal(core.delta(400, 100, 60), null);
assert.equal(core.delta(400, 100, 60, 120), 5);

assert.equal(core.cpu([200, 0, 0, 100, 0], [100, 0, 0, 100, 0]), 100);
assert.equal(core.cpu([100, 0, 0, 200, 0], [100, 0, 0, 100, 0]), 0);
assert.equal(core.cpu([1, 0, 0, 1, 0], [2, 0, 0, 2, 0]), null);

// History merging: dedupe by timestamp, sort ascending, trim older than maxAge
const merged = core.mergeHistory(
	[{ time: 50, rx: 1, tx: 2 }, { time: 900, rx: 10, tx: 20 }],
	[[900, 15, 25], [903, 30, 40], [897, 5, 6]],
	1000,
	900
);
assert.deepEqual(merged, [
	{ time: 897, rx: 5, tx: 6 },
	{ time: 900, rx: 15, tx: 25 },
	{ time: 903, rx: 30, tx: 40 }
]);

assert.deepEqual(core.rateParts(null), { num: '—', unit: '' });
assert.deepEqual(core.rateParts(12500000), { num: '100.0', unit: 'Mbps' });
assert.deepEqual(core.rateParts(25000), { num: '200', unit: 'Kbps' });

assert.equal(core.compareVersion('v0.8.0', '0.7.4'), 1);
assert.equal(core.compareVersion('0.8.0', '0.8.0'), 0);
assert.equal(core.compareVersion('0.7.9', '0.8.0'), -1);
assert.equal(core.compareVersion('0.8.0-r2', '0.8.0-r1'), 1);
assert.equal(core.compareVersion('invalid', '0.8.0'), 0);

// Multi-WAN summarization & selection
const singleSummary = core.summarizeWans(null, { name: 'wan', up: true, ip: '1.2.3.4' });
assert.equal(singleSummary.total, 1);
assert.equal(singleSummary.online, 1);
assert.equal(singleSummary.state, 'ok');
assert.equal(singleSummary.primary.name, 'wan');

const dualAllUp = core.summarizeWans([
	{ name: 'wan1', label: 'WAN1', up: true },
	{ name: 'wan2', label: 'WAN2', up: true }
]);
assert.equal(dualAllUp.total, 2);
assert.equal(dualAllUp.online, 2);
assert.equal(dualAllUp.state, 'ok');
assert.deepEqual(dualAllUp.offlineNames, []);

const dualPartial = core.summarizeWans([
	{ name: 'wan1', label: 'WAN1', up: false },
	{ name: 'wan2', label: 'WAN2', up: true }
]);
assert.equal(dualPartial.total, 2);
assert.equal(dualPartial.online, 1);
assert.equal(dualPartial.state, 'partial');
assert.deepEqual(dualPartial.offlineNames, ['WAN1']);
assert.equal(dualPartial.primary.name, 'wan2');

const dualDown = core.summarizeWans([
	{ name: 'wan1', label: 'WAN1', up: false },
	{ name: 'wan2', label: 'WAN2', up: false }
]);
assert.equal(dualDown.state, 'down');
assert.equal(dualDown.online, 0);

assert.equal(core.pickActiveWan(dualPartial.list, 'wan1', null).name, 'wan1');
assert.equal(core.pickActiveWan(dualPartial.list, 'missing', null).name, 'wan2');
assert.equal(core.pickActiveWan(dualPartial.list, null, null).name, 'wan2');
assert.equal(core.pickActiveWan(null, null, { name: 'wan', up: true }).name, 'wan');

// Dashboard ingestSamples: prefer fresh collector latest_rate over raw counter delta,
// falling back to raw counter delta when collector is inactive/stale/partial/missing.
{
	const dashSrc = fs.readFileSync(new URL('../packages/luci-app-maofan/htdocs/luci-static/resources/maofan/dashboard.js', import.meta.url), 'utf8');
	const fnSrc = dashSrc.slice(dashSrc.indexOf('function ingestSamples'), dashSrc.indexOf('function resolveDeviceRates'));
	const runIngest = new Function('core', `
		let samples = [], lastWanDevice = null, needHistory = true;
		${fnSrc}
		return function(seq) {
			samples = []; lastWanDevice = null; needHistory = true;
			let out = null;
			for (const s of seq) out = ingestSamples(s);
			return { out, samples };
		};
	`)(core);
	for (const kind of ['missing', 'stale', 'old_tick', 'inactive', 'partial', 'valid', 'valid_zero', 'repeat']) {
		const s = {
			wan: { device: 'pppoe-wan' }, time: 104, uptime: 104,
			counters: { rx: 300, tx: 600 }, _previous: { uptime: 101, counters: { rx: 0, tx: 0 } },
			collector: { running: true, updated: 103, interval: 3 },
			latest_rate: { time: 103, rx: 1000, tx: 2000 }
		};
		if (kind === 'missing') s.latest_rate = null;
		if (kind === 'stale') s.latest_rate.time = s.collector.updated = 90;
		if (kind === 'old_tick') s.latest_rate.time = 100;
		if (kind === 'inactive') s.collector.running = false;
		if (kind === 'partial') s.latest_rate.tx = null;
		if (kind === 'valid_zero') s.latest_rate.rx = s.latest_rate.tx = 0;
		const res = runIngest(kind === 'repeat' ? [s, s] : [s]);
		const expRx = kind === 'valid_zero' ? 0 : ((kind === 'valid' || kind === 'repeat') ? 1000 : 100);
		assert.equal(res.out.rx, expRx, `ingestSamples ${kind} rx`);
		assert.equal(res.out.tx, expRx * 2, `ingestSamples ${kind} tx`);
		assert.equal(res.samples.length, 1, `ingestSamples ${kind} sample count`);
		assert.equal(res.samples[0].time, expRx === 100 ? 104 : 103, `ingestSamples ${kind} time`);
	}
}

console.log('Passed public-address, freshness, WAN isolation, uplink role labels, counter reset, CPU, rateParts, version, multi-WAN, ingestSamples and history merge checks');
