#!/usr/bin/env node
'use strict';

const fs = require('fs');
const assert = require('assert');
const source = fs.readFileSync('luci/htdocs/luci-static/resources/wanguard/ui.js', 'utf8');
const translate = text => text;
const E = (tag, attrs, children) => ({ tag, attrs, children });
const baseclass = {
	extend: function(properties) {
		function Resource() {}
		Resource.prototype = properties;
		return Resource;
	}
};
const Resource = new Function('E', '_', 'baseclass', 'require', source)(E, translate, baseclass, function() {});
assert.strictEqual(typeof Resource, 'function', 'LuCI resource factory must return a constructor');
const moduleValue = new Resource();
const tableBuilder = moduleValue.availabilityTableRows;
const windows = {};
for (const key of ['1h', '12h', '24h', '7d', 'session', 'all']) windows[key] = {
	actual_tracking_seconds: 1200,
	connectivity_availability_percent: 99.5,
	confirmed_outages: 1,
	confirmed_downtime_seconds: 6,
	measurement_coverage_percent: 82.4
};
const table = tableBuilder(windows, n => `${n}s`, translate);
assert.strictEqual(table.tag, 'table');
assert.strictEqual(table.children.length, 7);
assert(table.children.every(row => row && row.tag === 'tr'));
assert(!table.children.some(row => String(row) === '[object HTMLTableRowElement]'));
const heading = E('h4', {}, 'DNS diagnostics');
const diagnosticsTable = E('table', {}, [E('tr', {}, [E('th', {}, 'Resolver')]), E('tr', {}, [E('td', {}, '127.0.0.1')])]);
const groups = moduleValue.diagnosticGroups([heading, diagnosticsTable]);
assert.strictEqual(groups.tag, 'div');
assert.strictEqual(groups.children.length, 2);
assert.strictEqual(groups.children[0], heading);
assert.strictEqual(groups.children[1], diagnosticsTable);
assert(groups.children.every(child => child && typeof child === 'object' && child.tag));
assert(!groups.children.some(child => String(child).indexOf('[object HTML') === 0));
const cycleRecords = [
	{ event: 'arp_query', cycle_id: 'c1', cycle_index: 1, requests_expected: 3, result: 'reply', rtt_ms: 4, sent_at_ms: 100 },
	{ event: 'arp_query', cycle_id: 'c1', cycle_index: 2, requests_expected: 3, result: 'reply', rtt_ms: 5, sent_at_ms: 200 },
	{ event: 'arp_query', cycle_id: 'c1', cycle_index: 3, requests_expected: 3, result: 'reply', rtt_ms: 6, sent_at_ms: 300 }
];
const completeCycle = moduleValue.groupArpCycles(cycleRecords, 3)[0];
assert.strictEqual(completeCycle.result, 'success');
assert.strictEqual(completeCycle.children.length, 3);
assert.strictEqual(completeCycle.rtt_ms, 5);
const truncatedCycle = moduleValue.groupArpCycles(cycleRecords.slice(1), 3)[0];
assert.strictEqual(truncatedCycle.result, 'retained sample incomplete', 'truncated logs must not imply a complete cycle');
const summarizedCycle = moduleValue.groupArpCycles(cycleRecords.concat([{event:'arp_cycle',cycle_id:'c1',requests_expected:3,replies:3,result:'success',ended_at_ms:310}]), 3)[0];
assert.strictEqual(summarizedCycle.result, 'success');
assert.strictEqual(summarizedCycle.children.length, 3, 'anomaly summary and query rows should be one expandable cycle');
assert.strictEqual(JSON.parse(JSON.stringify(summarizedCycle.raw_records)).length, 4, 'Copy JSON must retain the summary and original request records');
console.log('Wanguard DOM fixtures passed (availability, diagnostics, complete and truncated ARP cycles).');
