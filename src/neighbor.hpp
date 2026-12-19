#pragma once

#include <string>
#include <vector>

struct GatewayNeighborTarget {
	std::string address, device;
	bool valid() const;
	bool operator==(const GatewayNeighborTarget&) const = default;
};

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

class NeighborUpdates {
public:
	NeighborUpdates();
	~NeighborUpdates();
	NeighborUpdates(const NeighborUpdates&) = delete;
	NeighborUpdates& operator=(const NeighborUpdates&) = delete;
	std::vector<NeighborResult> read(const GatewayNeighborTarget& target);
private:
	int fd = -1;
};
