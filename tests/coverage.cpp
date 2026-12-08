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
	CoverageTracker disabled_and_paused;
	disabled_and_paused.begin(CoverageState::available,t0);
	disabled_and_paused.transition(CoverageState::configuration_disabled,t0+std::chrono::seconds(60));
	disabled_and_paused.transition(CoverageState::planned_pause,t0+std::chrono::seconds(120));
	disabled_and_paused.transition(CoverageState::confirmed_downtime,t0+std::chrono::seconds(180));
	now=t0+std::chrono::seconds(300);
	const double measured=disabled_and_paused.seconds(CoverageState::available,now)+
		disabled_and_paused.seconds(CoverageState::dns_degraded,now)+
		disabled_and_paused.seconds(CoverageState::confirmed_downtime,now);
	const double tracked=measured+disabled_and_paused.seconds(CoverageState::configuration_disabled,now)+
		disabled_and_paused.seconds(CoverageState::planned_pause,now)+
		disabled_and_paused.seconds(CoverageState::unknown,now)+
		disabled_and_paused.seconds(CoverageState::soft_start,now);
	assert(std::abs(measured-180.0)<0.01);
	assert(std::abs(disabled_and_paused.seconds(CoverageState::confirmed_downtime,now)-120.0)<0.01);
	assert(std::abs(tracked-300.0)<0.01);
	assert(std::abs(100.0*(measured-120.0)/measured-100.0/3.0)<0.01);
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

	// The current measurement session starts after an older passive segment.
	// A session-scoped comparison must clip the earlier context at its lower bound.
	PersistentCoverageTimeline session_arp;
	session_arp.begin(CoverageState::available,wall0);
	session_arp.set_arp_context(false,"automatic",wall0);
	session_arp.set_arp_context(true,"automatic",wall0+500000);
	const auto session_end=wall0+1042000;
	const auto session_window=session_end-(wall0+500000);
	assert(std::abs(session_arp.tracked_seconds_for_arp(false,session_end,session_window))<0.01);
	assert(std::abs(session_arp.measured_seconds_for_arp(false,session_end,session_window))<0.01);
	assert(std::abs(session_arp.tracked_seconds_for_arp(true,session_end,session_window)-542.0)<0.01);
	assert(std::abs(session_arp.measured_seconds_for_arp(true,session_end,session_window)-542.0)<0.01);
	assert(std::abs(session_arp.tracked_seconds_for_arp(false,session_end)-500.0)<0.01);

	// Multiple retained monitoring sessions share the persistent ARP timeline.
	// Window snapshots must clip every state metric to the same lower bound.
	PersistentCoverageTimeline windowed_arp;
	windowed_arp.begin(CoverageState::available,wall0);
	windowed_arp.set_arp_context(false,"automatic",wall0);
	windowed_arp.set_arp_context(true,"automatic",wall0+60000);
	windowed_arp.transition(CoverageState::confirmed_downtime,wall0+70000);
	windowed_arp.transition(CoverageState::available,wall0+80000);
	const auto windowed_now=wall0+100000;
	const auto current_session_start=wall0+90000;
	const auto current_session_window=windowed_now-current_session_start;
	assert(std::abs(windowed_arp.tracked_seconds_for_arp(false,windowed_now)-60.0)<0.01);
	assert(std::abs(windowed_arp.measured_seconds_for_arp(false,windowed_now)-60.0)<0.01);
	assert(std::abs(windowed_arp.tracked_seconds_for_arp(true,windowed_now)-40.0)<0.01);
	assert(std::abs(windowed_arp.measured_seconds_for_arp(true,windowed_now)-40.0)<0.01);
	assert(std::abs(windowed_arp.downtime_seconds_for_arp(true,windowed_now)-10.0)<0.01);
	assert(std::abs(windowed_arp.tracked_seconds_for_arp(false,windowed_now,current_session_window))<0.01);
	assert(std::abs(windowed_arp.measured_seconds_for_arp(false,windowed_now,current_session_window))<0.01);
	const double current_active_tracked=windowed_arp.tracked_seconds_for_arp(true,windowed_now,current_session_window);
	const double current_active_measured=windowed_arp.measured_seconds_for_arp(true,windowed_now,current_session_window);
	const double current_active_downtime=windowed_arp.downtime_seconds_for_arp(true,windowed_now,current_session_window);
	assert(std::abs(current_active_tracked-10.0)<0.01);
	assert(std::abs(current_active_measured-10.0)<0.01);
	assert(std::abs(current_active_downtime)<0.01);
	assert(std::abs(100.0*current_active_measured/current_active_tracked-100.0)<0.01);
	const auto last_30_seconds=windowed_arp.tracked_seconds_for_arp(true,windowed_now,30000);
	const auto last_30_downtime=windowed_arp.downtime_seconds_for_arp(true,windowed_now,30000);
	assert(std::abs(last_30_seconds-30.0)<0.01);
	assert(std::abs(last_30_downtime-10.0)<0.01);
	assert(std::abs(100.0*(last_30_seconds-last_30_downtime)/last_30_seconds-200.0/3.0)<0.01);
	assert(std::abs(windowed_arp.elapsed_seconds(windowed_now)-100.0)<0.01);
	assert(std::abs(windowed_arp.elapsed_seconds(windowed_now,current_session_window)-10.0)<0.01);
	PersistentCoverageTimeline unclassified_arp;
	unclassified_arp.begin(CoverageState::available,wall0);
	unclassified_arp.set_arp_context(false,"automatic",wall0+25000);
	unclassified_arp.set_arp_context(true,"automatic",wall0+525000);
	const auto classified_end=wall0+575000;
	const auto unclassified=unclassified_arp.elapsed_seconds(classified_end)-
		unclassified_arp.tracked_seconds_for_arp(false,classified_end)-
		unclassified_arp.tracked_seconds_for_arp(true,classified_end);
	assert(std::abs(unclassified-25.0)<0.01);
	assert(std::abs(unclassified_arp.seconds(CoverageState::available,classified_end)-575.0)<0.01);
	auto legacy_totals=JSON(std::vector<JSON>{0,0,0,50,0,0,0});
	PersistentCoverageTimeline migrated_arp;
	migrated_arp.restore(unclassified_arp.snapshot(classified_end),legacy_totals,classified_end,classified_end,false,false);
	assert(std::abs(migrated_arp.seconds(CoverageState::available,classified_end)-575.0)<0.01);
}
