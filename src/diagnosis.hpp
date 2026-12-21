#pragma once

#include <string>

struct DiagnosisFacts {
	bool carrier = true;
	bool carrier_known = false;
	bool interface_up = false;
	bool has_ipv4 = false;
	bool route_information_available = false;
	bool has_default_route = false;
	bool gateway_configured = false;
	bool gateway_ping = false;
	bool gateway_probe_available = false;
	bool upstream_ping = false;
	bool upstream_probe_available = false;
	bool upstream_probe_set_complete = false;
	int icmp_timeouts = 0;
	bool local_dns = false;
	bool local_dns_available = false;
	bool external_dns = false;
	bool external_dns_available = false;
	bool external_dns_set_complete = false;
};

inline bool is_ipv4_default_route(const std::string& target,const std::string& mask) {
	return target=="0.0.0.0" && (mask.empty() || mask=="0" || mask=="0.0.0.0");
}

struct Diagnosis {
	std::string code;
	std::string reason;
	bool connectivity_lost = false;
	bool dns_problem = false;
	bool conclusive = true;
	std::string confidence = "confirmed";
};

/* Sequential timeouts in one probe round share a network path. A second
 * round supplies independent timing evidence before counting an outage. */
class ProbeOutageConfirmation {
public:
	Diagnosis observe(const Diagnosis& sample) {
		const bool probe_failure = sample.conclusive && sample.connectivity_lost &&
			(sample.code=="gateway_unreachable" || sample.code=="upstream_unreachable");
		const bool needs_confirmation = probe_failure && !previous_probe_failure;
		previous_probe_failure=probe_failure;
		if(needs_confirmation)
			return { "connectivity_probe_suspected", sample.reason+" A fresh probe round is required to confirm a connectivity outage.",
				false, false, false, "inconclusive" };
		return sample;
	}

	void reset() { previous_probe_failure=false; }

private:
	bool previous_probe_failure=false;
};

