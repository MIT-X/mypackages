'use strict';

import { sample_conntrack_flow, prune_conntrack_flows } from '../packages/maofan-data/root/usr/share/maofan/conntrack-accounting.uc';

function expect_delta(delta, rx, tx, label) {
	assert(delta[0] == rx && delta[1] == tx, label);
}

let baselines = {};
let prior_rx = 18000000000;
let prior_tx = 200000000;

expect_delta(sample_conntrack_flow(baselines, 'existing', prior_rx, prior_tx, 0),
	0, 0, 'first observation establishes a baseline without counting old bytes');
for (let mono in [6, 12, 18, 24, 30, 36, 42])
	prune_conntrack_flows(baselines, mono);
expect_delta(sample_conntrack_flow(baselines, 'existing', prior_rx, prior_tx, 48),
	0, 0, 'a reappearing flow with unchanged counters adds zero bytes');
prune_conntrack_flows(baselines, 54);
expect_delta(sample_conntrack_flow(baselines, 'existing', prior_rx + 144, prior_tx + 28, 60),
	144, 28, 'a reappearing flow adds only bytes since last seen');
expect_delta(sample_conntrack_flow(baselines, 'existing', 72, prior_tx + 56, 66),
	0, 28, 'a reset rebaselines only the affected direction');
expect_delta(sample_conntrack_flow(baselines, 'existing', 172, prior_tx + 66, 72),
	100, 10, 'a reset does not lose later increments');
expect_delta(sample_conntrack_flow(baselines, 'unseen', prior_rx, prior_tx, 72),
	0, 0, 'an unseen flow might have started before the current sampling window');
prune_conntrack_flows(baselines, 192);
assert(length(keys(baselines)) == 0, 'old missing baselines expire');
expect_delta(sample_conntrack_flow(baselines, 'existing', prior_rx, prior_tx, 198),
	0, 0, 'a reappearance after expiry establishes a new baseline');
baselines = {};

for (let sequence = 0; sequence < 4100; sequence++)
	sample_conntrack_flow(baselines, 'missing-' + sequence, 1, 1, 200);
sample_conntrack_flow(baselines, 'active', 100, 50, 206);
prune_conntrack_flows(baselines, 206);
assert(length(keys(baselines)) == 4097 && baselines.active != null,
	'only missing flows count toward the cache cap');
expect_delta(sample_conntrack_flow(baselines, 'missing-4099', prior_rx, prior_tx, 212),
	0, 0, 'a reappearance after cache eviction establishes a new baseline');

print('conntrack accounting tests passed\n');
