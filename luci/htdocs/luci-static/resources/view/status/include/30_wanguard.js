'use strict';
'require baseclass';
'require rpc';
'require wanguard.ui as wanguardUI';

var callWanguardStatus = rpc.declare({
	object: 'wanguard',
	method: 'status',
	expect: {}
});

var callWanguardHistory = rpc.declare({
	object: 'wanguard',
	method: 'history',
	expect: {}
});

function formatTime(timestamp) {
	return timestamp ? new Date(Number(timestamp) * 1000).toLocaleString() : null;
}

function formatDuration(seconds) {
	seconds = Math.max(0, Math.floor(Number(seconds) || 0));
	var hours = Math.floor(seconds / 3600);
	var minutes = Math.floor((seconds % 3600) / 60);
	var remainder = seconds % 60;
	var parts = [];
	if (hours)
		parts.push(_('%d h').format(hours));
	if (minutes)
		parts.push(_('%d min').format(minutes));
	if (remainder || !parts.length)
		parts.push(_('%d s').format(remainder));
	return parts.join(' ');
}

function coarseDuration(seconds) {
	var n = Number(seconds);
	if (!Number.isFinite(n))
		return formatDuration(seconds);
	if (n >= 300)
		return formatDuration(Math.floor(n / 60) * 60);
	return formatDuration(n);
}

function formatPercent(value) {
	if (wanguardUI && wanguardUI.percentShort)
		return wanguardUI.percentShort(value);
	if (value === null || value === undefined || value === '')
		return _('Unknown');
	var n = Number(value);
	if (!Number.isFinite(n))
		return _('Unknown');
	if (n < 100 && n >= 99.95)
		return '>99.9%';
	if (n > 0 && n < 0.05)
		return '<0.1%';
	return (n === 100 ? '100' : n.toFixed(1)) + '%';
}

function elapsedSince(latestConnected) {
	if (!latestConnected || !latestConnected.time)
		return null;
	var sinceMs = Number(latestConnected.time) * 1000;
	if (!Number.isFinite(sinceMs) || sinceMs <= 0)
		return null;
	if (wanguardUI && wanguardUI.elapsedSeconds) {
		var seconds = wanguardUI.elapsedSeconds(sinceMs, Date.now());
		if (seconds != null)
			return { seconds: seconds, sinceMs: sinceMs };
	}
	var fallback = Math.floor((Date.now() - sinceMs) / 1000);
	return fallback >= 0 ? { seconds: fallback, sinceMs: sinceMs } : null;
}

function diagnosisLabel(value) {
	var diagnoses = {
		healthy: _('Healthy'),
		gateway_unreachable: _('Gateway unreachable'),
		upstream_unreachable: _('External connectivity unavailable'),
		dns_degraded: _('DNS degraded'),
		interface_down: _('WAN interface down'),
		no_ipv4: _('No WAN IPv4 address'),
		no_default_route: _('No default route'),
		starting: _('Waiting for measurements'),
		inconclusive: _('Insufficient measurement evidence')
	};
	return diagnoses[value] || String(value || _('Unknown')).replace(/_/g, ' ');
}

function latestEvent(events, types) {
	for (var i = events.length - 1; i >= 0; i--) {
		if (types.indexOf(events[i].type) !== -1)
			return events[i];
	}

	return null;
}

function safeCall(call, fallback) {
	return Promise.resolve().then(call).catch(function() {
		return fallback;
	});
}

function monitorTone(status) {
	if (status.paused)
		return 'paused';
	return status.monitor_enabled ? 'running' : 'disabled';
}

function monitorLabel(status) {
	if (status.paused)
		return _('Paused');
	return status.monitor_enabled ? _('Running') : _('Disabled');
}

function diagnosisBadge(status) {
	var state = status.state || 'starting';
	var tone = status.paused || !status.monitor_enabled ? 'unknown' : status.connectivity_lost ? 'offline' : state;
	return wanguardUI.stateBadge(diagnosisLabel(state), tone);
}

function arpPill(status) {
	var arp = status.arp_keepalive || null;
	if (!arp || (!arp.mode && !arp.configured_mode && !arp.state && arp.active == null))
		return null;
	var mode = arp.configured_mode || arp.mode || _('Unknown');
	var active = !!arp.active;
	var state = active ? _('Active') : (arp.state || _('Inactive'));
	return wanguardUI.arpPill(String(mode), String(state), active);
}

