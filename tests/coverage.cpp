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

	// Persistent history retains measured totals but explicitly records the
	// time between daemon checkpoints as unknown after a restart.
	PersistentCoverageTimeline persistent;
	const std::int64_t wall0=1796600000000LL;
	persistent.begin(CoverageState::available,wall0);
	persistent.transition(CoverageState::confirmed_downtime,wall0+10000);
	persistent.transition(CoverageState::available,wall0+40000);
	auto snapshot=persistent.snapshot(wall0+60000);
	auto totals=persistent.totals(wall0+60000);
	PersistentCoverageTimeline resumed;
	resumed.restore(snapshot,totals,wall0+60000,wall0+120000);
	assert(std::abs(resumed.seconds(CoverageState::available,wall0+120000)-30.0)<0.01);
	assert(std::abs(resumed.seconds(CoverageState::confirmed_downtime,wall0+120000)-30.0)<0.01);
	assert(std::abs(resumed.seconds(CoverageState::unknown,wall0+120000)-60.0)<0.01);
	assert(std::abs(resumed.elapsed_seconds(wall0+120000)-120.0)<0.01);
	assert(std::abs(resumed.seconds(CoverageState::confirmed_downtime,wall0+120000,60000)-0.0)<0.01);
	assert(resumed.start_ms()==wall0);

	PersistentCoverageTimeline by_arp;
	by_arp.begin(CoverageState::available,wall0);
	by_arp.set_arp_context(false,"automatic",wall0);
	by_arp.transition(CoverageState::confirmed_downtime,wall0+10000);
	by_arp.set_arp_context(true,"automatic",wall0+20000);
	by_arp.transition(CoverageState::available,wall0+30000);
	assert(std::abs(by_arp.tracked_seconds_for_arp(false,wall0+40000)-20.0)<0.01);
	assert(std::abs(by_arp.measured_seconds_for_arp(false,wall0+40000)-20.0)<0.01);
	assert(std::abs(by_arp.downtime_seconds_for_arp(false,wall0+40000)-10.0)<0.01);
	assert(std::abs(by_arp.tracked_seconds_for_arp(true,wall0+40000)-20.0)<0.01);
	assert(std::abs(by_arp.downtime_seconds_for_arp(true,wall0+40000)-10.0)<0.01);
}
