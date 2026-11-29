#include "neighbor.hpp"
#include <cassert>
#include <cerrno>
#include <linux/neighbour.h>

int main() {
	assert(neighbor_state_name(NUD_NONE)=="NONE");
	assert(neighbor_state_name(NUD_INCOMPLETE)=="INCOMPLETE");
	assert(neighbor_state_name(NUD_REACHABLE)=="REACHABLE");
	assert(neighbor_state_name(NUD_STALE)=="STALE");
	assert(neighbor_state_name(NUD_DELAY)=="DELAY");
	assert(neighbor_state_name(NUD_PROBE)=="PROBE");
	assert(neighbor_state_name(NUD_FAILED)=="FAILED");
	assert(neighbor_state_name(NUD_PERMANENT)=="PERMANENT");
	assert(neighbor_state_name(NUD_NOARP)=="NOARP");
	assert(neighbor_state_name(NUD_REACHABLE|NUD_NOARP)=="REACHABLE");
	auto invalid=query_ipv4_neighbor("not-an-ip","lo");
	assert(!invalid.available && !invalid.found && invalid.error_code==EINVAL);
	auto loopback=query_ipv4_neighbor("127.0.0.1","lo");
	assert(loopback.available && loopback.error_code==0);
	assert(loopback.found==(loopback.state_name!="missing"));
}
