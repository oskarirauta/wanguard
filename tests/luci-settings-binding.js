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
const uiSource=fs.readFileSync('luci/htdocs/luci-static/resources/wanguard/ui.js','utf8');
const uiBaseclass={extend:function(properties){function Resource(){} Resource.prototype=properties; return Resource;}};
const UiResource=new Function('E','_','baseclass','require',uiSource)(node,translate,uiBaseclass,function(){});
const wanguardUI=new UiResource();
const modules = { view,rpc,form,ui:{tabs:{initTabGroup(){}}},uci:{load(){}},poll:{add(){}},'wanguard.ui':wanguardUI };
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
    {time:'1796701935',type:'heartbeat',diagnosis:'healthy',detail:'monitor process healthy; wan_diagnosis=healthy'},
    {time:'1796701940',type:'diagnostic_outage_started',diagnosis:'gateway_unreachable',detail:'confidence=confirmed; duration_seconds=30'}
  ];
  const liveStatus={state:'healthy',monitor_enabled:true,last_check_available:true,last_check_at:1796701940,last_check_diagnosis:'healthy',statistics_windows:{'24h':{actual_tracking_seconds:1439,known_state_seconds:1400,measurement_coverage_percent:97.3,connectivity_availability_percent:100,confirmed_outages:0,confirmed_downtime_seconds:0,window_fully_available:false}},diagnostic_outages:{},coverage:{},periodicity:{},arp_keepalive:{state:'inactive'}};
  const rendered=await resource.render([null,liveStatus,{events:eventData},{records:[]}]);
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
  const enableMonitoring=options.find(o=>o.tab==='monitoring'&&o.option==='enabled');
  assert(String(enableMonitoring.description).includes('ARP keepalive operates independently'),'monitoring setting explains that ARP keepalive is independent of monitoring');
  const bootBounce=options.find(o=>o.tab==='recovery'&&o.option==='boot_bounce');
  assert(bootBounce,'Recovery tab exposes the automatic boot bounce');
  assert.strictEqual(bootBounce.ucisection,'policy');
  const bootDelay=options.find(o=>o.tab==='recovery'&&o.option==='boot_bounce_delay');
  assert(bootDelay&&bootDelay.datatype==='range(60,86400)','boot bounce delay is bounded like other second-based settings');
  assert.strictEqual(bootDelay.ucisection,'policy');
  const bootMax=options.find(o=>o.tab==='recovery'&&o.option==='boot_bounce_max');
  assert(bootMax&&bootMax.datatype==='range(1,10)','automatic boot bounce attempts are capped');
  assert.strictEqual(bootMax.ucisection,'policy');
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
  assert.strictEqual(expandable.length,1,'only the diagnostic outage with useful details gets an openable row');
  assert(wanguardUI.styles().includes('.wanguard-ui .wanguard-event-line{display:grid'), 'production stylesheet defines the event row layout');
  assert(wanguardUI.styles().includes('.wanguard-ui .wanguard-local-alert-heading hr{display:block;width:100%'), 'production stylesheet makes the settings separator span its layout');
  assert(String(wanguardUI.monitorCapsule('Running','running').attrs.class).includes('wanguard-monitor-good'));
  assert(String(wanguardUI.monitorCapsule('Paused','paused').attrs.class).includes('wanguard-monitor-warning'));
  assert(String(wanguardUI.monitorCapsule('Disabled','disabled').attrs.class).includes('wanguard-monitor-neutral'));
  assert(wanguardUI.styles().includes('.wanguard-monitor-capsule{display:inline-block;align-self:flex-start;'), 'monitor capsule opts out of cross-axis flex stretching');
  assert(textOf(eventList).includes('Startup grace period: 12 s'),'simple monitoring-start event includes its grace period inline');
  assert(!expandable.some(n=>textOf(n).includes('Monitoring started')), 'simple startup events have no disclosure arrow/details');
  assert(!textOf(eventList).includes('1796701930'),'Unix timestamps stay out of human-readable event text');
  assert(String(eventsTab.children[0].attrs.class).includes('wanguard-ui'),'Events tab provides the scope required by production WanGuard CSS');
  const settingsTab=rendered.children.find(tab=>String(tab.attrs['data-tab-title'])==='Settings');
  assert(String(settingsTab.attrs.class).includes('wanguard-ui'),'Settings tab provides the scope required by the Local alert separator styles');
  assert.strictEqual(walk(eventList,n=>n.attrs&&n.attrs.class==='wanguard-event-disclosure-icon').length,1,'only events with useful details receive a disclosure arrow');
  assert(textOf(expandable[0]).includes('Confirmed'),'expanded diagnostic event exposes useful human-readable evidence');
  const eventRows=walk(eventList,n=>n.attrs&&String(n.attrs.class||'').includes('wanguard-event-row'));
  assert.strictEqual(eventRows.length,3);
  assert(eventRows.every((n,i)=>String(n.attrs.class).includes(i%2?'cbi-rowstyle-2':'cbi-rowstyle-1')),'event rows alternate LuCI cbi-rowstyle classes per day group');
  const copyButtons=walk(expandable[0],n=>n.tag==='button');
  copyButtons.find(b=>textOf(b).includes('Copy event')).attrs.click();
  assert(lastTextarea.value.includes('Confidence: confirmed'));
  assert(!lastTextarea.value.includes('1796701940'));
  copyButtons.find(b=>textOf(b).includes('Copy JSON')).attrs.click();
  const eventJson=JSON.parse(lastTextarea.value);
  assert.strictEqual(eventJson.detail,eventData[2].detail,'event JSON copy preserves original raw data');
  assert.strictEqual(eventJson.time,eventData[2].time);
  const bounceBox=walk(rendered,n=>n.attrs&&String(n.attrs.class||'').includes('wanguard-bounce-controls'))[0];
  assert(bounceBox,'forced bounce lives under monitoring controls');
  assert.strictEqual(bounceBox.style.display,'none','forced bounce stays hidden while the connection is healthy');
  const sickRender=await resource.render([null,Object.assign({},liveStatus,{state:'gateway_unreachable'}),{events:[]},{records:[]}]);
  const sickTab=sickRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
  const sickBounce=walk(sickTab,n=>n.attrs&&String(n.attrs.class||'').includes('wanguard-bounce-controls'))[0];
  assert(sickBounce&&sickBounce.style.display!=='none','forced bounce appears while the connection is unhealthy');
  const triggerRender=await resource.render([null,liveStatus,{events:[
    {time:'1796701945',type:'recovery_started',detail:'action=ifdown_ifup;trigger=boot_bounce'},
    {time:'1796701946',type:'recovery_started',detail:'action=ifdown_ifup;trigger=manual_bounce'}
  ]},{records:[]}]);
  const triggerTab=triggerRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Events');
  assert.strictEqual(walk(triggerTab,n=>n.tag==='dt'&&textOf(n)==='Trigger').length,2,'bounce events disclose their trigger');
  assert(walk(triggerTab,n=>n.tag==='dd'&&textOf(n)==='Automatic boot bounce').length===1);
  assert(walk(triggerTab,n=>n.tag==='dd'&&textOf(n)==='Manual bounce').length===1);
  const partialStatus={state:'healthy',monitor_enabled:true,last_check_available:true,last_check_at:1796701940,statistics_windows:{'24h':{actual_tracking_seconds:1439,known_state_seconds:1400,measurement_coverage_percent:97.3,connectivity_availability_percent:100,confirmed_outages:0,confirmed_downtime_seconds:0,window_fully_available:false}},diagnostic_outages:{},coverage:{},periodicity:{},arp_keepalive:{}};
  const partialRender=await resource.render([null,partialStatus,{events:[]},{records:[]}]);
  const partialStatusTab=partialRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
  const note=walk(partialStatusTab,n=>n.attrs&&String(n.attrs.class||'').includes('wanguard-period-note'))[0];
  assert(note,'status renders one combined period information element');
  assert.strictEqual(note.children.filter(Boolean).length,2,'no-outage summary and partial-history text share one native info element');
  assert(textOf(note).includes('23 min')&&textOf(note).includes('24-hour period'));
  assert(!textOf(note).includes('59 s'),'monitoring durations at five minutes or more omit seconds');
  assert(!textOf(note).includes('ⓘ'),'the LuCI theme supplies the sole info icon');
  async function periodNoteText(trackingSeconds) {
    partialStatus.statistics_windows['24h'].actual_tracking_seconds=trackingSeconds;
    const scoped=await resource.render([null,partialStatus,{events:[]},{records:[]}]);
    const scopedTab=scoped.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
    return textOf(walk(scopedTab,n=>n.attrs&&String(n.attrs.class||'').includes('wanguard-period-note'))[0]);
  }
  assert((await periodNoteText(299)).includes('4 min 59 s'),'durations under five minutes keep seconds');
  assert(!(await periodNoteText(301)).includes(' 1 s'),'durations over five minutes omit seconds');
  partialStatus.statistics_windows['24h'].actual_tracking_seconds=1439;
  assert(!textOf(partialStatusTab).includes('23 min 20 s'),'measured time omits seconds like other long monitoring spans');
  partialStatus.statistics_windows['24h'].window_fully_available=true;
  const fullRender=await resource.render([null,partialStatus,{events:[]},{records:[]}]);
  const fullTab=fullRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
  const fullNote=walk(fullTab,n=>n.attrs&&String(n.attrs.class||'').includes('wanguard-period-note'))[0];
  assert.strictEqual(fullNote.children.filter(Boolean).length,1,'complete periods omit the partial-history line');
  assert(!textOf(fullNote).includes('selected 24-hour period'));
  partialStatus.statistics_windows['24h'].confirmed_outages=null;
  const unknownOutageRender=await resource.render([null,partialStatus,{events:[]},{records:[]}]);
  const unknownTab=unknownOutageRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
  const unknownNote=walk(unknownTab,n=>n.attrs&&String(n.attrs.class||'').includes('wanguard-period-note'))[0];
  assert(textOf(unknownNote).includes('Outage count is unavailable'));
  assert(!textOf(unknownNote).includes('No confirmed outages'));

  const unavailableStatusRender=await resource.render([null,null,{events:[]},{records:[]}]);
  const unavailableStatus=unavailableStatusRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
  const unavailableStatusNote=walk(unavailableStatus,n=>n.tag==='p'&&String(n.attrs.class||'').includes('cbi-value-description'))[0];
  assert(unavailableStatusNote&&textOf(unavailableStatusNote).includes('daemon is unavailable'),'Status uses LuCI native info note when the daemon is unavailable');

  const arpRender=await resource.render([null,liveStatus,{events:[]},{records:[{event:'arp_query',time_ms:1796701951000,sequence:7,result:'reply',query_type:'unicast',rtt_ms:4,device:'eth0',source_ipv4:'192.0.2.2',gateway_ipv4:'192.0.2.1'},{event:'deactivated',time_ms:1796701950000,reason:'configuration_mode_changed',previous_mode:'always',new_mode:'automatic',device:'eth0',source_ipv4:'192.0.2.2',gateway_ipv4:'192.0.2.1'}]}]);
  const arpTab=arpRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='ARP log');
  const arpPanel=arpTab.children[0];
  const toggle=walk(arpPanel,n=>n.tag==='button'&&String(n.attrs.class||'').includes('wanguard-row-toggle'))[0];
  assert(toggle,'lifecycle records with useful mode transition details remain expandable');
  toggle.attrs.click();
  assert(textOf(arpPanel).includes('Configuration changed'),'historical reason is human-readable');
  assert(textOf(arpPanel).includes('Previous mode')&&textOf(arpPanel).includes('Always'),'historical mode is formatted consistently');
  assert(textOf(arpPanel).includes('New mode')&&textOf(arpPanel).includes('Automatic'));
  const arpJsonButton=walk(arpPanel,n=>n.tag==='button'&&textOf(n).includes('Copy JSON')).slice(-1)[0];
  arpJsonButton.attrs.click();
  assert.strictEqual(JSON.parse(lastTextarea.value).reason,'configuration_mode_changed','ARP JSON retains original technical codes');
  const queryToggle=walk(arpPanel,n=>n.tag==='button'&&String(n.attrs.class||'').includes('wanguard-row-toggle')&&textOf(n).includes('ARP request'))[0];
  queryToggle.attrs.click();
  assert(textOf(arpPanel).includes('Reply')&&textOf(arpPanel).includes('Unicast'),'historical query results and query type use human-readable labels: '+textOf(arpPanel));

  const cycleRender=await resource.render([null,{arp_keepalive:{requests_per_cycle:2}},{events:[]},{records:[
    {event:'arp_query',cycle_id:'cycle-ui-1',cycle_index:1,requests_expected:2,time_ms:1796701951000,result:'reply',query_type:'unicast',rtt_ms:4},
    {event:'arp_query',cycle_id:'cycle-ui-1',cycle_index:2,requests_expected:2,time_ms:1796701951100,result:'reply',query_type:'broadcast',rtt_ms:5}
  ]}]);
  const cycleTab=cycleRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='ARP log');
  const cyclePanel=cycleTab.children[0];
  const cycleToggle=walk(cyclePanel,n=>n.tag==='button'&&String(n.attrs.class||'').includes('wanguard-row-toggle')&&textOf(n).includes('ARP request cycle'))[0];
  assert(cycleToggle,'multi-request cycle remains expandable');
  cycleToggle.attrs.click();
  const individualHeading=walk(cyclePanel,n=>n.tag==='h5'&&textOf(n)==='Individual requests')[0];
  assert(individualHeading,'cycle expands its Individual requests table');
  const individualTable=individualHeading.parentNode.children.find(n=>n.tag==='table');
  const requestRows=individualTable.children.filter(n=>n.tag==='tr').slice(1);
  assert.deepStrictEqual(requestRows.map(row=>textOf(row.children[2])),['Unicast','Broadcast'],'individual query types use the same human-readable formatting as the cycle summary');
  const cycleCopyJson=walk(cyclePanel,n=>n.tag==='button'&&textOf(n)==='Copy JSON')[0];
  cycleCopyJson.attrs.click();
  const rawRecords=JSON.parse(lastTextarea.value).records;
  assert.deepStrictEqual(rawRecords.map(record=>record.query_type),['unicast','broadcast'],'query type formatting does not alter exported raw values');

  const pausedStatus=Object.assign({},liveStatus,{paused:true,pause_reason:'Planned maintenance',pause_started_at:1796701900,pause_duration_seconds:300,pause_remaining_seconds:122,last_check_diagnosis:'healthy'});
  const pausedRender=await resource.render([null,pausedStatus,{events:[]},{records:[]}]);
  const pausedTab=pausedRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
  assert(textOf(pausedTab).includes('Last known: Healthy'),'paused monitoring preserves the last completed connection result');
  assert(textOf(pausedTab).includes('Stale'),'paused latest check is marked stale');
  assert(textOf(pausedTab).includes('Planned maintenance')&&textOf(pausedTab).includes('Remaining'),'pause details are visible in the overview');
  assert.strictEqual(walk(pausedTab,n=>n.tag==='button'&&textOf(n)==='Resume monitoring').length,1,'paused overview has exactly one resume button');
  assert.strictEqual(walk(pausedTab,n=>n.tag==='button'&&textOf(n)==='Pause monitoring'&&n.disabled).length,0,'operational pause form is hidden while paused');
  assert(walk(pausedTab,n=>n.tag==='button'&&textOf(n)==='Start new session')[0].attrs.style.includes('display:none'),'starting a session is hidden during an active pause');
  const pausedHistory=walk(pausedTab,n=>n.attrs&&String(n.attrs.class||'').includes('wanguard-history-controls'))[0];
  assert(pausedHistory&&textOf(pausedHistory).includes('Reset all deletes WanGuard history')&&!textOf(pausedHistory).includes('Start new session keeps previous history'),'paused history help describes only the visible Reset action');
  assert(String(pausedHistory.attrs.class).includes('wanguard-history-controls-paused'),'paused history group does not leave a second separator under the hidden pause form');
  assert(wanguardUI.styles().includes('.wanguard-history-controls-paused{border-top:0;padding-top:0}'),'paused history group removes its redundant top divider');
  const disabledStatus=Object.assign({},liveStatus,{monitor_enabled:false,paused:false});
  const disabledRender=await resource.render([null,disabledStatus,{events:[]},{records:[]}]);
  const disabledTab=disabledRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
  assert(!textOf(disabledTab).includes('Monitoring controls'),'monitoring controls are omitted when monitoring is disabled');
  assert(textOf(disabledTab).includes('Not monitored'),'disabled monitoring is not shown as a network outage');

  const unavailableRender=await resource.render([null,null,{events:eventData},{records:[{event:'arp_query',time_ms:1796701951000,result:'reply',rtt_ms:4}]}]);
  const unavailableEvents=unavailableRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Events');
  const unavailableArp=unavailableRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='ARP log');
  assert(textOf(unavailableEvents).includes('daemon is unavailable'),'Events explains unavailable daemon state');
  assert(!walk(unavailableEvents,n=>n.tag==='button').length,'Events hides copy controls while daemon is unavailable');
  assert(textOf(unavailableArp).includes('daemon is unavailable'),'ARP log explains unavailable daemon state');
  assert(!walk(unavailableArp,n=>n.tag==='button').length&&!walk(unavailableArp,n=>n.tag==='table').length,'ARP log hides misleading values, logs and export controls while daemon is unavailable');
  const restoredRender=await resource.render([null,liveStatus,{events:eventData},{records:[]}]);
  assert(walk(restoredRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Events'),n=>n.tag==='button').length,'normal Events controls return when the daemon is available again');

  const comparisonFor=(passive,active)=>({
    passive:{tracked_seconds:passive,measured_seconds:passive,confirmed_downtime_seconds:0,measurement_coverage_percent:passive?100:0,availability_percent:passive?100:0,retained_outage_starts:passive?1:0},
    active:{tracked_seconds:active,measured_seconds:active,confirmed_downtime_seconds:0,measurement_coverage_percent:active?100:0,availability_percent:active?100:0,retained_outage_starts:active?2:0}
  });
  const statsFor=(passive,active)=>({actual_tracking_seconds:passive+active,known_state_seconds:passive+active,measurement_coverage_percent:100,connectivity_availability_percent:100,confirmed_outages:0,confirmed_downtime_seconds:0,window_fully_available:true,arp_activity_comparison:comparisonFor(passive,active)});
  const scopedStatus=Object.assign({},liveStatus,{status_at_ms:1796702500000,last_check_at:1796702500,
    monitoring_session:{started_at_ms:1796701958000,elapsed_seconds:542},
    arp_keepalive:Object.assign({},liveStatus.arp_keepalive,{configured_mode:'always',active:true,activation_reason:'always',activity_periods:[{started_at_ms:1796701900000,ended_at_ms:1796701950000,mode:'automatic'}]}),
    arp_activity_comparison:comparisonFor(473,1011),
    statistics_windows:{'1h':statsFor(473,1011),'12h':statsFor(473,1011),'24h':statsFor(473,1011),'7d':statsFor(473,1011),all:statsFor(473,1011),session:statsFor(0,542)}});
  const scopedRender=await resource.render([null,scopedStatus,{events:[]},{records:[]}]);
  const periodSelect=walk(scopedRender,n=>n.tag==='select'&&n.attrs.id==='wanguard-summary-period')[0];
  periodSelect.attrs.change({target:{value:'session'}});
  const selectedRender=await resource.render([null,scopedStatus,{events:[]},{records:[]}]);
  const scopedAnalysis=selectedRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
  const activityTable=walk(scopedAnalysis,n=>n.tag==='table').find(table=>textOf(table).includes('ARP active'));
  assert(activityTable&&textOf(activityTable).includes('9 min 2 s')&&!textOf(activityTable).includes('7 min 53 s'),'Current session ARP comparison excludes older daemon history: '+textOf(scopedAnalysis));
  const operatorButton=walk(scopedAnalysis,n=>n.tag==='button'&&textOf(n)==='Copy operator report')[0];
  operatorButton.attrs.click();
  assert(lastTextarea.value.includes('ARP active: tracked 9 min 2 s'),'operator report uses selected-period ARP context');
  assert(lastTextarea.value.includes('Mode: Always')&&lastTextarea.value.includes('Reason: Always mode is enabled'),'operator report uses human-readable ARP mode and reason labels');
  const arpAnalysisHeading=walk(scopedAnalysis,n=>n.attrs&&String(n.attrs.class||'').includes('wanguard-arp-analysis-heading'))[0];
  assert(arpAnalysisHeading,'ARP analysis state uses the dedicated aligned heading row');
  assert(wanguardUI.styles().includes('.wanguard-arp-analysis-heading{max-width:760px}'),'ARP analysis heading shares the overview content width');
  const arpContextNote=walk(scopedAnalysis,n=>n.tag==='p'&&textOf(n).includes('Outage starts are counted'))[0];
  assert(arpContextNote&&!textOf(arpContextNote).trim().startsWith('*'),'ARP context footnote has no redundant leading asterisk');

  const started=1796702200000, outageId=1796702200000000;
  const missing={available:true,found:false,state:'missing',gateway:'192.0.2.1',device:'eth0',last_known_gateway:true,observed_at_ms:started};
  const neighborReturned=Object.assign({},missing,{found:true,state:'REACHABLE',mac:'02:00:00:00:00:01',observed_at_ms:started+4000});
  const outageEvent=(type, time, detail, observations)=>({
    type, time:String(time/1000), detail:JSON.stringify(Object.assign({outage_id:outageId},detail)), observations
  });
  const evidenceEvents=[
    outageEvent('diagnostic_outage_started',started,{},{
      gateway_neighbor:missing,upstream_reachable:false,upstream_probe_available:false,ping_tests:[],
      external_dns_resolves:false,external_dns_probe_available:false,dns_tests:[]
    }),
    outageEvent('diagnostic_outage_observation',started+4000,{
      stage:'neighbor_returned',observed_at_ms:started+4000,neighbor:neighborReturned
    }),
    outageEvent('diagnostic_outage_recovered',started+8000,{},{}),
    outageEvent('diagnostic_outage_observation',started+14000,{
      stage:'external_dns_reply',observed_at_ms:started+14000,target:'192.0.2.53'
    }),
    outageEvent('diagnostic_outage_observation',started+8000,{
      stage:'external_icmp_reply',observed_at_ms:started+7000,target:'198.51.100.10'
    }),
    outageEvent('diagnostic_outage_observation',started+16000,{
      outage_id:outageId+1,stage:'external_dns_reply',observed_at_ms:started+16000,target:'192.0.2.99'
    })
  ];
  const evidenceStatus=Object.assign({},scopedStatus,{
    checks:{gateway_neighbor:missing},
    diagnostic_outages:{recent_incidents:[{
      id:outageId,started_at_ms:started,ended_at_ms:started+8000,recovered:true,observed_duration_seconds:8,diagnosis:'interface_down'
    }]}
  });
  const evidenceView=await resource.render([null,evidenceStatus,{events:evidenceEvents},{records:[]}]);
  const evidenceTab=evidenceView.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
  walk(evidenceTab,n=>n.tag==='button'&&textOf(n)==='Copy operator report')[0].attrs.click();
  const outageReport=lastTextarea.value;
  const neighborLine=outageReport.indexOf('Gateway neighbor entry observed again');
  const icmpLine=outageReport.indexOf('First external ICMP reply observed');
  const dnsLine=outageReport.indexOf('First external DNS reply observed');
  assert(neighborLine>=0&&neighborLine<icmpLine&&icmpLine<dnsLine,'operator report orders the observations by measurement time');
  assert(outageReport.includes('No neighbor entry · 192.0.2.1 · eth0 · Last-known gateway'));
  assert(outageReport.includes('external DNS not measured')&&!outageReport.includes('external DNS failed'));
  assert(outageReport.includes('10 s after the gateway neighbor entry was observed again')&&!outageReport.includes('192.0.2.99'));
  assert(textOf(evidenceTab).includes('First external DNS reply observed')&&textOf(evidenceTab).includes('Last-known gateway'));

  const selectedWindowValues={
    '1h':{passive:473,active:1011},'12h':{passive:473,active:1011},
    '24h':{passive:473,active:1011},'7d':{passive:473,active:1011},
    all:{passive:473,active:1011},session:{passive:0,active:542}
  };
  for (const key of Object.keys(selectedWindowValues)) {
    const base=await resource.render([null,scopedStatus,{events:[]},{records:[]}]);
    const selector=walk(base,n=>n.tag==='select'&&n.attrs.id==='wanguard-summary-period')[0];
    selector.attrs.change({target:{value:key}});
    const selectedView=await resource.render([null,scopedStatus,{events:[]},{records:[]}]);
    const selectedStatus=selectedView.children.find(tab=>String(tab.attrs['data-tab-title'])==='Status');
    const selectedTable=walk(selectedStatus,n=>n.tag==='table').find(table=>textOf(table).includes('ARP active'));
    const expected=selectedWindowValues[key];
    assert(selectedTable,'window '+key+' renders keepalive comparison');
    const rows=walk(selectedTable,n=>n.tag==='tr').slice(1);
    const passiveRow=rows.find(row=>textOf(row.children[0])==='ARP passive');
    const activeRow=rows.find(row=>textOf(row.children[0])==='ARP active');
    assert.strictEqual(textOf(passiveRow.children[1]),expected.passive?'7 min 53 s':'Unknown','window '+key+' clips older passive history');
    assert.strictEqual(textOf(activeRow.children[1]),key==='session'?'9 min 2 s':'16 min 51 s','window '+key+' scopes active measured time');
    assert.strictEqual(textOf(activeRow.children[3]),'0 s','window '+key+' keeps outage time within its selected data');
    assert.strictEqual(textOf(activeRow.children[4]),'100%','window '+key+' keeps availability within its selected data');
    assert.strictEqual(textOf(activeRow.children[5]),'100%','window '+key+' keeps coverage within its selected data');
    const report=walk(selectedStatus,n=>n.tag==='button'&&textOf(n)==='Copy operator report')[0];
    report.attrs.click();
    if(key==='session') assert(lastTextarea.value.includes('ARP passive: tracked no known time; measured unknown')&&lastTextarea.value.includes('ARP active: tracked 9 min 2 s; measured 9 min 2 s'),'session operator report excludes older passive history');
    else assert(lastTextarea.value.includes('ARP passive: tracked 7 min 53 s; measured 7 min 53 s')&&lastTextarea.value.includes('ARP active: tracked 16 min 51 s; measured 16 min 51 s'),'window '+key+' operator report follows its selected comparison');
  }

  const sessionEvent={time:'1796702520',type:'monitoring_session_started',detail:'session_id=1796702520000-22408-4; started_at_ms=1796702520000'};
  const sessionEventRender=await resource.render([null,liveStatus,{events:[sessionEvent]},{records:[]}]);
  const sessionEventTab=sessionEventRender.children.find(tab=>String(tab.attrs['data-tab-title'])==='Events');
  assert(textOf(sessionEventTab).includes('Previous monitoring history retained.')&&!textOf(sessionEventTab).includes('1796702520000'),'new session event is human-readable without leaking its technical identifier');
  const sessionEventJson=walk(sessionEventTab,n=>n.tag==='button'&&textOf(n)==='Copy JSON')[0];
  sessionEventJson.attrs.click();
  assert.strictEqual(JSON.parse(lastTextarea.value)[0].detail,sessionEvent.detail,'session event JSON retains original technical fields');

  const sessionStatus=Object.assign({},liveStatus,{monitoring_session:{started_at_ms:1796702520000,elapsed_seconds:2},statistics_windows:Object.assign({},liveStatus.statistics_windows,{session:{actual_tracking_seconds:2,known_state_seconds:2,measurement_coverage_percent:100,connectivity_availability_percent:100,confirmed_outages:0,confirmed_downtime_seconds:0,window_fully_available:true}})});
  const sessionStartRender=await resource.render([null,sessionStatus,{events:[]},{records:[]}]);
  const startButton=walk(sessionStartRender,n=>n.tag==='button'&&textOf(n)==='Start new session')[0];
  startButton.attrs.click();
  await Promise.resolve(); await Promise.resolve();
  const afterSessionStart=await resource.render([null,sessionStatus,{events:[]},{records:[]}]);
  const periodAfterStart=walk(afterSessionStart,n=>n.tag==='select'&&n.attrs.id==='wanguard-summary-period')[0];
  assert.strictEqual(periodAfterStart.value,'session','successful Start new session selects Current session for immediate feedback');
  console.log('LuCI settings binding regression passed: distinct widgets, correct UCI sections, independent writes.');
  console.log('LuCI event fixture passed: only expandable events show a disclosure; event detail and copies remain useful.');
})().catch(error => { console.error(error); process.exitCode=1; });