inline Diagnosis classify_wan(const DiagnosisFacts& f) {
	if (f.carrier_known && !f.carrier)
		return { "physical_link_down", "The WAN layer-3 device reports no physical carrier.", true, false };
	if (!f.interface_up)
		return { "interface_down", "netifd reports the configured WAN interface is down.", true, false };
	if (!f.has_ipv4)
		return { "no_ipv4", "netifd reports no IPv4 address on the WAN interface.", true, false };
	if (!f.route_information_available)
		return { "route_information_unavailable", "netifd did not provide a usable IPv4 route list; the monitor cannot confirm whether a default route exists.", false, false, false, "inconclusive" };
	if (!f.has_default_route)
		return { "no_default_route", "netifd reports no IPv4 default route for the WAN interface.", true, false };

	if (!f.upstream_probe_available && !f.external_dns_available) {
		if (f.gateway_configured && f.gateway_probe_available) {
			if (f.gateway_ping)
				return { "gateway_only_reachable", "The gateway answered, but no upstream ICMP or external DNS probe was available to verify internet reachability.", false, false, false, "inconclusive" };
			return { "gateway_unreachable_unconfirmed", "The configured gateway did not answer ICMP, but upstream and DNS probes were unavailable; a complete connectivity outage cannot be confirmed.", false, false, false, "inconclusive" };
		}
		return { "probe_unavailable", "Neither upstream ICMP nor external DNS probes could run; the monitor cannot confirm WAN reachability.", false, false, false, "inconclusive" };
	}

	if (f.external_dns_available && !f.external_dns) {
		if (f.upstream_ping) {
			if(!f.external_dns_set_complete)
				return { "external_dns_incomplete", "Upstream ICMP works, but at least one configured external DNS server failed while another DNS probe was unavailable.", false, false, true, "partial" };
			return { "external_dns_failure", "Upstream ICMP works, but direct DNS queries to all configured external resolvers failed.", false, true };
		}
		if (f.upstream_probe_available && !f.upstream_ping) {
			if(!f.upstream_probe_set_complete || !f.external_dns_set_complete)
				return { "connectivity_unconfirmed", "Available upstream ICMP and DNS probes failed, but at least one configured probe was unavailable; a complete connectivity outage cannot be confirmed.", false, false, false, "inconclusive" };
			if (f.gateway_configured && f.gateway_probe_available && !f.gateway_ping)
				return { "gateway_unreachable", "The gateway, all configured upstream ICMP targets, and all external DNS servers failed to respond.", true, false };
			return { "upstream_unreachable", "All configured upstream ICMP targets and external DNS servers failed to respond.", true, false };
		}
		return { "connectivity_unconfirmed", "All configured external DNS servers failed, but upstream ICMP was unavailable; a complete connectivity outage cannot be confirmed.", false, false, false, "inconclusive" };
	}

	if (f.external_dns && f.local_dns_available && !f.local_dns)
		return { "local_dns_failure", "External DNS works, but the configured local resolver failed to resolve the test name.", false, true };
	if (f.external_dns && !f.local_dns_available)
		return { "local_dns_probe_unavailable", "External DNS works, but the configured local DNS probe could not run.", false, false, true, "partial" };
	if (f.external_dns && !f.external_dns_set_complete)
		return { "external_dns_partial", "At least one external DNS server worked, but another configured resolver probe was unavailable.", false, false, true, "partial" };
	if (f.upstream_ping && !f.external_dns_available)
		return { "external_dns_probe_unavailable", "Upstream ICMP works, but direct external DNS probes could not run.", false, false, true, "partial" };
	if (!f.upstream_ping && f.upstream_probe_available && !f.external_dns_available && !f.upstream_probe_set_complete)
		return { "connectivity_unconfirmed", "Available upstream ICMP probes failed while another configured target and external DNS probes were unavailable; a complete connectivity outage cannot be confirmed.", false, false, false, "inconclusive" };
	if (!f.upstream_ping && f.upstream_probe_available && !f.external_dns_available)
		return { "icmp_unconfirmed", "All upstream ICMP targets failed, but external DNS probes were unavailable to confirm an internet outage.", false, false, false, "inconclusive" };
	if (!f.upstream_probe_available && f.external_dns)
		return { "icmp_probe_unavailable", "External DNS works, but upstream ICMP probes could not run.", false, false, true, "partial" };
	if (f.external_dns && f.upstream_probe_available && !f.upstream_probe_set_complete)
		return { "upstream_icmp_partial", "External DNS works, but at least one configured upstream ICMP probe was unavailable.", false, false, true, "partial" };
	if (f.external_dns && f.upstream_probe_available && !f.upstream_ping)
		return { "upstream_icmp_unresponsive", "DNS works, but none of the configured upstream ICMP targets answered. Filtering, loss, or target-specific behavior may explain the result.", false, false };
	if (f.external_dns && f.upstream_ping && !f.upstream_probe_set_complete)
		return { "upstream_icmp_partial", "An upstream ICMP target answered, but at least one other configured target probe was unavailable.", false, false, true, "partial" };
	if (f.external_dns && f.upstream_ping && f.icmp_timeouts>0)
		return { "icmp_packet_loss", "Some ICMP probes timed out while external ICMP and DNS still worked. The cause of the missing replies is unknown.", false, false };
	if (f.external_dns && f.gateway_configured && f.gateway_probe_available && !f.gateway_ping)
		return { "gateway_icmp_unresponsive", "Upstream probes and DNS work, but the gateway did not answer ICMP. This alone does not establish a gateway fault.", false, false };
	if (f.external_dns)
		return { "healthy", "WAN interface, route, upstream reachability, and DNS responded.", false, false };
	return { "probe_unavailable", "The available probe results were insufficient to classify WAN reachability.", false, false, false, "inconclusive" };
}
