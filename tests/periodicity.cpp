#include "periodicity.hpp"
#include <cassert>
#include <cmath>

int main() {
	{
		const std::deque<int64_t> diagnostic_starts={
			0,337000,672000,1005000,1298000,1631000,1965000
		};
		auto repeated=summarize_periodicity(diagnostic_starts);
		assert(repeated.event_count==7);
		assert(repeated.interval_count==6);
		assert(repeated.outlier_count==1);
		assert(repeated.outlier_intervals_seconds.size()==1);
		assert(repeated.outlier_intervals_seconds.front()==293.0);
		assert(repeated.enough_samples);
		// One short interval is reported as an outlier even when the remaining
		// observations still satisfy the broad regular-spacing threshold.
		DiagnosticOutageTimeline timeline;
		assert(timeline.observe(true,true,0)==DiagnosticOutageTransition::started);
		assert(timeline.observe(true,true,10000)==DiagnosticOutageTransition::none);
		assert(timeline.observe(false,false,20000)==DiagnosticOutageTransition::none);
		assert(timeline.observe(true,false,30000)==DiagnosticOutageTransition::ended);
		assert(timeline.observe(true,true,40000)==DiagnosticOutageTransition::started);
		assert(timeline.starts_ms().size()==2);
	}
	std::deque<int64_t> insufficient={0,333000,666000,999000};
	auto s=summarize_periodicity(insufficient);
	assert(s.event_count==4 && s.interval_count==3 && !s.enough_samples && !s.periodic && s.possible_periodic);
	std::deque<int64_t> preliminary={0,333000,666000};
	s=summarize_periodicity(preliminary);
	assert(s.event_count==3 && s.interval_count==2 && !s.enough_samples && !s.periodic && s.possible_periodic);
	assert(std::abs(s.variation_percent)<0.001);

	std::deque<int64_t> exact={0,333000,666000,999000,1332000};
	s=summarize_periodicity(exact);
	assert(s.enough_samples && s.periodic && s.interval_count==4);
	assert(std::abs(s.mean_seconds-333.0)<0.001);
	assert(std::abs(s.median_seconds-333.0)<0.001);
	assert(std::abs(s.standard_deviation_seconds)<0.001);
	assert(std::abs(s.variation_percent)<0.001);

	std::deque<int64_t> jittered={0,333000,674000,1001000,1339000};
	s=summarize_periodicity(jittered);
	assert(s.enough_samples && s.periodic && s.variation_percent<10.0);

	std::deque<int64_t> irregular={0,100000,240000,360000,600000};
	s=summarize_periodicity(irregular);
	assert(s.enough_samples && !s.periodic && s.variation_percent>10.0);

	std::deque<int64_t> unsorted={600000,0,360000,100000,240000};
	s=summarize_periodicity(unsorted);
	assert(s.interval_count==4 && !s.periodic);
}
