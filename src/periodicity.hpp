#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <vector>

struct PeriodicitySummary {
	int event_count = 0;
	int interval_count = 0;
	double mean_seconds = 0;
	double median_seconds = 0;
	double standard_deviation_seconds = 0;
	double variation_percent = 0;
	bool enough_samples = false;
	bool periodic = false;
};

inline PeriodicitySummary summarize_periodicity(const std::deque<int64_t>& event_times_ms,
		int minimum_events = 5,double maximum_variation_percent = 10.0) {
	PeriodicitySummary out;
	out.event_count=static_cast<int>(event_times_ms.size());
	out.interval_count=std::max(0,out.event_count-1);
	if(event_times_ms.size()<2) return out;
	std::vector<int64_t> sorted_times(event_times_ms.begin(),event_times_ms.end());
	std::sort(sorted_times.begin(),sorted_times.end());
	std::vector<double> intervals;
	intervals.reserve(sorted_times.size()-1);
	for(size_t i=1;i<sorted_times.size();++i)
		intervals.push_back(static_cast<double>(sorted_times[i]-sorted_times[i-1])/1000.0);
	out.mean_seconds=0;
	for(double interval:intervals) out.mean_seconds+=interval;
	out.mean_seconds/=intervals.size();
	std::sort(intervals.begin(),intervals.end());
	size_t middle=intervals.size()/2;
	out.median_seconds=intervals.size()%2 ? intervals[middle] : (intervals[middle-1]+intervals[middle])/2.0;
	double squared=0;
	for(double interval:intervals) { double delta=interval-out.mean_seconds; squared+=delta*delta; }
	out.standard_deviation_seconds=std::sqrt(squared/intervals.size());
	out.variation_percent=out.mean_seconds>0 ? out.standard_deviation_seconds*100.0/out.mean_seconds : 0;
	out.enough_samples=out.event_count>=minimum_events;
	out.periodic=out.enough_samples && out.mean_seconds>0 && out.variation_percent<=maximum_variation_percent;
	return out;
}
