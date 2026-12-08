#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

struct PeriodicitySample {
	std::int64_t started_at_ms = 0;
	// Changes whenever observation conditions change (ARP activity, monitoring
	// gap, or target/configuration change). Intervals may only cross equal epochs.
	std::uint64_t condition_epoch = 0;
	bool arp_active = false;
	std::string arp_mode = "unknown";
	bool context_known = false;
};

struct PeriodicitySummary {
	int event_count = 0;
	int interval_count = 0;
	int candidate_interval_count = 0;
	int excluded_interval_count = 0;
	int outlier_count = 0;
	std::vector<std::string> excluded_interval_reasons;
	double mean_seconds = 0;
	double median_seconds = 0;
	double standard_deviation_seconds = 0;
	double variation_percent = 0;
	double outlier_threshold_seconds = 0;
	std::vector<double> outlier_intervals_seconds;
	std::vector<double> intervals_seconds;
	bool enough_samples = false;
	bool periodic = false;
	bool possible_periodic = false;
	bool regular_spacing = false;
};

enum class DiagnosticOutageTransition { none, started, ended };

class DiagnosticOutageTimeline {
public:
	DiagnosticOutageTransition observe(bool conclusive, bool connectivity_lost,
			int64_t elapsed_ms) {
		if (!conclusive) return DiagnosticOutageTransition::none;
		if (connectivity_lost) {
			if (active_) return DiagnosticOutageTransition::none;
			active_ = true;
			starts_ms_.push_back(elapsed_ms);
			while (starts_ms_.size() > 32) starts_ms_.pop_front();
			return DiagnosticOutageTransition::started;
		}
		if (!active_) return DiagnosticOutageTransition::none;
		active_ = false;
		return DiagnosticOutageTransition::ended;
	}
	bool active() const { return active_; }
	const std::deque<int64_t>& starts_ms() const { return starts_ms_; }
	void reset() { active_ = false; starts_ms_.clear(); }
private:
	bool active_ = false;
	std::deque<int64_t> starts_ms_;
};

inline std::deque<PeriodicitySample> periodicity_samples_in_window(
		const std::deque<PeriodicitySample>& samples, std::int64_t start_ms,
		std::int64_t end_ms) {
	std::deque<PeriodicitySample> selected;
	for (const auto& sample : samples)
		if ((!start_ms || sample.started_at_ms >= start_ms) &&
			(!end_ms || sample.started_at_ms <= end_ms)) selected.push_back(sample);
	return selected;
}

inline PeriodicitySummary summarize_periodicity(const std::deque<PeriodicitySample>& samples,
		bool filter_by_active_state = false, bool active_state = false,
		int minimum_events = 5, double maximum_variation_percent = 10.0) {
	PeriodicitySummary out;
	std::vector<PeriodicitySample> selected;
	for (const auto& sample : samples)
		if (!filter_by_active_state || sample.arp_active == active_state)
			selected.push_back(sample);
	out.event_count = static_cast<int>(selected.size());
	if (selected.size() < 2) return out;
	std::sort(selected.begin(), selected.end(), [](const auto& a, const auto& b) {
		return a.started_at_ms < b.started_at_ms;
	});
	std::vector<double> intervals;
	for (std::size_t i = 1; i < selected.size(); ++i) {
		++out.candidate_interval_count;
		const auto& previous = selected[i - 1];
		const auto& current = selected[i];
		const bool comparable = previous.context_known && current.context_known &&
			previous.condition_epoch == current.condition_epoch &&
			previous.arp_active == current.arp_active && previous.arp_mode == current.arp_mode;
		if (!comparable || current.started_at_ms <= previous.started_at_ms) {
			++out.excluded_interval_count;
			out.excluded_interval_reasons.push_back(current.started_at_ms <= previous.started_at_ms ?
				"non_increasing_timestamp" : "observation_conditions_changed_or_unknown");
			continue;
		}
		intervals.push_back(static_cast<double>(current.started_at_ms - previous.started_at_ms) / 1000.0);
	}
	out.interval_count = static_cast<int>(intervals.size());
	out.intervals_seconds = intervals;
	if (intervals.empty()) return out;
	std::vector<double> sorted = intervals;
	std::sort(sorted.begin(), sorted.end());
	for (double value : intervals) out.mean_seconds += value;
	out.mean_seconds /= intervals.size();
	const std::size_t middle = sorted.size() / 2;
	out.median_seconds = sorted.size() % 2 ? sorted[middle] : (sorted[middle - 1] + sorted[middle]) / 2.0;
	std::vector<double> deviations;
	for (double value : sorted) deviations.push_back(std::abs(value - out.median_seconds));
	std::sort(deviations.begin(), deviations.end());
	const double mad = deviations.size() % 2 ? deviations[middle] : (deviations[middle - 1] + deviations[middle]) / 2.0;
	out.outlier_threshold_seconds = std::max(out.median_seconds * 0.05, 3.0 * 1.4826 * mad);
	for (double value : sorted) {
		if (std::abs(value - out.median_seconds) > out.outlier_threshold_seconds) {
			++out.outlier_count;
			out.outlier_intervals_seconds.push_back(value);
		}
	}
	double squared = 0;
	for (double value : intervals) {
		const double delta = value - out.mean_seconds;
		squared += delta * delta;
	}
	out.standard_deviation_seconds = std::sqrt(squared / intervals.size());
	out.variation_percent = out.mean_seconds > 0 ? out.standard_deviation_seconds * 100.0 / out.mean_seconds : 0;
	out.regular_spacing = out.mean_seconds > 0 && out.variation_percent <= maximum_variation_percent;
	out.enough_samples = out.event_count >= minimum_events && out.interval_count >= minimum_events - 1;
	out.periodic = out.enough_samples && out.regular_spacing;
	out.possible_periodic = out.event_count >= 3 && out.interval_count >= 2 && out.regular_spacing;
	return out;
}

// Compatibility helper for callers/tests that have an unconditioned sample set.
inline PeriodicitySummary summarize_periodicity(const std::deque<int64_t>& event_times_ms,
		int minimum_events = 5, double maximum_variation_percent = 10.0) {
	std::deque<PeriodicitySample> samples;
	for (auto time : event_times_ms) samples.push_back({time, 0, false, "passive", true});
	return summarize_periodicity(samples, false, false, minimum_events, maximum_variation_percent);
}
