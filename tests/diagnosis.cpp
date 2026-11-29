#include "diagnosis.hpp"
#include <cassert>

int main() {
	assert(classify_wan(false, false, false, false, false, false, false) == "physical_link_down");
	assert(classify_wan(true, false, false, false, false, false, false) == "interface_down");
	assert(classify_wan(true, true, false, false, false, false, false) == "no_ipv4");
	assert(classify_wan(true, true, true, false, false, false, false) == "no_default_route");
	assert(classify_wan(true, true, true, true, false, false, false) == "gateway_unreachable");
	assert(classify_wan(true, true, true, true, true, false, false) == "upstream_unreachable");
	assert(classify_wan(true, true, true, true, true, true, false) == "dns_failure");
	assert(classify_wan(true, true, true, true, true, true, true) == "healthy");
}
