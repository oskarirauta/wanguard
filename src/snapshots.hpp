#pragma once
#include <map>
#include "json.hpp"
#include "diagnosis.hpp"

namespace snapshots {
enum class Phase { healthy, dns, offline };
inline Phase phase(const Diagnosis& d, Phase previous) {
	if (!d.conclusive) return previous;
	if (d.connectivity_lost) return Phase::offline;
	return d.dns_problem ? Phase::dns : Phase::healthy;
}

JSON capture(const std::string& wan, const std::string& device, const Diagnosis& diagnosis,
             const JSON& checks, const std::string& resolver = "/etc/resolv.conf");

class History {
	Phase current = Phase::healthy;
	JSON latest = JSON(std::map<std::string, JSON>{});
public:
	Phase state() const { return current; }
	JSON read() const { return latest; }
	void observe(Phase next, const JSON& sample) {
		if (next == current) return;
		if (next == Phase::healthy) {
			latest["recovery"] = sample;
		} else if (current != Phase::healthy) {
			latest["change"] = sample;
		} else {
			latest = JSON();
			latest["failure"] = sample;
		}
		current = next;
	}
};
}
