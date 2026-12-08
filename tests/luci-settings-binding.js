#!/usr/bin/env node
'use strict';
const fs = require('fs');
const assert = require('assert');
const vm = require('vm');

function node(tag, attrs, children) {
  const n = { tag, attrs: attrs || {}, children: [], style: {}, value: '', parentNode: null, firstChild: null,
    appendChild(child) { if (child == null) return child; if (typeof child !== 'object') child={textContent:String(child)}; this.children.push(child); child.parentNode = this; this.firstChild = this.children[0] || null; return child; },
    removeChild(child) { this.children.splice(this.children.indexOf(child), 1); this.firstChild = this.children[0] || null; },
    setAttribute(key,value) { this.attrs[key]=value; }, querySelector() { return null; }, querySelectorAll() { return []; }, replaceChild(next, old) { this.children[this.children.indexOf(old)] = next; next.parentNode = this; this.firstChild = this.children[0] || null; }
  };
  if (Array.isArray(children)) children.forEach(child => { if (child != null) n.appendChild(child); });
  else if (children != null) n.appendChild(typeof children === 'string' ? { textContent: children } : children);
  return n;
}
String.prototype.format = function(...args) { let i=0; return this.replace(/%[sd]/g, () => String(args[i++])); };
const translate = value => new String(value);
const options = [];
let lastTextarea = null;
const form = {
  Map: function(config) { this.config=config; this.section=(Type, sectionType) => {
    const section={ tabs: [], tab(name) { this.tabs.push(name); }, taboption(tab,type,option,title) {
      const o={ tab,type,option,title, value(){}, depends(){}, retain:false,
        renderWidget(){return node('input');} };
      options.push(o); return o;
    }};
    return section;
  }; this.render=()=>Promise.resolve(node('form')); },
  TypedSection: function(){}, Flag: function(){}, Value: function(){}, DynamicList: function(){}, ListValue: function(){}
};
const view = { extend: value => value };
const rpc = { declare: () => () => Promise.resolve({ok:true}) };
const fakeWindow = { scrollY:0, scrollX:0, requestAnimationFrame(){}, confirm(){return true;} };
const modules = { view,rpc,form,ui:{tabs:{initTabGroup(){}}},uci:{load(){}},poll:{add(){}},'wanguard.ui':{
  styles(){return ''}, stateBadge(label){return node('span',{},label)}, requestCount(value){return `${value} requests`;},
  kpi(){return node('div')}, groupArpCycles(){return []}, availabilityTableRows(){return node('table')}, diagnosticGroups(){return node('div')}
}};
const source = fs.readFileSync('luci/htdocs/luci-static/resources/view/network/wanguard.js','utf8');
const context = { console, Promise, Number, Math, Date, Intl, JSON, Array, Object, String, RegExp, Error,
  E:node, _:translate, view, rpc, form, ui:modules.ui, uci:modules.uci, poll:modules.poll, wanguardUI:modules['wanguard.ui'], window:fakeWindow, document:{createElement(){lastTextarea=node('textarea');lastTextarea.select=function(){};return lastTextarea;},body:{appendChild(){},removeChild(){}},execCommand(){return true}},
  navigator:{}, Blob:function(){}, URL:{}, setTimeout(){}, refreshWanguardView:null };
