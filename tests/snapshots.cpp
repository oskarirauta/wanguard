#include "snapshots.hpp"
#include <cassert>
#include <fstream>
#include <unistd.h>

int main() {
	using namespace snapshots;
	History history;
	Diagnosis down{"interface_down", "", true};
	Diagnosis dns{"local_dns_failure", "", false, true};
	Diagnosis unknown{"ubus_unavailable", "", false, false, false};
	Diagnosis up{"healthy", ""};
	char path[] = "objs/resolver-XXXXXX";
	int fd = mkstemp(path);
	assert(fd >= 0);
	close(fd);
	std::ofstream(path) << "# private comment\nnameserver 127.0.0.1\nsearch private.example\n"
		"nameserver ::1\nnameserver invalid\n";
	JSON checks;
	checks["l3_device"] = "lo";
	checks["netifd_routes"] = JSON(std::vector<JSON>(18, JSON("route")));
	auto before = capture("test", "lo", down, checks, path);
	unlink(path);
	assert(before["resolver"]["nameservers"].size() == 2);
	assert(before.dump_minified().find("private") == std::string::npos);
	assert(before["netifd_routes"].size() == 16 && before["checks_truncated"].to_bool());
	assert(before.contains("ifindex"));
	assert(before["ipv4_rules"].contains("complete"));
	if (before["ipv4_rules"]["complete"].to_bool()) assert(before["ipv4_rules"]["entries"].type() == JSON::ARRAY);
	auto after = capture("test", "", up, checks, path);
	assert(!after["resolver"]["available"].to_bool());
	history.observe(phase(down, history.state()), before);
	history.observe(phase(unknown, history.state()), after);
	history.observe(phase(down, history.state()), after);
	assert(history.read()["failure"]["diagnosis"].to_string() == down.code);
	history.observe(phase(up, history.state()), after);
	assert(history.read()["recovery"]["diagnosis"].to_string() == up.code);
	history.observe(phase(dns, history.state()), capture("test", "", dns, checks, path));
	assert(!history.read().contains("recovery"));
	assert(history.read()["failure"]["diagnosis"].to_string() == dns.code);
	history.observe(phase(down, history.state()), before);
	assert(history.read()["failure"]["diagnosis"].to_string() == dns.code);
	assert(history.read()["change"]["diagnosis"].to_string() == down.code);
}
