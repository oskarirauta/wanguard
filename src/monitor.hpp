#pragma once
#include <deque>
#include <string>
#include <chrono>
#include <ctime>
#include <cstdint>
#include <csignal>
#include <future>
#include "json.hpp"
#include "probes.hpp"
#include "neighbor.hpp"
#include "diagnosis.hpp"
#include "snapshots.hpp"
#include "recovery.hpp"
#include "lifecycle.hpp"
#include "startup.hpp"
#include "periodicity.hpp"
#include "outage_statistics.hpp"
#include "traffic_load.hpp"
#include "coverage.hpp"
#include "arp_keepalive.hpp"

class Monitor {
public:
    Monitor(std::chrono::steady_clock::time_point process_started, std::time_t wall_started, const volatile std::sig_atomic_t& stop_signal);
    void tick();
    JSON status() const;
    JSON history() const;
    JSON snapshots_data() const { return diagnostics.read(); }
    JSON arp_log() const;
    bool start_session(std::string& error);
    bool reset_history(std::string& error);
    bool reload(std::string& error);
    int interval() const;
    bool pause(const std::string& reason,int duration_seconds,std::string& error);
    bool resume(const std::string& reason,std::string& error);
    bool bounce(std::string& error);
    void shutdown(const std::string& reason);
    bool shutdown_ready() const;
private:
    struct Config {
        std::string wan = "wan";
        int interval = 10, fail_count = 3, recover_count = 2, timeout = 2, startup_grace = 120;
        int history_size = 100, persistent_history_size = 500, persistent_history_bytes = 262144;
        int min_outage = 120, max_attempts = 1, cooldown = 1800, verify_timeout = 180;
        int boot_bounce_delay = 180, boot_bounce_max = 3;
        bool enabled = false, alert = false, recover_dns = false, boot_bounce = false;
        std::string recovery = "none", dns_name = "example.com";
        std::string ping_targets = "1.1.1.1 8.8.8.8";
        std::string local_dns_server = "127.0.0.1";
        std::string dns_servers = "1.1.1.1 8.8.8.8";
        std::string persistent_history_path;
        std::string arp_keepalive_mode = "disabled", arp_keepalive_log_level = "anomalies";
        std::string arp_keepalive_log_path = "/tmp/wanguard-arp.log";
        int arp_keepalive_interval = 1, arp_keepalive_requests_per_cycle = 1, arp_keepalive_hold = 1800;
        int arp_keepalive_log_bytes = 131072, arp_keepalive_slow_ms = 250;
    } cfg;
    snapshots::History diagnostics;
    struct ProbeSnapshot {
        JSON diagnostic_sample;
        Diagnosis diagnosis;
        JSON checks;
        GatewayNeighborTarget gateway_target;
        uint64_t rx_bytes = 0, tx_bytes = 0;
        bool ubus_ok = true;
    };
    static ProbeSnapshot collect(const JSON& wan_status, const Config& config,
        const GatewayNeighborTarget& last_gateway, snapshots::Phase previous);
    void observe_outage_neighbor(const JSON& neighbor, bool at_outage_start = false);
    void observe_outage_probes(const JSON& snapshot, OutageTransition transition);
    void update_arp_from_status(const JSON& wan_status, bool trigger, const JSON& original);
    const volatile std::sig_atomic_t& stop_signal;
    void complete_down(bool ok);
    void complete_up(bool ok);
    void apply(const ProbeSnapshot& result);
    std::chrono::steady_clock::time_point started, outage_started, last_recovery;
    std::time_t wall_started = 0;
    bool paused = false, shutdown_recorded = false;
    std::string pause_reason;
    std::chrono::steady_clock::time_point pause_started, pause_deadline;
    std::time_t pause_wall_started = 0;
    int pause_duration_seconds = 0;
    CoverageTracker coverage;
    TrafficLoad traffic_load;
    std::string traffic_device;
    TrafficLoad::Clock::time_point next_traffic_sample{};
    JSON traffic_before_check, traffic_before_suspicion;
    PersistentCoverageTimeline persistent_coverage;
    PersistentCoverageTimeline session_coverage;
    std::string session_id;
    std::int64_t session_started_at_ms = 0;
    JSON historical_sessions = JSON(std::vector<JSON>{});
    std::uint64_t session_confirmed_baseline = 0, session_recovered_baseline = 0;
    std::uint64_t session_downtime_baseline_ms = 0;
    std::uint64_t session_arp_requests_baseline = 0, session_arp_replies_baseline = 0;
    std::uint64_t session_arp_timeouts_baseline = 0, session_arp_errors_baseline = 0;
    JSON persistent_state;
    JSON persisted_arp_activity_periods = JSON(std::vector<JSON>{});
    std::chrono::steady_clock::time_point last_persistent_checkpoint{};
    bool persistent_state_warning = false;
    ArpKeepalive arp_keepalive;
    std::chrono::steady_clock::time_point next_arp_status{};
    bool arp_status_pending = false;
    bool configuration_initialized = false;
    bool persistent_history_warning = false;
    std::deque<JSON> events;
    std::deque<PeriodicitySample> periodicity_samples;
    std::uint64_t condition_epoch = 1;
    bool previous_arp_active = false;
    std::string previous_arp_mode, previous_arp_device, previous_arp_source, previous_arp_gateway;
    bool previous_sample_conclusive = false;
    OutageStatistics outage_statistics;
    JSON checks;
    std::string diagnosis = "starting";
    std::string diagnosis_reason = "No completed check cycle yet.";
    std::string diagnosis_confidence = "inconclusive";
    bool diagnosis_conclusive = false;
    bool last_check_available = false;
    std::time_t last_check_walltime = 0;
    std::chrono::steady_clock::time_point last_check_monotime{};
    std::string last_check_diagnosis = "none";
    std::string last_check_reason;
    std::string last_check_confidence = "inconclusive";
    bool last_check_conclusive = false;
    bool outage = false;
    bool outage_connectivity_loss = false;
    bool connectivity_lost = false, dns_problem = false;
    int failures = 0, successes = 0, recoveries = 0, outages = 0;
    unsigned int icmp_loss_streak = 0;
    RecoveryMachine recovery_machine;
    ProbeOutageConfirmation probe_outage_confirmation;
    bool begin_interface_bounce(const std::string& detail);
    void cancel_boot_bounce(const std::string& reason);
    void bounce_event(const std::string& type, const std::string& detail);
    std::string bounce_trigger;
    bool bounce_down_acknowledged = false;
    int boot_bounce_attempts = 0;
    BootBounceWindow boot_bounce_window;
    std::string active_recovery_action;
    ConnectionLifecycle connectivity_lifecycle;
    std::chrono::steady_clock::time_point recovery_phase_started;
    std::string previous_diagnosis = "starting";
    uint64_t previous_rx_bytes = 0, previous_tx_bytes = 0;
    std::string previous_device;
    GatewayNeighborTarget last_gateway, outage_neighbor_target;
    NeighborUpdates neighbor_updates;
    std::uint64_t evidence_outage_id = 0;
    std::int64_t last_neighbor_sample_ms = 0;
    bool neighbor_loss_observed = false, neighbor_return_observed = false;
    bool external_icmp_observed = false, external_dns_observed = false;
    bool have_previous_counters = false;
    bool worker_active = false, status_pending = false;
    bool first_check_completed = false;
    bool recovery_call_pending = false;
    std::future<ProbeSnapshot> worker;
    unsigned long config_generation = 0, worker_generation = 0;
    std::string recovery_interface;
    unsigned long recovery_request = 0;
    int up_requests = 0;
    bool reboot_guard_warning = false;
    std::chrono::steady_clock::time_point next_check;
    std::chrono::steady_clock::time_point previous_metrics;
    std::chrono::steady_clock::time_point last_heartbeat;
    long long rx_bps = 0, tx_bps = 0;
    void event(const std::string& type, const std::string& detail);
    void end_pause(const std::string& ended_by,const std::string& reason);
    JSON coverage_status(std::chrono::steady_clock::time_point now) const;
    void transition_coverage(CoverageState state,std::chrono::steady_clock::time_point now);
    void checkpoint_persistent_state(bool force=false);
    void sound(bool on) const;
};
