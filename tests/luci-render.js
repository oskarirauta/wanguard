#!/usr/bin/env node
'use strict';

const fs = require('fs');
const assert = require('assert');
const source = fs.readFileSync('luci/htdocs/luci-static/resources/wanguard/ui.js', 'utf8');
String.prototype.format = function() {
	let i = 0;
	return this.replace(/%[sd]/g, () => String(arguments[i++]));
};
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
assert.strictEqual(completeCycle.requests_sent, 3, 'derived sent count comes from retained transmitted query records');
assert.strictEqual(moduleValue.requestCount(1), '1 request');
assert.strictEqual(moduleValue.requestCount(3), '3 requests');
const truncatedCycle = moduleValue.groupArpCycles(cycleRecords.slice(1), 3)[0];
assert.strictEqual(truncatedCycle.result, 'retained sample incomplete', 'truncated logs must not imply a complete cycle');
assert.strictEqual(truncatedCycle.requests_sent, 2, 'missing records must not be reported as sent or timed out');
const sendErrorCycle = moduleValue.groupArpCycles([
	{ event: 'arp_query', cycle_id: 'c2', cycle_index: 1, requests_expected: 2, result: 'reply', rtt_ms: 4, sent_at_ms: 400 },
	{ event: 'send_error', cycle_id: 'c2', cycle_index: 2, requests_expected: 2, error: 'permission denied', time_ms: 500 }
], 2)[0];
assert.strictEqual(sendErrorCycle.requests_attempted, 2);
assert.strictEqual(sendErrorCycle.requests_sent, 1, 'a send error is attempted but not counted as sent');
assert.strictEqual(sendErrorCycle.errors, 1);
const summarizedCycle = moduleValue.groupArpCycles(cycleRecords.concat([{event:'arp_cycle',cycle_id:'c1',requests_expected:3,replies:3,result:'success',ended_at_ms:310}]), 3)[0];
assert.strictEqual(summarizedCycle.result, 'success');
assert.strictEqual(summarizedCycle.children.length, 3, 'anomaly summary and query rows should be one expandable cycle');
assert.strictEqual(JSON.parse(JSON.stringify(summarizedCycle.raw_records)).length, 4, 'Copy JSON must retain the summary and original request records');
assert.strictEqual(moduleValue.percentShort(100), '100%', 'overview hero must not show 100.000%');
assert.strictEqual(moduleValue.percentShort(99.96), '>99.9%');
assert.strictEqual(moduleValue.percentShort(99.5), '99.5%');
assert.strictEqual(moduleValue.percentShort(0), '0.0%');
assert.strictEqual(moduleValue.percentShort(null), 'Unknown');
assert.strictEqual(moduleValue.elapsedSeconds(1000, 61000), 60);
assert.strictEqual(moduleValue.elapsedSeconds(2000, 1000), null);
assert.strictEqual(moduleValue.eventRowClass(0), 'wanguard-event-row cbi-rowstyle-1');
assert.strictEqual(moduleValue.eventRowClass(1), 'wanguard-event-row cbi-rowstyle-2');
const pill = moduleValue.arpPill('automatic', 'inactive', false);
assert.strictEqual(pill.tag, 'span');
assert.strictEqual(pill.children.length, 2);
assert.strictEqual(pill.children[0].children, 'AUTOMATIC');
assert.strictEqual(pill.children[1].children, 'INACTIVE');
const activePill = moduleValue.arpPill('automatic', 'active', true);
assert(activePill.attrs.class.indexOf('wanguard-arp-on') !== -1);
assert(activePill.children[1].children === 'ACTIVE');
assert(moduleValue.styles().indexOf('wanguard-overview-hero') !== -1, 'hero card styles must be present');
assert(moduleValue.styles().indexOf('wanguard-arp-pill') !== -1, 'ARP pill styles must be present');
console.log('Wanguard DOM fixtures passed (availability, diagnostics, complete and truncated ARP cycles).');
