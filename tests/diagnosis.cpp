#include "diagnosis.hpp"
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

struct Scenario {
	const char* name;
	DiagnosisFacts facts;
	const char* code;
	bool lost;
	bool dns;
	const char* confidence;
};

static DiagnosisFacts healthy_base() {
	DiagnosisFacts f;
	f.interface_up=true; f.has_ipv4=true; f.has_default_route=true;
	f.gateway_configured=true; f.gateway_probe_available=true; f.gateway_ping=true;
	f.upstream_probe_available=true; f.upstream_ping=true;
	f.local_dns_available=true; f.local_dns=true;
	f.external_dns_available=true; f.external_dns=true;
	return f;
}

int main() {
	DiagnosisFacts no_probe=healthy_base();
	no_probe.upstream_probe_available=false; no_probe.upstream_ping=false;
	no_probe.external_dns_available=false; no_probe.external_dns=false;
	no_probe.gateway_probe_available=false; no_probe.gateway_ping=false;
	DiagnosisFacts gateway_only=healthy_base();
	 gateway_only.upstream_probe_available=false; gateway_only.upstream_ping=false;
	 gateway_only.external_dns_available=false; gateway_only.external_dns=false;
	DiagnosisFacts gateway_only_failed=gateway_only; gateway_only_failed.gateway_ping=false;
	DiagnosisFacts icmp_unconfirmed=healthy_base();
	icmp_unconfirmed.upstream_ping=false; icmp_unconfirmed.external_dns_available=false; icmp_unconfirmed.external_dns=false;
	DiagnosisFacts up_icmp_only=healthy_base();
	up_icmp_only.external_dns_available=false; up_icmp_only.external_dns=false;
	DiagnosisFacts dns_only=healthy_base();
	dns_only.upstream_probe_available=false; dns_only.upstream_ping=false;
	DiagnosisFacts upstream_fail=healthy_base();
	upstream_fail.upstream_ping=false; upstream_fail.gateway_probe_available=false; upstream_fail.external_dns=false;
	DiagnosisFacts gateway_fail=upstream_fail;
	gateway_fail.gateway_probe_available=true; gateway_fail.gateway_ping=false;
	DiagnosisFacts all_fail_no_icmp=healthy_base();
	all_fail_no_icmp.upstream_probe_available=false; all_fail_no_icmp.upstream_ping=false;
	all_fail_no_icmp.external_dns=false;
	DiagnosisFacts no_gateway=upstream_fail;
	no_gateway.gateway_configured=false;
	DiagnosisFacts local_dns_fail=healthy_base(); local_dns_fail.local_dns=false;
	DiagnosisFacts icmp_blocked=healthy_base(); icmp_blocked.upstream_ping=false;
	DiagnosisFacts gateway_icmp_blocked=healthy_base(); gateway_icmp_blocked.gateway_ping=false;
	DiagnosisFacts local_dns_unavailable=healthy_base(); local_dns_unavailable.local_dns_available=false;

	std::vector<Scenario> scenarios={
		{ "physical carrier down", []{ auto f=healthy_base(); f.carrier_known=true; f.carrier=false; return f; }(), "physical_link_down", true, false, "confirmed" },
		{ "netifd interface down", []{ auto f=healthy_base(); f.interface_up=false; return f; }(), "interface_down", true, false, "confirmed" },
		{ "no IPv4 address", []{ auto f=healthy_base(); f.has_ipv4=false; return f; }(), "no_ipv4", true, false, "confirmed" },
		{ "no default route", []{ auto f=healthy_base(); f.has_default_route=false; return f; }(), "no_default_route", true, false, "confirmed" },
		{ "all probes unavailable", no_probe, "probe_unavailable", false, false, "inconclusive" },
		{ "gateway responds but internet probes unavailable", gateway_only, "gateway_only_reachable", false, false, "inconclusive" },
		{ "gateway fails while internet probes unavailable", gateway_only_failed, "gateway_unreachable_unconfirmed", false, false, "inconclusive" },
		{ "external DNS unavailable while ICMP succeeds", up_icmp_only, "external_dns_probe_unavailable", false, false, "partial" },
		{ "ICMP unavailable while DNS succeeds", dns_only, "icmp_probe_unavailable", false, false, "partial" },
		{ "ICMP and external DNS fail, gateway not measured", upstream_fail, "upstream_unreachable", true, false, "confirmed" },
		{ "ICMP and external DNS fail, gateway responds", [&]{ auto f=upstream_fail; f.gateway_ping=true; f.gateway_probe_available=true; return f; }(), "upstream_unreachable", true, false, "confirmed" },
		{ "ICMP and external DNS fail, measured gateway fails", gateway_fail, "gateway_unreachable", true, false, "confirmed" },
		{ "DNS fails but ICMP is unavailable", all_fail_no_icmp, "connectivity_unconfirmed", false, false, "inconclusive" },
		{ "ICMP fails but DNS probe is unavailable", icmp_unconfirmed, "icmp_unconfirmed", false, false, "inconclusive" },
		{ "DNS fails while ICMP works", []{ auto f=healthy_base(); f.external_dns=false; return f; }(), "external_dns_failure", false, true, "confirmed" },
		{ "local DNS fails while external DNS works", local_dns_fail, "local_dns_failure", false, true, "confirmed" },
		{ "local DNS test unavailable", local_dns_unavailable, "local_dns_probe_unavailable", false, false, "partial" },
		{ "upstream ICMP unanswered while DNS works", icmp_blocked, "upstream_icmp_unresponsive", false, false, "confirmed" },
		{ "gateway ICMP unanswered while upstream works", gateway_icmp_blocked, "gateway_icmp_unresponsive", false, false, "confirmed" },
		{ "point-to-point route without a gateway", no_gateway, "upstream_unreachable", true, false, "confirmed" },
		{ "healthy", healthy_base(), "healthy", false, false, "confirmed" }
	};

	for(const auto& scenario:scenarios) {
		auto result=classify_wan(scenario.facts);
		if(result.code!=scenario.code) std::cerr << scenario.name << ": expected " << scenario.code << ", got " << result.code << '\n';
		assert(result.code==scenario.code && scenario.name);
		assert(result.connectivity_lost==scenario.lost);
		assert(result.dns_problem==scenario.dns);
		assert(result.confidence==scenario.confidence);
		assert(result.conclusive==(result.confidence!="inconclusive"));
	}
}
