#pragma once

#include <string>

inline std::string classify_wan(bool carrier, bool interface_up, bool has_ipv4,
                                bool has_default_route, bool gateway_reachable,
                                bool upstream_reachable, bool dns_resolves) {
	if (!carrier) return "physical_link_down";
	if (!interface_up) return "interface_down";
	if (!has_ipv4) return "no_ipv4";
	if (!has_default_route) return "no_default_route";
	if (!gateway_reachable) return "gateway_unreachable";
	if (!upstream_reachable) return "upstream_unreachable";
	if (!dns_resolves) return "dns_failure";
	return "healthy";
}
