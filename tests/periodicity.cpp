#include "periodicity.hpp"
#include <cassert>
#include <cmath>

int main() {
	std::deque<int64_t> insufficient={0,333000,666000,999000};
	auto s=summarize_periodicity(insufficient);
	assert(s.event_count==4 && s.interval_count==3 && !s.enough_samples && !s.periodic);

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
