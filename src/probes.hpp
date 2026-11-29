#pragma once
#include <cstdint>
#include <string>

struct ProbeResult {
	bool available = false;
	bool success = false;
	bool timed_out = false;
	bool truncated = false;
	int error_code = 0;
	int response_code = -1;
	int answer_count = 0;
	long long duration_ms = 0;
};

ProbeResult icmp_probe(const std::string& ipv4, const std::string& device, int timeout_seconds);
ProbeResult dns_probe(const std::string& name, const std::string& server_ipv4,
		      const std::string& device, int timeout_seconds);
