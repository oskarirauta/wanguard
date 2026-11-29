#pragma once

#include <string>

struct DiagnosisFacts {
	bool carrier = true;
	bool carrier_known = false;
	bool interface_up = false;
	bool has_ipv4 = false;
	bool has_default_route = false;
	bool gateway_ping = false;
	bool gateway_probe_available = false;
	bool upstream_ping = false;
	bool upstream_probe_available = false;
	bool local_dns = false;
	bool local_dns_available = false;
	bool external_dns = false;
	bool external_dns_available = false;
};

struct Diagnosis {
	std::string code;
	std::string reason;
	bool connectivity_lost = false;
	bool dns_problem = false;
	bool conclusive = true;
};

inline Diagnosis classify_wan(const DiagnosisFacts& f) {
	if (f.carrier_known && !f.carrier) return { "physical_link_down", "The WAN layer-3 device reports no physical carrier.", true, false };
	if (!f.interface_up) return { "interface_down", "netifd reports the configured WAN interface is down.", true, false };
	if (!f.has_ipv4) return { "no_ipv4", "netifd reports no IPv4 address on the WAN interface.", true, false };
	if (!f.has_default_route) return { "no_default_route", "netifd reports no IPv4 default route for the WAN interface.", true, false };
	if (!f.upstream_probe_available && !f.external_dns_available)
		return { "probe_unavailable", "Neither upstream ICMP nor external DNS probes could run; the monitor cannot confirm WAN reachability.", false, false, false };
	if (!f.upstream_ping && f.external_dns_available && !f.external_dns) {
		if(!f.upstream_probe_available)
			return { "upstream_probes_unconfirmed", "External DNS failed, but ICMP probes were unavailable; a complete connectivity outage cannot be confirmed.", false, true };
		if(f.gateway_probe_available && !f.gateway_ping)
			return { "gateway_unreachable", "The gateway, all configured upstream ICMP targets, and all external DNS servers failed to respond.", true, false };
		return { "upstream_unreachable", "All configured upstream ICMP and external DNS probes failed.", true, false };
	}
	if (f.upstream_ping && !f.external_dns_available)
		return { "external_dns_probe_unavailable", "Upstream ICMP works, but direct external DNS probes could not run.", false, false };
	if (!f.upstream_ping && f.upstream_probe_available && !f.external_dns_available)
		return { "icmp_unconfirmed", "All upstream ICMP probes failed, but no external DNS probe was available to confirm a connectivity outage.", false, false, false };
	if (!f.upstream_probe_available && f.external_dns)
		return { "icmp_probe_unavailable", "External DNS works, but upstream ICMP probes could not run.", false, false };
	if (f.external_dns_available && !f.external_dns) return { "external_dns_failure", "Upstream ICMP works, but direct DNS queries to all configured external resolvers failed.", false, true };
	if (f.local_dns_available && !f.local_dns) return { "local_dns_failure", "External DNS works, but the configured local resolver failed to resolve the test name.", false, true };
	if (!f.local_dns_available) return { "local_dns_probe_unavailable", "External DNS works, but the configured local DNS probe could not run.", false, false };
	if (!f.upstream_ping) return { "icmp_filtered", "DNS works, but all configured upstream ICMP probes failed; ICMP filtering is likely.", false, false };
	if (!f.gateway_ping) return { "gateway_icmp_filtered", "Upstream probes and DNS work, but the gateway did not answer ICMP.", false, false };
	return { "healthy", "WAN interface, route, gateway, upstream ICMP, and both DNS paths responded.", false, false };
}
