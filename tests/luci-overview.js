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
function kpiBlock(hero, title) {
  const block = walk(hero, n => n.attrs && n.attrs.class === 'wanguard-kpi')
    .find(b => b.children.length && textOf(b.children[0]) === title);
  assert(block, 'overview card renders an ' + title + ' KPI');
  return block;
}
function onlineStatus() {
  return { paused: false, monitor_enabled: true, state: 'healthy', confidence: 'confirmed',
    connectivity_state: 'online', connectivity_losses: 0, ever_connected: true,
    diagnostic_outages: { confirmed_outages: 0, recovered_outages: 0, total_observed_downtime_seconds: 0 },
    coverage: { connectivity_availability_percent: 100 },
    arp_keepalive: { mode: 'automatic', state: 'inactive' } };
}
(async () => {
  const nowSec = Math.floor(Date.now() / 1000);
  const base = onlineStatus();
  base.diagnostic_outages = { confirmed_outages: 2, recovered_outages: 1, total_observed_downtime_seconds: 90 };
  const up = resource.render([base, { events: [{ time: String(nowSec - 4000), type: 'connectivity_established' }] }]);
  const hero = walk(up, n => n.attrs && String(n.attrs.class || '').includes('wanguard-overview-hero'))[0];
  assert(hero, 'overview renders the hero card');
  assert.strictEqual(walk(up, n => n.tag === 'table').length, 0, 'the duplicate list is gone');
  const card = textOf(hero);
  assert(!card.includes('online'), 'connectivity word is not repeated');
  assert(!card.includes('confirmed'), 'confidence suffix stays out of the card');
  const badge = walk(hero, n => n.attrs && String(n.attrs.class || '').includes('wanguard-state-good'))[0];
  assert(badge && textOf(badge) === 'Healthy', 'diagnosis badge mirrors the main page');
  const capsule = walk(hero, n => n.attrs && String(n.attrs.class || '').includes('wanguard-monitor-good'))[0];
  assert(capsule && textOf(capsule) === 'Running', 'monitor state lives in the capsule only');
  assert.strictEqual(textOf(kpiBlock(hero, 'Availability').children[1]), '100%', 'overview never shows 100.000%');
  const uptime = kpiBlock(hero, 'Uptime');
  assert(textOf(uptime.children[1]).includes('1 h 6 min'), 'long uptime shows coarse duration');
  assert(!textOf(uptime.children[1]).includes('40 s'), 'long uptime omits seconds');
  assert(textOf(uptime.children[2] || {}).includes('since'), 'uptime keeps the counter start');
  const outages = kpiBlock(hero, 'Outages');
  assert.strictEqual(textOf(outages.children[1]), '2');
  assert(textOf(outages.children[2] || {}).includes('Recovered 1'), 'outage counts stay compact in one KPI');
  assert(textOf(outages.children[2] || {}).includes('1 min 30 s'), 'total downtime rides along');
  const pillMode = walk(hero, n => n.attrs && String(n.attrs.class || '').includes('wanguard-arp-pill-mode'))[0];
  const pillState = walk(hero, n => n.attrs && String(n.attrs.class || '').includes('wanguard-arp-pill-state'))[0];
  assert(pillMode && textOf(pillMode) === 'AUTO', 'ARP pill abbreviates the mode part');
  assert(pillState && textOf(pillState) === 'INACTIVE', 'ARP pill state stays unhyphenated');
  const shortUp = resource.render([onlineStatus(), { events: [{ time: String(nowSec - 200), type: 'connectivity_established' }] }]);
  assert(textOf(shortUp).includes('3 min 20 s'), 'short uptime keeps seconds');
  const paused = resource.render([Object.assign(onlineStatus(), { paused: true }), { events: [] }]);
  const pausedCapsule = walk(paused, n => n.attrs && String(n.attrs.class || '').includes('wanguard-monitor-warning'))[0];
  assert(pausedCapsule && textOf(pausedCapsule) === 'Paused', 'pause shows in the running pill');
  const active = resource.render([Object.assign(onlineStatus(), { diagnostic_outages: { confirmed_outages: 1, recovered_outages: 0, total_observed_downtime_seconds: 65, active_outage: true, active_duration_seconds: 65 } }), { events: [] }]);
  assert(textOf(active).includes('Active outage:'), 'active outage surfaces as a card alert');
  const down = resource.render([null, { events: [] }]);
  assert(textOf(down).includes('Daemon unavailable'), 'missing daemon still renders a fallback row');
  console.log('WanGuard overview hero passed: card-only summary, coarse uptime, exact availability, ARP pill.');
})().catch(error => { console.error(error); process.exit(1); });
