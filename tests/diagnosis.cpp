#include "diagnosis.hpp"
#include <cassert>

int main() {
	DiagnosisFacts f;
	f.carrier=false; f.carrier_known=true;
	assert(classify_wan(f).code == "physical_link_down");
	f.carrier=true; f.interface_up=false; assert(classify_wan(f).code == "interface_down");
	f.interface_up=true; assert(classify_wan(f).code == "no_ipv4");
	f.has_ipv4=true; assert(classify_wan(f).code == "no_default_route");
	f.has_default_route=true; f.gateway_probe_available=true; f.upstream_probe_available=true; f.external_dns_available=true;
	assert(classify_wan(f).code == "gateway_unreachable");
	f.gateway_probe_available=true; f.gateway_ping=true; assert(classify_wan(f).code == "upstream_unreachable");
	f.upstream_ping=true; assert(classify_wan(f).code == "external_dns_failure");
	assert(classify_wan(f).dns_problem && !classify_wan(f).connectivity_lost);
	f.external_dns=true; f.local_dns_available=true; assert(classify_wan(f).code == "local_dns_failure");
	f.local_dns=true; f.upstream_ping=false; assert(classify_wan(f).code == "icmp_filtered");
	f.upstream_ping=true; f.gateway_ping=false; assert(classify_wan(f).code == "gateway_icmp_filtered");
	f.gateway_ping=true; assert(classify_wan(f).code == "healthy");
	f.upstream_probe_available=false; f.external_dns_available=false;
	assert(classify_wan(f).code == "probe_unavailable" && !classify_wan(f).connectivity_lost);
}
