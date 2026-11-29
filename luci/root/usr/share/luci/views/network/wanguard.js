"use strict";
"require view";
"require rpc";
"require form";
"require uci";
"require poll";

var callStatus = rpc.declare({ object: 'wanguard', method: 'status', expect: {} });
var callHistory = rpc.declare({ object: 'wanguard', method: 'history', expect: {} });

return view.extend({
	load: function() { return Promise.all([uci.load('wanguard'), callStatus(), callHistory()]); },
	render: function(data) {
		var m = new form.Map('wanguard', _('WAN connection monitor'));
		var s = m.section(form.TypedSection, 'monitor', _('Monitoring'));
		s.anonymous = true;
		[['enabled',_('Enabled'),'flag'],['interface',_('Logical WAN interface'),'string'],['interval',_('Check interval (seconds)'),'uinteger'],['failure_threshold',_('Failures to confirm outage'),'uinteger'],['recovery_threshold',_('Successes to confirm recovery'),'uinteger'],['timeout',_('Probe timeout (seconds)'),'uinteger'],['ping_targets',_('Independent ping targets'),'string'],['dns_name',_('DNS test name'),'string']].forEach(function(x) { var o=s.option(x[2],x[0],x[1]); if (x[2] === 'uinteger') o.datatype='range(2,3600)'; });
		var r=m.section(form.TypedSection,'recovery',_('Recovery policy')); r.anonymous=true;
		var a=r.option(form.ListValue,'action',_('Action')); a.value('none',_('Monitor only')); a.value('ifdown_ifup',_('Restart WAN interface')); a.value('reboot',_('Reboot router'));
		[['minimum_outage',_('Minimum outage before action')],['max_attempts',_('Maximum attempts per process session')],['cooldown',_('Cooldown between actions')]].forEach(function(x){var o=r.option(form.Value,x[0],x[1]);o.datatype='uinteger';});
		var al=m.section(form.TypedSection,'alert',_('Local alert')); al.anonymous=true; al.option(form.Flag,'pcspeaker',_('Use PC speaker when WAN outage is confirmed'));
		var box=E('div',{'class':'cbi-section'},[E('h3',{},_('Current status')),E('pre',{},JSON.stringify(data[1],null,2)),E('h3',{},_('Recent events')),E('pre',{},JSON.stringify(data[2].events||[],null,2))]);
		poll.add(function(){return Promise.all([callStatus(),callHistory()]).then(function(v){box.children[1].textContent=JSON.stringify(v[0],null,2);box.children[3].textContent=JSON.stringify(v[1].events||[],null,2);});});
		return Promise.all([m.render(),box]).then(function(v){return E('div',{},[v[0],v[1]]);});
	}
});
