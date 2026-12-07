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
console.log('Wanguard availability table render fixture passed (header + six real row elements).');
