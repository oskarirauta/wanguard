#include "snapshots.hpp"
#include <arpa/inet.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <linux/fib_rules.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <poll.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace {
struct Descriptor {
	int fd;
	~Descriptor() { if (fd >= 0) close(fd); }
};

JSON resolver_state(const std::string& path) {
	JSON result, servers(std::vector<JSON>{});
	char link[512];
	auto length = readlink(path.c_str(), link, sizeof(link));
	if (length > 0) result["symlink"] = std::string(link, length);
	Descriptor file{open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK)};
	struct stat st{};
	char data[4097];
	ssize_t n;
	if (file.fd < 0 || fstat(file.fd, &st) || !S_ISREG(st.st_mode) ||
	    (n = read(file.fd, data, sizeof(data))) < 0) {
		result["available"] = false;
		return result;
	}
	result["available"] = true;
	result["truncated"] = n > 4096;
	std::istringstream input(std::string(data, std::min<ssize_t>(n, 4096)));
	std::string line, key, address;
	while (std::getline(input, line)) {
		std::istringstream row(line);
		if (!(row >> key >> address) || key != "nameserver") continue;
		in6_addr parsed{};
		if (inet_pton(AF_INET, address.c_str(), &parsed) != 1 &&
		    inet_pton(AF_INET6, address.c_str(), &parsed) != 1) continue;
		if (servers.size() == 8) { result["truncated"] = true; break; }
		servers.append(JSON(address));
	}
	result["nameservers"] = servers;
	return result;
}

// Both IPv4 dump formats have a fixed header followed by aligned attributes.
void add_entry(JSON& rows, const nlmsghdr* h, bool rules) {
	static_assert(sizeof(rtmsg) == sizeof(fib_rule_hdr));
	if (h->nlmsg_len < NLMSG_LENGTH(sizeof(rtmsg))) return;
	JSON item;
	if (rules) {
		const auto* rule = static_cast<const fib_rule_hdr*>(NLMSG_DATA(h));
		item["table"] = int(rule->table);
		item["action"] = int(rule->action);
		item["flags"] = rule->flags;
		item["src_len"] = int(rule->src_len);
		item["dst_len"] = int(rule->dst_len);
	} else {
		const auto* route = static_cast<const rtmsg*>(NLMSG_DATA(h));
		if (route->rtm_dst_len) return;
		item["table"] = int(route->rtm_table);
		item["type"] = int(route->rtm_type);
	}
	int len = NLMSG_PAYLOAD(h, sizeof(rtmsg));
	auto* attr = reinterpret_cast<const rtattr*>(static_cast<const char*>(NLMSG_DATA(h)) + NLMSG_ALIGN(sizeof(rtmsg)));
	for (; RTA_OK(attr, len); attr = RTA_NEXT(attr, len)) {
		if (RTA_PAYLOAD(attr) != 4) continue;
		uint32_t value;
		memcpy(&value, RTA_DATA(attr), sizeof(value));
		const int type = attr->rta_type;
		char ip[INET_ADDRSTRLEN];
		if (rules) {
			switch (type) {
			case FRA_TABLE: item["table"] = value; break;
			case FRA_PRIORITY: item["priority"] = value; break;
			case FRA_FWMARK: item["mark"] = value; break;
			case FRA_FWMASK: item["mask"] = value; break;
			case FRA_SUPPRESS_PREFIXLEN: item["suppress_prefixlen"] = value; break;
			case FRA_SRC: case FRA_DST:
				item[type == FRA_SRC ? "src" : "dst"] = inet_ntop(AF_INET, &value, ip, sizeof(ip));
				break;
			}
		} else {
			switch (type) {
			case RTA_TABLE: item["table"] = value; break;
			case RTA_PRIORITY: item["metric"] = value; break;
			case RTA_OIF: item["ifindex"] = value; break;
			case RTA_GATEWAY: item["gateway"] = inet_ntop(AF_INET, &value, ip, sizeof(ip)); break;
			}
		}
	}
	rows.append(item);
}

