#pragma once

#include <array>
#include <chrono>
#include <deque>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>
#include "json.hpp"

enum class CoverageState : size_t {
	soft_start,
	configuration_disabled,
	planned_pause,
	available,
	dns_degraded,
	confirmed_downtime,
	unknown,
	planned_wan_bounce,
	count
};

inline const char* coverage_state_name(CoverageState state) {
	switch(state) {
		case CoverageState::soft_start: return "soft_start";
		case CoverageState::configuration_disabled: return "configuration_disabled";
		case CoverageState::planned_pause: return "planned_pause";
		case CoverageState::planned_wan_bounce: return "planned_wan_bounce";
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

// Wall-clock history used for honest cross-daemon windows. Offline time is
// represented as unknown when a persisted checkpoint is resumed.
class PersistentCoverageTimeline {
public:
	struct Segment { CoverageState state; std::int64_t begin_ms, end_ms; bool arp_active=false, context_known=false; std::string arp_mode="unknown"; };
	void begin(CoverageState state, std::int64_t wall_ms) {
		segments_.clear(); totals_ms_.fill(0); current_ = state; entered_ms_ = wall_ms; initialized_ = true; truncated_ = false;
	}
	void transition(CoverageState state, std::int64_t wall_ms) {
		if (!initialized_) { begin(state, wall_ms); return; }
		if (state == current_) return;
		if (wall_ms > entered_ms_) {
			append({current_, entered_ms_, wall_ms, arp_active_, context_known_, arp_mode_});
			totals_ms_[static_cast<std::size_t>(current_)] += static_cast<double>(wall_ms-entered_ms_);
		}
		current_ = state; entered_ms_ = std::max(entered_ms_, wall_ms);
	}
	void set_arp_context(bool active, const std::string& mode, std::int64_t wall_ms) {
		if(!initialized_) { arp_active_=active; arp_mode_=mode; context_known_=true; return; }
		if(context_known_ && arp_active_==active && arp_mode_==mode) return;
		if(wall_ms>entered_ms_) {
			append({current_,entered_ms_,wall_ms,arp_active_,context_known_,arp_mode_});
			totals_ms_[static_cast<std::size_t>(current_)] += static_cast<double>(wall_ms-entered_ms_);
		}
		entered_ms_=std::max(entered_ms_,wall_ms); arp_active_=active; arp_mode_=mode; context_known_=true;
	}
	void restore(const JSON& value, const JSON& totals, std::int64_t checkpoint_ms, std::int64_t now_ms, bool was_truncated=false, bool totals_include_context_splits=false) {
		segments_.clear(); initialized_ = false; truncated_ = was_truncated;
		totals_ms_.fill(0);
		if (totals.type() == JSON::ARRAY)
			for(std::size_t i=0;i<totals.size() && i<totals_ms_.size();++i)
				totals_ms_[i] = std::max<long double>(0, totals[i].to_float()) * 1000.0;
		if (value.type() == JSON::ARRAY) {
			for (std::size_t i=0; i<value.size(); ++i) {
				try {
					const auto state = parse_state(value[i]["state"].to_string());
					const auto begin = static_cast<std::int64_t>(value[i]["begin_ms"].to_number());
					const auto end = static_cast<std::int64_t>(value[i]["end_ms"].to_number());
					if (state && begin > 0 && end > begin && end <= checkpoint_ms)
						append({*state, begin, end, value[i]["arp_active"].to_bool(), value[i]["arp_context_known"].to_bool(), value[i]["arp_mode"].to_string()});
				} catch (...) {}
			}
			// Schema v1 did not add same-state ARP-context segments to aggregate
			// coverage totals. Recover those retained intervals once on restore.
			if(!totals_include_context_splits) {
				for(std::size_t i=0;i+1<segments_.size();++i) {
					const auto& current=segments_[i];
					const auto& next=segments_[i+1];
					if(current.state==next.state && current.end_ms==next.begin_ms)
						totals_ms_[static_cast<std::size_t>(current.state)] += static_cast<double>(current.end_ms-current.begin_ms);
				}
			}
		}
		if (checkpoint_ms > 0 && now_ms > checkpoint_ms) {
			append({CoverageState::unknown, checkpoint_ms, now_ms, false, false, "unknown"});
			totals_ms_[static_cast<std::size_t>(CoverageState::unknown)] += static_cast<double>(now_ms-checkpoint_ms);
		}
		current_ = CoverageState::unknown; entered_ms_ = std::max(checkpoint_ms, now_ms); initialized_ = true;
	}
	JSON snapshot(std::int64_t now_ms) const {
		JSON out(std::vector<JSON>{});
		for (const auto& segment : segments_) out.append(to_json(segment));
		if (initialized_ && now_ms > entered_ms_) out.append(to_json({current_, entered_ms_, now_ms, arp_active_, context_known_, arp_mode_}));
		return out;
	}
	JSON totals(std::int64_t now_ms) const {
		JSON out(std::vector<JSON>{});
		for(std::size_t i=0;i<totals_ms_.size();++i) {
			double value=totals_ms_[i];
			if(initialized_ && static_cast<std::size_t>(current_)==i && now_ms>entered_ms_)
				value+=static_cast<double>(now_ms-entered_ms_);
			out.append(JSON(value/1000.0));
		}
		return out;
	}
	double seconds(CoverageState state, std::int64_t now_ms, std::int64_t window_ms=0) const {
		if(window_ms==0) {
			double total=totals_ms_[static_cast<std::size_t>(state)];
			if(initialized_ && current_==state && now_ms>entered_ms_) total+=now_ms-entered_ms_;
			return total/1000.0;
		}
		const auto cutoff = window_ms > 0 ? now_ms-window_ms : std::numeric_limits<std::int64_t>::min();
		double total=0;
		for (const auto& segment: segments_) if (segment.state==state)
			total += overlap(segment.begin_ms,segment.end_ms,cutoff,now_ms);
		if (initialized_ && current_==state) total += overlap(entered_ms_,now_ms,cutoff,now_ms);
		return total/1000.0;
	}
	double measured_seconds_for_arp(bool active, std::int64_t now_ms, std::int64_t window_ms=0) const {
		return context_state_seconds(active,CoverageState::available,now_ms,window_ms)+
			context_state_seconds(active,CoverageState::dns_degraded,now_ms,window_ms)+
			context_state_seconds(active,CoverageState::confirmed_downtime,now_ms,window_ms);
	}
	double known_seconds_for_arp(bool active, std::int64_t now_ms, std::int64_t window_ms=0) const {
		return context_state_seconds(active,CoverageState::available,now_ms,window_ms)+
			context_state_seconds(active,CoverageState::dns_degraded,now_ms,window_ms)+
			context_state_seconds(active,CoverageState::confirmed_downtime,now_ms,window_ms);
	}
	double tracked_seconds_for_arp(bool active, std::int64_t now_ms, std::int64_t window_ms=0) const {
		const auto cutoff=window_ms>0?now_ms-window_ms:std::numeric_limits<std::int64_t>::min(); double total=0;
		for(const auto& segment:segments_) if(segment.context_known && segment.arp_active==active)
			total+=overlap(segment.begin_ms,segment.end_ms,cutoff,now_ms);
		if(initialized_ && context_known_ && arp_active_==active) total+=overlap(entered_ms_,now_ms,cutoff,now_ms);
		return total/1000.0;
	}
	double downtime_seconds_for_arp(bool active, std::int64_t now_ms, std::int64_t window_ms=0) const {
		return context_state_seconds(active,CoverageState::confirmed_downtime,now_ms,window_ms);
	}
	double elapsed_seconds(std::int64_t now_ms, std::int64_t window_ms=0) const {
		if(window_ms==0) {
			double total=0; for(double value:totals_ms_) total+=value;
			if(initialized_ && now_ms>entered_ms_) total+=now_ms-entered_ms_;
			return total/1000.0;
		}
		const auto cutoff = window_ms > 0 ? now_ms-window_ms : std::numeric_limits<std::int64_t>::min();
		double total=0;
		for(const auto& segment:segments_) total+=overlap(segment.begin_ms,segment.end_ms,cutoff,now_ms);
		if(initialized_) total+=overlap(entered_ms_,now_ms,cutoff,now_ms);
		return total/1000.0;
	}
	std::int64_t start_ms() const { return segments_.empty() ? entered_ms_ : segments_.front().begin_ms; }
	bool truncated() const { return truncated_; }
	static const char* state_name(CoverageState state) { return coverage_state_name(state); }
private:
	static constexpr std::size_t limit_=10000;
	std::vector<Segment> segments_;
	std::array<double,static_cast<std::size_t>(CoverageState::count)> totals_ms_{};
	CoverageState current_=CoverageState::unknown;
	std::int64_t entered_ms_=0;
	bool arp_active_=false, context_known_=false;
	std::string arp_mode_="unknown";
	bool initialized_=false, truncated_=false;
	void append(Segment segment) { segments_.push_back(segment); if(segments_.size()>limit_){segments_.erase(segments_.begin());truncated_=true;} }
	static double overlap(std::int64_t begin,std::int64_t end,std::int64_t cutoff,std::int64_t now) {
		const auto from=std::max(begin,cutoff), to=std::min(end,now);
		return to>from?static_cast<double>(to-from):0.0;
	}
	static JSON to_json(const Segment& segment) {
		JSON value; value["state"]=coverage_state_name(segment.state);
		value["begin_ms"]=segment.begin_ms; value["end_ms"]=segment.end_ms;
		value["arp_active"]=segment.arp_active; value["arp_context_known"]=segment.context_known; value["arp_mode"]=segment.arp_mode; return value;
	}
	double context_state_seconds(bool active,CoverageState state,std::int64_t now_ms,std::int64_t window_ms) const {
		const auto cutoff=window_ms>0?now_ms-window_ms:std::numeric_limits<std::int64_t>::min(); double total=0;
		for(const auto& segment:segments_) if(segment.context_known && segment.arp_active==active && segment.state==state)
			total+=overlap(segment.begin_ms,segment.end_ms,cutoff,now_ms);
		if(initialized_ && context_known_ && arp_active_==active && current_==state)
			total+=overlap(entered_ms_,now_ms,cutoff,now_ms);
		return total/1000.0;
	}
	static std::optional<CoverageState> parse_state(const std::string& value) {
		for(std::size_t i=0;i<static_cast<std::size_t>(CoverageState::count);++i) {
			auto state=static_cast<CoverageState>(i); if(value==coverage_state_name(state)) return state;
		}
		return std::nullopt;
	}
};
