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
	f.interface_up=true; f.has_ipv4=true; f.route_information_available=true; f.has_default_route=true;
	f.gateway_configured=true; f.gateway_probe_available=true; f.gateway_ping=true;
	f.upstream_probe_available=true; f.upstream_probe_set_complete=true; f.upstream_ping=true;
	f.local_dns_available=true; f.local_dns=true;
	f.external_dns_available=true; f.external_dns_set_complete=true; f.external_dns=true;
	return f;
}

int main() {
	DiagnosisFacts no_probe=healthy_base();
	no_probe.upstream_probe_available=false; no_probe.upstream_ping=false;
	no_probe.external_dns_available=false; no_probe.external_dns=false;
	no_probe.external_dns_set_complete=false;
	no_probe.gateway_probe_available=false; no_probe.gateway_ping=false;
	DiagnosisFacts gateway_only=healthy_base();
	 gateway_only.upstream_probe_available=false; gateway_only.upstream_ping=false;
	 gateway_only.external_dns_available=false; gateway_only.external_dns=false;
	gateway_only.external_dns_set_complete=false;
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
	DiagnosisFacts upstream_incomplete=upstream_fail; upstream_incomplete.upstream_probe_set_complete=false;
	DiagnosisFacts dns_incomplete=upstream_fail; dns_incomplete.upstream_probe_set_complete=true; dns_incomplete.external_dns_set_complete=false;
	DiagnosisFacts partial_dns=healthy_base(); partial_dns.external_dns_set_complete=false; partial_dns.external_dns=false;
	DiagnosisFacts partial_upstream_working=healthy_base(); partial_upstream_working.upstream_probe_set_complete=false;

	std::vector<Scenario> scenarios={
		{ "physical carrier down", []{ auto f=healthy_base(); f.carrier_known=true; f.carrier=false; return f; }(), "physical_link_down", true, false, "confirmed" },
		{ "netifd interface down", []{ auto f=healthy_base(); f.interface_up=false; return f; }(), "interface_down", true, false, "confirmed" },
		{ "no IPv4 address", []{ auto f=healthy_base(); f.has_ipv4=false; return f; }(), "no_ipv4", true, false, "confirmed" },
		{ "no default route", []{ auto f=healthy_base(); f.has_default_route=false; return f; }(), "no_default_route", true, false, "confirmed" },
		{ "route list unavailable", []{ auto f=healthy_base(); f.route_information_available=false; return f; }(), "route_information_unavailable", false, false, "inconclusive" },
		{ "all probes unavailable", no_probe, "probe_unavailable", false, false, "inconclusive" },
		{ "gateway responds but internet probes unavailable", gateway_only, "gateway_only_reachable", false, false, "inconclusive" },
		{ "gateway fails while internet probes unavailable", gateway_only_failed, "gateway_unreachable_unconfirmed", false, false, "inconclusive" },
		{ "external DNS unavailable while ICMP succeeds", up_icmp_only, "external_dns_probe_unavailable", false, false, "partial" },
		{ "ICMP unavailable while DNS succeeds", dns_only, "icmp_probe_unavailable", false, false, "partial" },
		{ "ICMP and external DNS fail, gateway not measured", upstream_fail, "upstream_unreachable", true, false, "confirmed" },
		{ "ICMP and external DNS fail, gateway responds", [&]{ auto f=upstream_fail; f.gateway_ping=true; f.gateway_probe_available=true; return f; }(), "upstream_unreachable", true, false, "confirmed" },
		{ "ICMP and external DNS fail, measured gateway fails", gateway_fail, "gateway_unreachable", true, false, "confirmed" },
		{ "one ICMP target unavailable, all other probes fail", upstream_incomplete, "connectivity_unconfirmed", false, false, "inconclusive" },
		{ "one external DNS target unavailable, all other probes fail", dns_incomplete, "connectivity_unconfirmed", false, false, "inconclusive" },
		{ "DNS fails but ICMP is unavailable", all_fail_no_icmp, "connectivity_unconfirmed", false, false, "inconclusive" },
		{ "ICMP fails but DNS probe is unavailable", icmp_unconfirmed, "icmp_unconfirmed", false, false, "inconclusive" },
		{ "DNS fails while ICMP works", []{ auto f=healthy_base(); f.external_dns=false; return f; }(), "external_dns_failure", false, true, "confirmed" },
		{ "DNS probe set incomplete while ICMP works", partial_dns, "external_dns_incomplete", false, false, "partial" },
		{ "one upstream fails, another is unavailable, and DNS fails", []{ auto f=healthy_base(); f.upstream_ping=false; f.upstream_probe_set_complete=false; f.external_dns=false; return f; }(), "connectivity_unconfirmed", false, false, "inconclusive" },
		{ "one upstream fails, another is unavailable, and DNS is unavailable", []{ auto f=healthy_base(); f.upstream_ping=false; f.upstream_probe_set_complete=false; f.external_dns=false; f.external_dns_available=false; return f; }(), "connectivity_unconfirmed", false, false, "inconclusive" },
		{ "one upstream target unavailable while another and DNS work", partial_upstream_working, "upstream_icmp_partial", false, false, "partial" },
		{ "local DNS fails while external DNS works", local_dns_fail, "local_dns_failure", false, true, "confirmed" },
		{ "local DNS test unavailable", local_dns_unavailable, "local_dns_probe_unavailable", false, false, "partial" },
		{ "upstream ICMP unanswered while DNS works", icmp_blocked, "upstream_icmp_unresponsive", false, false, "confirmed" },
		{ "gateway ICMP unanswered while upstream works", gateway_icmp_blocked, "gateway_icmp_unresponsive", false, false, "confirmed" },
		{ "point-to-point route without a gateway", no_gateway, "upstream_unreachable", true, false, "confirmed" },
		{ "one ICMP timeout under load while upstream ICMP and DNS work", []{
			auto f=healthy_base(); f.icmp_timeouts=1; return f;
		}(), "icmp_packet_loss", false, false, "confirmed" },
		{ "gateway timeout under load while upstream ICMP and DNS work", []{
			auto f=healthy_base(); f.gateway_ping=false; f.icmp_timeouts=1; return f;
		}(), "icmp_packet_loss", false, false, "confirmed" },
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
	assert(is_ipv4_default_route("0.0.0.0","0"));
	assert(is_ipv4_default_route("0.0.0.0","0.0.0.0"));
	assert(!is_ipv4_default_route("46.149.100.0","24"));
	ProbeOutageConfirmation confirmation;
	Diagnosis failed_probe{"gateway_unreachable","All remote probes timed out.",true,false};
	Diagnosis healthy{"healthy","External probes responded.",false,false};
	Diagnosis link_down{"physical_link_down","No carrier.",true,false};
	auto candidate=confirmation.observe(failed_probe);
	assert(!candidate.conclusive && !candidate.connectivity_lost && candidate.code=="connectivity_probe_suspected");
	assert(!confirmation.observe(healthy).connectivity_lost);
	assert(!confirmation.observe(failed_probe).conclusive);
	assert(confirmation.observe(failed_probe).connectivity_lost);
	confirmation.reset();
	assert(confirmation.observe(link_down).connectivity_lost);
	assert(!confirmation.observe(failed_probe).conclusive);
	Diagnosis unavailable{"ubus_unavailable","No status.",false,false,false};
	assert(!confirmation.observe(unavailable).conclusive);
	assert(!confirmation.observe(failed_probe).conclusive);

}
