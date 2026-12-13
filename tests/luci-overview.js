#!/usr/bin/env node
'use strict';
const fs = require('fs');
const assert = require('assert');
const vm = require('vm');

function node(tag, attrs, children) {
  const n = { tag, attrs: attrs || {}, children: [],
    appendChild(child) { if (child == null) return child; if (typeof child !== 'object') child={textContent:String(child)}; this.children.push(child); return child; }
  };
  if (Array.isArray(children)) children.forEach(child => { if (child != null) n.appendChild(child); });
  else if (children != null) n.appendChild(typeof children === 'string' ? { textContent: children } : children);
  return n;
}
String.prototype.format = function(...args) { let i=0; return this.replace(/%[sd]/g, () => String(args[i++])); };
const translate = value => new String(value);
const uiSource = fs.readFileSync('luci/htdocs/luci-static/resources/wanguard/ui.js', 'utf8');
const uiBaseclass = { extend: function(properties) { function Resource() {} Resource.prototype = properties; return Resource; } };
const UiResource = new Function('E', '_', 'baseclass', 'require', uiSource)(node, translate, uiBaseclass, function() {});
const wanguardUI = new UiResource();
const source = fs.readFileSync('luci/htdocs/luci-static/resources/view/status/include/30_wanguard.js', 'utf8');
const context = { console, Promise, Number, Math, Date, JSON, Array, Object, String, RegExp,
  E: node, _: translate, baseclass: uiBaseclass, rpc: { declare: () => () => Promise.resolve(null) }, wanguardUI };
const sandbox = vm.createContext(context);
const factory = vm.runInContext(`(function(){${source}\n})`, sandbox);
const resource = new (factory())();
function walk(root, predicate, found=[]) {
  if (!root || typeof root !== 'object') return found;
  if (predicate(root)) found.push(root);
  (root.children || []).forEach(child => walk(child, predicate, found));
  return found;
}
function textOf(root) {
  if (root == null) return '';
  if (typeof root !== 'object' || root instanceof String) return String(root);
  return (root.textContent || '') + (root.children || []).map(textOf).join('');
}
function rowText(rendered, label) {
  const row = walk(rendered, n => n.tag === 'tr').find(tr =>
    tr.children.length > 1 && textOf(tr.children[0]) === label);
  assert(row, 'overview renders a ' + label + ' row');
  return textOf(row.children[1]);
}
function onlineStatus() {
  return { paused: false, monitor_enabled: true, state: 'healthy', confidence: 'confirmed',
    connectivity_state: 'online', connectivity_losses: 0, ever_connected: true,
    diagnostic_outages: { confirmed_outages: 0, recovered_outages: 0 },
    coverage: { connectivity_availability_percent: 100 },
    arp_keepalive: { mode: 'automatic', state: 'inactive' } };
}
(async () => {
  const nowSec = Math.floor(Date.now() / 1000);
  const longUp = resource.render([onlineStatus(), { events: [{ time: String(nowSec - 4000), type: 'connectivity_established' }] }]);
  assert(rowText(longUp, 'Measured availability') === '100%', 'overview never shows 100.000%');
  const uptime = rowText(longUp, 'Uptime');
  assert(uptime.includes('1 h 6 min') && uptime.includes('(since'), 'long uptime shows coarse duration with counter start: ' + uptime);
  assert(!uptime.includes('40 s'), 'long uptime omits seconds: ' + uptime);
  const diagnosis = rowText(longUp, 'Current diagnosis');
  assert(diagnosis.includes('Healthy'), 'diagnosis stays visible as a badge');
  assert(!diagnosis.includes('confirmed'), 'redundant confidence suffix is dropped: ' + diagnosis);
  const pillMode = walk(longUp, n => n.attrs && String(n.attrs.class || '').includes('wanguard-arp-pill-mode'))[0];
  const pillState = walk(longUp, n => n.attrs && String(n.attrs.class || '').includes('wanguard-arp-pill-state'))[0];
  assert(pillMode && textOf(pillMode) === 'AUTOMATIC', 'ARP pill carries the mode part');
  assert(pillState && textOf(pillState) === 'INACTIVE', 'ARP pill carries the state part unhyphenated');
  const shortUp = resource.render([onlineStatus(), { events: [{ time: String(nowSec - 200), type: 'connectivity_established' }] }]);
  assert(rowText(shortUp, 'Uptime').includes('3 min 20 s'), 'short uptime keeps seconds');
  const down = resource.render([null, { events: [] }]);
  assert(textOf(down).includes('Daemon unavailable'), 'missing daemon still renders a fallback row');
  console.log('Wanguard overview hero passed: coarse uptime, exact availability, badge diagnosis, ARP pill.');
})().catch(error => { console.error(error); process.exit(1); });
