#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

struct ConfirmedOutage {
	std::uint64_t id = 0;
	std::int64_t started_at_ms = 0;
	std::int64_t ended_at_ms = 0;
	std::int64_t observed_duration_ms = 0;
	std::string diagnosis;
	bool recovered = false;
	std::chrono::steady_clock::time_point steady_started_at{}, steady_ended_at{};
	bool current_session_timing = false;
};

enum class OutageTransition { none, started, recovered };

// Counts one contiguous run of conclusive WAN-loss diagnoses. Inconclusive
// samples do not start or recover an outage; their interval is kept unknown.
// Durations use steady_clock and are therefore unaffected by wall-clock steps.
class OutageStatistics {
public:
	using Clock = std::chrono::steady_clock;

	OutageTransition observe(bool conclusive, bool lost, std::int64_t wall_ms,
		Clock::time_point monotonic, const std::string& diagnosis) {
		if (active_ && previous_sample_lost_)
			active_duration_ms_ += std::max<std::int64_t>(0,
				std::chrono::duration_cast<std::chrono::milliseconds>(monotonic - previous_sample_).count());
		previous_sample_ = monotonic;
		previous_sample_lost_ = conclusive && lost;
		if (!conclusive)
			return OutageTransition::none;
		if (lost) {
			if (active_) {
				if (current_index_ < records_.size()) records_[current_index_].diagnosis = diagnosis;
				return OutageTransition::none;
			}
			active_ = true;
			active_duration_ms_ = 0;
			ConfirmedOutage record;
		record.id = std::max(++next_id_, static_cast<std::uint64_t>(std::max<std::int64_t>(0, wall_ms)) * 1000 +
			static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(monotonic.time_since_epoch()).count() % 1000));
		next_id_ = record.id;
			record.started_at_ms = wall_ms;
			record.steady_started_at = monotonic;
		record.current_session_timing = true;
			record.diagnosis = diagnosis;
			records_.push_back(record);
			current_index_ = records_.size() - 1;
			++confirmed_total_;
		++diagnosis_counts_[diagnosis];
			while (records_.size() > retained_limit) records_.pop_front();
			current_index_ = records_.empty() ? 0 : records_.size() - 1;
			return OutageTransition::started;
		}
		if (!active_)
			return OutageTransition::none;
		active_ = false;
		if (!records_.empty()) {
			auto& record = records_.back();
			record.ended_at_ms = wall_ms;
			record.steady_ended_at = monotonic;
			record.observed_duration_ms = active_duration_ms_;
			record.recovered = true;
		}
		downtime_total_ms_ += active_duration_ms_;
		completed_duration_total_ms_ += active_duration_ms_;
		shortest_duration_ms_ = shortest_duration_ms_ == 0 ? active_duration_ms_ : std::min(shortest_duration_ms_, active_duration_ms_);
		longest_duration_ms_ = std::max(longest_duration_ms_, active_duration_ms_);
		++recovered_total_;
		active_duration_ms_ = 0;
		previous_sample_lost_ = false;
		return OutageTransition::recovered;
	}

	bool active() const { return active_; }
	bool currently_confirmed_down() const { return active_ && previous_sample_lost_; }
	std::uint64_t active_id() const { return records_.empty() || !active_ ? 0 : records_.back().id; }
	std::int64_t active_duration_ms(Clock::time_point now) const {
		if (!active_) return 0;
		return active_duration_ms_ + (previous_sample_lost_ ? std::max<std::int64_t>(0,
			std::chrono::duration_cast<std::chrono::milliseconds>(now - previous_sample_).count()) : 0);
	}
	std::uint64_t confirmed_total() const { return confirmed_total_; }
	std::uint64_t recovered_total() const { return recovered_total_; }
	std::uint64_t completed_duration_total_ms() const { return completed_duration_total_ms_; }
	std::int64_t shortest_duration_ms() const { return shortest_duration_ms_; }
	std::int64_t longest_duration_ms() const { return longest_duration_ms_; }
	std::uint64_t downtime_total_ms() const { return downtime_total_ms_ + active_duration_ms(Clock::now()); }
	const std::deque<ConfirmedOutage>& records() const { return records_; }
	const std::map<std::string, std::uint64_t>& diagnosis_counts() const { return diagnosis_counts_; }
	void restore(const ConfirmedOutage& record, bool account=true) {
		if (!record.id || !restored_ids_.insert(record.id).second) return;
		records_.push_back(record);
		while (records_.size() > retained_limit) records_.pop_front();
		next_id_ = std::max(next_id_, record.id);
		if (!account) return;
		account_started(record);
		if(record.recovered) account_recovered(record, false);
	}
	void account_started(const ConfirmedOutage& record) {
		++confirmed_total_;
		++diagnosis_counts_[record.diagnosis];
	}
	void account_recovered(const ConfirmedOutage& record, bool include_confirmed) {
		if(include_confirmed) account_started(record);
		++recovered_total_;
		downtime_total_ms_ += record.observed_duration_ms;
		completed_duration_total_ms_ += record.observed_duration_ms;
		shortest_duration_ms_ = shortest_duration_ms_ == 0 ? record.observed_duration_ms : std::min(shortest_duration_ms_, record.observed_duration_ms);
		longest_duration_ms_ = std::max(longest_duration_ms_, record.observed_duration_ms);
	}
	void mark_unknown() { previous_sample_lost_ = false; previous_sample_ = Clock::now(); }
	void restore_totals(std::uint64_t confirmed, std::uint64_t recovered,
		std::uint64_t downtime_ms, std::uint64_t completed_ms,
	std::int64_t shortest_ms, std::int64_t longest_ms,
	const std::map<std::string,std::uint64_t>& diagnosis_counts) {
		confirmed_total_=confirmed; recovered_total_=recovered;
		downtime_total_ms_=static_cast<std::int64_t>(downtime_ms);
		completed_duration_total_ms_=static_cast<std::int64_t>(completed_ms);
		shortest_duration_ms_=shortest_ms; longest_duration_ms_=longest_ms;
		diagnosis_counts_=diagnosis_counts;
		active_=false; previous_sample_lost_=false; active_duration_ms_=0;
	}

	static constexpr std::size_t retained_limit = 2048;

private:
	std::deque<ConfirmedOutage> records_;
	std::map<std::string, std::uint64_t> diagnosis_counts_;
	std::set<std::uint64_t> restored_ids_;
	std::size_t current_index_ = 0;
	std::uint64_t next_id_ = 0, confirmed_total_ = 0, recovered_total_ = 0;
	std::int64_t downtime_total_ms_ = 0, completed_duration_total_ms_ = 0;
	std::int64_t shortest_duration_ms_ = 0, longest_duration_ms_ = 0;
	std::int64_t active_duration_ms_ = 0;
	Clock::time_point previous_sample_{};
	bool active_ = false, previous_sample_lost_ = false;
};