const sandbox = vm.createContext(context);
vm.runInContext("String.prototype.format=function(){let a=arguments,i=0;return this.replace(/%[sd]/g,()=>String(a[i++]));};",sandbox);
const factory = vm.runInContext(`(function(){${source}\n})`, sandbox);
const resource = factory();
function walk(root, predicate, found=[]) {
  if (!root || typeof root !== 'object') return found;
  if (predicate(root)) found.push(root);
  (root.children || []).forEach(child => walk(child,predicate,found));
  return found;
}
function textOf(root) {
  if (root == null) return '';
  if (typeof root !== 'object' || root instanceof String) return String(root);
  return (root.textContent || '') + (root.children || []).map(textOf).join('');
}
(async () => {
  const eventData=[
    {time:'1796701930',type:'monitor_starting',diagnosis:'starting',detail:'started_at=1796701930; startup_grace_seconds=12'},
    {time:'1796701935',type:'heartbeat',diagnosis:'healthy',detail:'monitor process healthy; wan_diagnosis=healthy'}
  ];
  const rendered=await resource.render([null,null,{events:eventData},{records:[]}]);
  const check = options.find(o => o.tab === 'monitoring' && o.option === 'interval');
  const arp = options.find(o => o.tab === 'arp' && String(o.title) === 'Request interval (seconds)');
  assert(check, 'Monitoring tab must expose Check interval');
  assert(arp, 'ARP tab must expose Request interval');
  assert.strictEqual(check.ucisection, undefined, 'Check interval stays on main section');
  assert.strictEqual(check.ucioption || check.option, 'interval');
  assert.strictEqual(arp.option, 'arp_request_interval', 'LuCI widget identifier must be unique within TypedSection');
  assert.strictEqual(arp.uciconfig, 'wanguard');
  assert.strictEqual(arp.ucisection, 'keepalive');
  assert.strictEqual(arp.ucioption, 'interval', 'ARP interval maps only to keepalive.interval');
  assert.notStrictEqual(check.option, arp.option, 'main and keepalive fields cannot collide in LuCI widget IDs');
  const values={ main:{interval:'10'}, keepalive:{interval:'1',requests_per_cycle:'3'} };
  function read(option, section='main') { return values[option.ucisection || section][option.ucioption || option.option]; }
  function write(option, value, section='main') { values[option.ucisection || section][option.ucioption || option.option]=value; }
  assert.strictEqual(read(check),'10'); assert.strictEqual(read(arp),'1');
  write(arp,'2'); assert.strictEqual(values.main.interval,'10'); assert.strictEqual(values.keepalive.interval,'2');
  write(check,'15'); assert.strictEqual(values.main.interval,'15'); assert.strictEqual(values.keepalive.interval,'2');
  write(options.find(o=>o.tab==='arp'&&o.option==='requests_per_cycle'),'4');
  assert.strictEqual(values.keepalive.requests_per_cycle,'4');
  assert.strictEqual(values.keepalive.interval,'2');
  const eventsTab=rendered.children.find(tab=>String(tab.attrs['data-tab-title'])==='Events');
  const eventList=eventsTab.children[0].children[1];
  const expandable=walk(eventList,n=>n.tag==='details');
  assert.strictEqual(expandable.length,1,'only the event with retained extra data gets an openable row');
  assert(textOf(expandable[0]).includes('Startup grace period'),'opening startup event exposes its useful grace-period detail');
  assert(textOf(expandable[0]).includes('12 s'));
  assert(!textOf(expandable[0]).includes('1796701930'),'Unix timestamps stay out of expanded human-readable event details');
  assert.strictEqual(walk(eventList,n=>n.attrs&&n.attrs.class==='wanguard-event-row').length,2);
  const copyButtons=walk(expandable[0],n=>n.tag==='button');
  copyButtons.find(b=>textOf(b).includes('Copy event')).attrs.click();
  assert(lastTextarea.value.includes('Startup grace period: 12 s'));
  assert(!lastTextarea.value.includes('1796701930'));
  copyButtons.find(b=>textOf(b).includes('Copy JSON')).attrs.click();
  const eventJson=JSON.parse(lastTextarea.value);
  assert.strictEqual(eventJson.detail,eventData[0].detail,'event JSON copy preserves original raw data');
  assert.strictEqual(eventJson.time,eventData[0].time);
  console.log('LuCI settings binding regression passed: distinct widgets, correct UCI sections, independent writes.');
  console.log('LuCI event fixture passed: only expandable events show a disclosure; event detail and copies remain useful.');
})().catch(error => { console.error(error); process.exitCode=1; });