JSON routing(bool rules) {
	JSON result, rows(std::vector<JSON>{});
	result["complete"] = false;
	Descriptor socket_fd{socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE)};
	int fd = socket_fd.fd;
	if (fd < 0) return result;
	struct { nlmsghdr h; rtmsg body; } request{};
	request.h.nlmsg_len = NLMSG_LENGTH(sizeof(rtmsg));
	request.h.nlmsg_type = rules ? RTM_GETRULE : RTM_GETROUTE;
	request.h.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
	request.h.nlmsg_seq = 1;
	request.body.rtm_family = AF_INET;
	sockaddr_nl kernel{};
	kernel.nl_family = AF_NETLINK;
	if (sendto(fd, &request, request.h.nlmsg_len, 0, reinterpret_cast<sockaddr*>(&kernel), sizeof(kernel)) < 0)
		return result;
	using namespace std::chrono;
	const auto deadline = steady_clock::now() + milliseconds(50);
	bool done = false;
	for (int batch = 0; !done && batch < 32; ++batch) {
		auto left = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
		pollfd pfd{fd, POLLIN, 0};
		if (left <= 0 || poll(&pfd, 1, left) <= 0) break;
		alignas(nlmsghdr) char buf[32768];
		sockaddr_nl from{};
		socklen_t size = sizeof(from);
		int n = recvfrom(fd, buf, sizeof(buf), MSG_TRUNC, reinterpret_cast<sockaddr*>(&from), &size);
		if (n <= 0 || n > int(sizeof(buf)) || from.nl_pid != 0) break;
		for (auto* h = reinterpret_cast<nlmsghdr*>(buf); NLMSG_OK(h,n); h = NLMSG_NEXT(h,n)) {
			if (h->nlmsg_seq != 1 || h->nlmsg_flags & NLM_F_DUMP_INTR || h->nlmsg_type == NLMSG_ERROR)
				return result;
			if (h->nlmsg_type == NLMSG_DONE) {
				int status = 0;
				if (h->nlmsg_len >= NLMSG_LENGTH(sizeof(status))) memcpy(&status, NLMSG_DATA(h), sizeof(status));
				done = status == 0;
				break;
			}
			if (h->nlmsg_type == (rules ? RTM_NEWRULE : RTM_NEWROUTE)) add_entry(rows,h,rules);
			if (rows.size() >= 32) { result["entries"] = rows; return result; }
		}
	}
	result["complete"] = done;
	result["entries"] = rows;
	return result;
}
}

JSON snapshots::capture(const std::string& wan, const std::string& device, const Diagnosis& diagnosis,
                        const JSON& checks, const std::string& resolver) {
	using namespace std::chrono;
	JSON result;
	result["at_ms"] = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
	result["interface"] = wan;
	result["diagnosis"] = diagnosis.code;
	result["resolver"] = resolver_state(resolver);
	for (auto key : {"interface_up","l3_device","physical_carrier_known","physical_carrier",
	                 "gateway","gateway_neighbor","has_default_route","gateway_reachable",
	                 "upstream_reachable","local_dns_resolves","external_dns_resolves"})
		if (checks.contains(key)) result[key] = checks[key];
	for (auto key : {"ipv4_addresses","netifd_routes","ping_tests","dns_tests"}) {
		if (!checks.contains(key)) continue;
		const auto& values = checks[key];
		JSON list(std::vector<JSON>{});
		for (size_t i = 0; i < values.size() && i < 16; ++i) list.append(values[i]);
		result[key] = list;
		if (values.size() > 16) result["checks_truncated"] = true;
	}
	auto number = [](const std::string& path, JSON& target, const char* key) {
		unsigned long long value;
		if (std::ifstream(path) >> value) target[key] = value;
	};
	for (auto key : {"nf_conntrack_count","nf_conntrack_max"})
		number(std::string("/proc/sys/net/netfilter/") + key, result, key);
	if (auto index = if_nametoindex(device.c_str())) {
		result["ifindex"] = index;
		auto base = "/sys/class/net/" + device + "/";
		for (auto key : {"rx_errors","tx_errors","rx_dropped","tx_dropped","rx_crc_errors","tx_carrier_errors","rx_bytes","tx_bytes"})
			number(base + "statistics/" + key, result, key);
		number(base + "carrier_changes", result, "carrier_changes");
	}
	result["ipv4_rules"] = routing(true);
	result["ipv4_default_routes"] = routing(false);
	return result;
}
