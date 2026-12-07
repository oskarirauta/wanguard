#pragma once

#include <array>
#include <chrono>
#include <deque>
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
	struct Segment { CoverageState state; Clock::time_point begin, end; };

	void begin(CoverageState state,Clock::time_point now) {
		current=state; entered=now; initialized=true;
	}

	void transition(CoverageState state,Clock::time_point now) {
		if(!initialized) { begin(state,now); return; }
		if(state==current) return;
		const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(now-entered).count();
		totals_ms[static_cast<size_t>(current)]+=elapsed;
		segments.push_back({current,entered,now});
		if(segments.size()>segment_limit) { segments.pop_front(); truncated=true; }
		current=state; entered=now;
	}

	CoverageState state() const { return current; }

	double seconds(CoverageState state,Clock::time_point now) const {
		double elapsed=totals_ms[static_cast<size_t>(state)];
		if(initialized && state==current)
			elapsed+=std::chrono::duration_cast<std::chrono::milliseconds>(now-entered).count();
		return elapsed/1000.0;
	}

	double seconds_in_window(CoverageState state,Clock::time_point now,
		std::chrono::seconds requested) const {
		const auto cutoff=requested==std::chrono::seconds::zero()?Clock::time_point::min():now-requested;
		double total=0;
		for(const auto& segment:segments)
			if(segment.state==state) total+=overlap_seconds(segment.begin,segment.end,cutoff,now);
		if(initialized && current==state) total+=overlap_seconds(entered,now,cutoff,now);
		return total;
	}
	bool history_truncated() const { return truncated; }

private:
	static double overlap_seconds(Clock::time_point begin,Clock::time_point end,
		Clock::time_point cutoff,Clock::time_point now) {
		const auto from=std::max(begin,cutoff), to=std::min(end,now);
		return to>from?std::chrono::duration<double>(to-from).count():0.0;
	}
	static constexpr size_t segment_limit=10000;
	std::deque<Segment> segments;
	bool truncated=false;
	std::array<double,static_cast<size_t>(CoverageState::count)> totals_ms{};
	CoverageState current=CoverageState::unknown;
	Clock::time_point entered{};
	bool initialized=false;
};
