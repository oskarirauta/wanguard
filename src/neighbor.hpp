#pragma once

#include <string>

struct NeighborResult {
	bool available = false;
	bool found = false;
	unsigned short state = 0;
	std::string state_name = "unknown";
	std::string mac;
	int error_code = 0;
};

std::string neighbor_state_name(unsigned short state);
NeighborResult query_ipv4_neighbor(const std::string& address, const std::string& device, int timeout_ms = 500);
