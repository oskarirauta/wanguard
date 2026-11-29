#include "probes.hpp"
#include <cassert>
#include <cerrno>

int main() {
	auto bad_address=icmp_probe("not-an-ip","lo",1);
	assert(!bad_address.available && !bad_address.success && bad_address.error_code==EINVAL);

	auto bad_server=dns_probe("example.com","not-an-ip","lo",1);
	assert(!bad_server.available && !bad_server.success && bad_server.error_code==EINVAL);

	auto bad_name=dns_probe("bad..name","127.0.0.1","",1);
	assert(!bad_name.available && !bad_name.success && bad_name.error_code==EINVAL);
}
