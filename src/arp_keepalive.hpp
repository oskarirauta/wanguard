#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <array>
#include <mutex>
#include <condition_variable>
#include <string>
#include <thread>
#include <vector>

#include "json.hpp"

inline bool confirmed_outage_triggers_arp_keepalive(bool conclusive, bool connectivity_lost) {
	return conclusive && connectivity_lost;
}

struct ArpKeepaliveConfig {
	std::string mode = "disabled";
	int interval_seconds = 1;
	int requests_per_cycle = 1;
	int automatic_hold_seconds = 1800;
	std::string log_level = "anomalies";
	std::string log_path = "/tmp/wanguard-arp.log";
	int log_max_bytes = 262144;
	int slow_threshold_ms = 250;
};

class ArpKeepalive {
public:
	using Clock = std::chrono::steady_clock;

	ArpKeepalive();
	~ArpKeepalive();
	ArpKeepalive(const ArpKeepalive&) = delete;
	ArpKeepalive& operator=(const ArpKeepalive&) = delete;

	void configure(const ArpKeepaliveConfig& config, const std::string& device,
		const std::string& source_ipv4, const std::string& gateway_ipv4,
		const std::string& neighbor_mac, bool link_eligible,
		bool automatic_trigger, const std::string& activation_reason,
		const JSON& original_diagnosis, Clock::time_point now, std::int64_t wall_ms);
	void tick(Clock::time_point now, std::int64_t wall_ms);
	void observe_diagnosis(bool gateway_reachable, bool internet_reachable,
		std::int64_t wall_ms);
	void observe_outage(std::uint64_t outage_id, const std::string& diagnosis, std::int64_t wall_ms);
	bool active() const { return active_; }
	bool needs_fast_poll() const { return active_; }
	JSON status(Clock::time_point now) const;
	JSON log() const;
	bool reset_history(std::string& error);

private:
	struct Pending {
		bool valid = false;
		std::uint64_t sequence = 0;
		std::uint64_t cycle_id = 0;
		int cycle_index = 0;
		int cycle_expected = 1;
		Clock::time_point sent_at{};
		std::int64_t sent_wall_ms = 0;
		std::int64_t sent_realtime_ns = 0;
		std::string query_type;
	};

	void close_socket();
	bool open_socket();
	void set_active(bool active, const std::string& reason,
		const JSON& original_diagnosis, Clock::time_point now, std::int64_t wall_ms);
	bool begin_incident(const std::string& reason, const JSON& original_diagnosis,
		std::int64_t wall_ms);
	void finalize_incident(const std::string& reason, std::int64_t wall_ms);
	void send_query(Clock::time_point now, std::int64_t wall_ms);
	void finish_cycle(Clock::time_point now, std::int64_t wall_ms);
	void interrupt_cycle(const std::string& reason, std::int64_t wall_ms);
	void record_cycle_result(const JSON& record, bool anomaly, Clock::time_point now, std::int64_t wall_ms);
	void receive_replies(Clock::time_point now, std::int64_t wall_ms);
	void finish_pending(const std::string& result, int error, const std::string& mac,
		Clock::time_point now, std::int64_t wall_ms, std::int64_t kernel_rx_realtime_ns = 0);
	void log_record(const JSON& record, bool anomaly);
	void log_worker();
	void write_log_record(const JSON& record, const std::string& path, int max_bytes);
	void log_transition(const std::string& event, const std::string& reason,
		std::int64_t wall_ms, const JSON& original_diagnosis = JSON());
	static std::int64_t wall_now_ms();

	ArpKeepaliveConfig config_;
	std::string device_, source_ipv4_, gateway_ipv4_, neighbor_mac_;
	std::string local_mac_, observed_mac_;
	unsigned ifindex_ = 0;
	int fd_ = -1;
	bool link_eligible_ = false, active_ = false, applicable_ = false;
	std::string state_ = "disabled", state_reason_ = "disabled by configuration";
	Clock::time_point next_send_{}, automatic_until_{};
	Clock::time_point cycle_started_{};
	std::int64_t cycle_started_wall_ms_ = 0;
	bool cycle_active_ = false, cycle_anomaly_ = false;
	int cycle_attempted_ = 0, cycle_completed_ = 0;
	std::uint64_t cycle_id_ = 0, cycles_completed_ = 0, cycles_successful_ = 0, cycles_partial_ = 0, cycles_failed_ = 0;
	std::uint64_t period_cycles_completed_start_ = 0, period_cycles_successful_start_ = 0;
	std::uint64_t period_cycles_partial_start_ = 0, period_cycles_failed_start_ = 0;
	std::uint64_t cycle_replies_ = 0, cycle_timeouts_ = 0, cycle_errors_ = 0;
	std::uint64_t cycle_requests_sent_ = 0;
	long double cycle_rtt_total_ms_ = 0;
	long long cycle_min_rtt_ms_ = -1, cycle_max_rtt_ms_ = -1;
	std::vector<JSON> cycle_records_;
	std::time_t enabled_at_ = 0, disabled_at_ = 0;
	std::int64_t enabled_at_ms_ = 0, disabled_at_ms_ = 0;
	std::int64_t last_request_sent_at_ms_ = 0, last_valid_response_at_ms_ = 0;
	Pending pending_;
	std::uint64_t sequence_ = 0, requests_sent_ = 0, responses_received_ = 0;
	std::uint64_t timeouts_ = 0, errors_ = 0, mac_changes_ = 0;
	std::uint64_t rtt_count_ = 0;
	long double rtt_total_ms_ = 0;
	long long last_rtt_ms_ = -1, max_rtt_ms_ = -1;
	std::string last_error_;
	std::uint64_t outages_before_active_ = 0, outages_while_active_ = 0;
	std::uint64_t recoveries_after_activation_ = 0;
	JSON incident_history_ = JSON(std::vector<JSON>{});
	JSON incident_;
	bool incident_active_ = false, gateway_recovered_ = false, internet_recovered_ = false;
	struct LogJob { JSON record; std::string path; int max_bytes = 262144; std::size_t bytes = 0; };
	JSON activity_periods_ = JSON(std::vector<JSON>{});
	JSON current_activity_period_;
	std::string last_activation_reason_;
	std::uint64_t period_requests_start_ = 0, period_responses_start_ = 0;
	std::uint64_t period_timeouts_start_ = 0, period_errors_start_ = 0, period_outages_ = 0;
	std::string previous_configured_mode_;
	std::deque<long long> rtt_samples_ms_;
	std::deque<JSON> recent_log_;
	mutable std::mutex log_mutex_;
	std::condition_variable log_condition_;
	std::deque<LogJob> log_queue_;
	std::size_t log_queue_bytes_ = 0;
	std::thread log_thread_;
	bool log_stopping_ = false;
	bool log_write_active_ = false;
	std::uint64_t log_dropped_ = 0;
};