return baseclass.extend({
	title: _('WanGuard'),

	load: function() {
		return Promise.all([
			safeCall(callWanguardStatus, null),
			safeCall(callWanguardHistory, { events: [] })
		]);
	},

	render: function(data) {
		var status = data[0];
		var events = data[1] && Array.isArray(data[1].events) ? data[1].events : [];

		if (!status) {
			var table = E('table', { 'class': 'table' });
			table.appendChild(E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, _('Monitor')),
				E('td', { 'class': 'td left' }, _('Daemon unavailable'))
			]));
			return table;
		}

		var latestConnected = latestEvent(events, [ 'connectivity_established', 'connectivity_restored' ]);
		var uptime = status.connectivity_state === 'online' ? elapsedSince(latestConnected) : null;
		var outages = status.diagnostic_outages || {};
		var coverage = status.coverage || {};

		var load = status.traffic_load;
		var availability = coverage.connectivity_availability_percent != null ? formatPercent(coverage.connectivity_availability_percent) : _('Unknown');
		var uptimeValue = uptime ? coarseDuration(uptime.seconds) : _('—');
		var uptimeNote = uptime ? _('since %s').format(formatTime(latestConnected.time)) :
			status.ever_connected ? _('Before retained event history') : _('Awaiting confirmed connection');
		var outageNote = _('Recovered %d · downtime %s').format(outages.recovered_outages || 0, formatDuration(outages.total_observed_downtime_seconds));

		return E('div', { 'class': 'wanguard-ui' }, [
			E('style', {}, wanguardUI.styles()),
			E('div', { 'class': 'wanguard-overview-hero' }, [
				E('div', { 'class': 'wanguard-hero-top' }, [
					wanguardUI.monitorCapsule(monitorLabel(status), monitorTone(status)),
					diagnosisBadge(status)
				]),
				E('div', { 'class': 'wanguard-hero-kpis' }, [
					wanguardUI.kpi(_('Availability'), availability),
					wanguardUI.kpi(_('Uptime'), uptimeValue, uptimeNote),
					wanguardUI.kpi(_('Outages'), String(outages.confirmed_outages || 0), outageNote),
					E('div', { 'class': 'wanguard-kpi' }, [
						E('div', { 'class': 'wanguard-kpi-title' }, _('ARP keepalive')),
						E('div', {}, arpPill(status) || _('Not reported'))
					])
				]),
				(function() {
					var boxes = [];
					if (load && load.download && load.upload) {
						boxes.push(wanguardUI.kpi(_('WAN load'),
							wanguardUI.statusCapsule(wanguardUI.wanLoadLabel(load), wanguardUI.wanLoadTone(load.level))));
						['download', 'upload'].forEach(function(key) {
							var sample = load[key];
							var title = key === 'download' ? _('Download') : _('Upload');
							boxes.push(wanguardUI.kpi(title, wanguardUI.rateText(sample.bps),
								sample.observed_peak_bps ? _('Observed peak: %s').format(wanguardUI.rateText(sample.observed_peak_bps)) : _('Peak not learned yet')));
						});
					}
					var latest = wanguardUI.latestOutageRecord ? wanguardUI.latestOutageRecord(outages, 0, Infinity) : null;
					if (latest) {
						var latestValue = latest.active && outages.active_duration_seconds != null ? formatDuration(outages.active_duration_seconds) :
							latest.incident.observed_duration_seconds != null ? formatDuration(latest.incident.observed_duration_seconds) : _('Recorded');
						var latestNote = _('Started %s').format(new Date(latest.start).toLocaleString()) +
							(latest.active ? ' · ' + _('Ongoing') : (!latest.incident.recovered ? ' · ' + _('Recovery not observed') : ''));
						boxes.push(wanguardUI.kpi(_('Latest outage'), latestValue, latestNote));
					}
					return boxes.length ? E('div', { 'class': 'wanguard-hero-kpis' }, boxes) : null;
				})(),
				outages.active_outage ? E('p', { 'class': 'alert-message' }, _('Active outage: %s so far').format(formatDuration(outages.active_duration_seconds))) : null
			])
		]);
	}
});
