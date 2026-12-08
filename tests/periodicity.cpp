#include "periodicity.hpp"
#include <cassert>
#include <cmath>

static PeriodicitySample s(std::int64_t t, std::uint64_t epoch=1, bool active=false,
		const char* mode="automatic", bool known=true) {
	return {t, epoch, active, mode, known};
}

int main() {
	std::deque<PeriodicitySample> session_history={
		s(100000,1,true), s(200000,1,true), s(300000,1,true), s(400000,1,true),
		s(500000,2,true), s(600000,2,true)
	};
	auto current_session=periodicity_samples_in_window(session_history,500000,600000);
	assert(current_session.size()==2);
	assert(summarize_periodicity(current_session,true,true).event_count==2);
	assert(summarize_periodicity(current_session,true,false).event_count==0);
	assert(summarize_periodicity(current_session).interval_count==1);
	assert(periodicity_samples_in_window(session_history,0,600000).size()==6);
	std::deque<PeriodicitySample> historical_sessions={
		s(10000,1,false), s(65000,2,true), s(75000,2,true), s(95000,3,true)
	};
	auto selected_session=periodicity_samples_in_window(historical_sessions,90000,100000);
	assert(selected_session.size()==1 && selected_session.front().started_at_ms==95000);
	assert(periodicity_samples_in_window(historical_sessions,0,100000).size()==4);
	assert(periodicity_samples_in_window(historical_sessions,70000,100000).size()==2);
	assert(periodicity_samples_in_window(historical_sessions,70000,100000).front().started_at_ms==75000);
	assert(summarize_periodicity(selected_session).event_count==1);
	// Prior confirmed diagnostic sequence: six intervals, one short outlier.
	{
		std::deque<PeriodicitySample> events;
		for (auto t : {0,337000,672000,1005000,1298000,1631000,1965000}) events.push_back(s(t));
		auto repeated=summarize_periodicity(events);
		assert(repeated.event_count==7 && repeated.interval_count==6);
		assert(repeated.outlier_count==1 && repeated.outlier_intervals_seconds.front()==293.0);
		assert(repeated.enough_samples && repeated.periodic);
	}
	// Three irregular events are enough for a preliminary assessment; they are
	// irregular, not "insufficient". Five regular events meet confirmation.
	std::deque<PeriodicitySample> three={s(0),s(100000),s(600000)};
	auto p=summarize_periodicity(three);
	assert(p.event_count==3 && p.interval_count==2 && !p.enough_samples);
	assert(!p.regular_spacing && !p.possible_periodic);
	std::deque<PeriodicitySample> four={s(0),s(100000),s(600000),s(700000)};
	p=summarize_periodicity(four);
	assert(p.event_count==4 && p.interval_count==3 && !p.enough_samples && !p.regular_spacing);
	std::deque<PeriodicitySample> five={s(0),s(333000),s(666000),s(999000),s(1332000)};
	p=summarize_periodicity(five);
	assert(p.enough_samples && p.periodic && std::abs(p.mean_seconds-333.0)<0.001);
	std::deque<PeriodicitySample> five_irregular={s(0),s(100000),s(240000),s(360000),s(900000)};
	p=summarize_periodicity(five_irregular);
	assert(p.enough_samples && !p.periodic && !p.regular_spacing);
	// The physically observed 335s and 1698s intervals cross an ARP-state
	// boundary, so neither is silently treated as a comparable periodic sample.
	std::deque<PeriodicitySample> changed={s(0,1,false),s(335000,2,true),s(2033000,3,false)};
	p=summarize_periodicity(changed);
	assert(p.event_count==3 && p.candidate_interval_count==2 && p.interval_count==0 && p.excluded_interval_count==2);
	assert(p.excluded_interval_reasons.size()==2 && p.excluded_interval_reasons.front()=="observation_conditions_changed_or_unknown");
	auto passive=summarize_periodicity(changed,true,false);
	auto active=summarize_periodicity(changed,true,true);
	assert(passive.event_count==2 && passive.interval_count==0 && passive.excluded_interval_count==1);
	assert(active.event_count==1 && active.interval_count==0);
	// Unknown/restored context is retained as event evidence but cannot form an interval.
	std::deque<PeriodicitySample> unknown={s(0,0,false,"unknown",false),s(333000,0,false,"unknown",false),s(666000,0,false,"unknown",false)};
	p=summarize_periodicity(unknown);
	assert(p.event_count==3 && p.interval_count==0 && p.excluded_interval_count==2);
	// Outage timeline deduplicates samples during one contiguous outage and ignores inconclusive samples.
	DiagnosticOutageTimeline timeline;
	assert(timeline.observe(true,true,0)==DiagnosticOutageTransition::started);
	assert(timeline.observe(true,true,10000)==DiagnosticOutageTransition::none);
	assert(timeline.observe(false,false,20000)==DiagnosticOutageTransition::none);
	assert(timeline.observe(true,false,30000)==DiagnosticOutageTransition::ended);
	assert(timeline.observe(true,true,40000)==DiagnosticOutageTransition::started);
	assert(timeline.starts_ms().size()==2);
}
