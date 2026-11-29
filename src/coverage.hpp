#pragma once

#include <array>
#include <chrono>
#include <cstddef>

enum class CoverageState : size_t {
	soft_start,
	configuration_disabled,
	planned_pause,
	available,
	dns_degraded,
	confirmed_downtime,
	unknown,
	count
};

inline const char* coverage_state_name(CoverageState state) {
	switch(state) {
		case CoverageState::soft_start: return "soft_start";
		case CoverageState::configuration_disabled: return "configuration_disabled";
		case CoverageState::planned_pause: return "planned_pause";
		case CoverageState::available: return "available";
		case CoverageState::dns_degraded: return "dns_degraded";
		case CoverageState::confirmed_downtime: return "confirmed_downtime";
		default: return "unknown";
	}
}

class CoverageTracker {
public:
	using Clock = std::chrono::steady_clock;

	void begin(CoverageState state,Clock::time_point now) {
		current=state; entered=now; initialized=true;
	}

	void transition(CoverageState state,Clock::time_point now) {
		if(!initialized) { begin(state,now); return; }
		if(state==current) return;
		totals_ms[static_cast<size_t>(current)]+=std::chrono::duration_cast<std::chrono::milliseconds>(now-entered).count();
		current=state; entered=now;
	}

	CoverageState state() const { return current; }

	double seconds(CoverageState state,Clock::time_point now) const {
		double elapsed=totals_ms[static_cast<size_t>(state)];
		if(initialized && state==current)
			elapsed+=std::chrono::duration_cast<std::chrono::milliseconds>(now-entered).count();
		return elapsed/1000.0;
	}

private:
	std::array<double,static_cast<size_t>(CoverageState::count)> totals_ms{};
	CoverageState current=CoverageState::unknown;
	Clock::time_point entered{};
	bool initialized=false;
};
