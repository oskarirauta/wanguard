#include "coverage.hpp"
#include <cassert>
#include <cmath>

int main() {
	auto t0=CoverageTracker::Clock::time_point{};
	CoverageTracker tracker;
	tracker.begin(CoverageState::soft_start,t0);
	tracker.transition(CoverageState::unknown,t0+std::chrono::seconds(120));
	tracker.transition(CoverageState::available,t0+std::chrono::seconds(130));
	tracker.transition(CoverageState::planned_pause,t0+std::chrono::seconds(200));
	tracker.transition(CoverageState::unknown,t0+std::chrono::seconds(260));
	tracker.transition(CoverageState::confirmed_downtime,t0+std::chrono::seconds(270));
	auto now=t0+std::chrono::seconds(300);
	assert(std::abs(tracker.seconds(CoverageState::soft_start,now)-120.0)<0.01);
	assert(std::abs(tracker.seconds(CoverageState::unknown,now)-20.0)<0.01);
	assert(std::abs(tracker.seconds(CoverageState::available,now)-70.0)<0.01);
	assert(std::abs(tracker.seconds(CoverageState::planned_pause,now)-60.0)<0.01);
	assert(std::abs(tracker.seconds(CoverageState::confirmed_downtime,now)-30.0)<0.01);
	assert(tracker.state()==CoverageState::confirmed_downtime);
	CoverageTracker windows;
	auto base=CoverageTracker::Clock::time_point{};
	windows.begin(CoverageState::available,base);
	windows.transition(CoverageState::confirmed_downtime,base+std::chrono::seconds(10));
	windows.transition(CoverageState::available,base+std::chrono::seconds(30));
	assert(std::abs(windows.seconds_in_window(CoverageState::available,base+std::chrono::seconds(40),std::chrono::seconds(20))-10.0)<0.001);
	assert(std::abs(windows.seconds_in_window(CoverageState::confirmed_downtime,base+std::chrono::seconds(40),std::chrono::seconds(40))-20.0)<0.001);
}
