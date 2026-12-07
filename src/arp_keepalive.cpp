#include "arp_keepalive.hpp"

#include <arpa/inet.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <netinet/ether.h>
#include <netpacket/packet.h>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
constexpr std::size_t ethernet_header_size = 14;
constexpr std::size_t arp_payload_size = 28;
constexpr std::size_t ethernet_arp_size = ethernet_header_size + arp_payload_size;
constexpr auto reply_timeout = std::chrono::milliseconds(750);
constexpr unsigned char broadcast_mac[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

bool parse_mac(const std::string& value, unsigned char mac[6]) {
	unsigned int bytes[6]{};
	char tail = 0;
	if (std::sscanf(value.c_str(), "%x:%x:%x:%x:%x:%x%c", &bytes[0], &bytes[1], &bytes[2],
		&bytes[3], &bytes[4], &bytes[5], &tail) != 6)
		return false;
	for (unsigned int i = 0; i < 6; ++i) {
		if (bytes[i] > 255)
			return false;
		mac[i] = static_cast<unsigned char>(bytes[i]);
	}
	return true;
}

std::string mac_string(const unsigned char mac[6]) {
	char value[18];
	std::snprintf(value, sizeof(value), "%02x:%02x:%02x:%02x:%02x:%02x",
		mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	return value;
}

bool path_valid(const std::string& path) {
	if (path.empty() || path.front() != '/' || path.size() > 240 ||
		path.find_first_of("\r\n\t") != std::string::npos ||
		(path.rfind("/tmp/", 0) != 0 && path.rfind("/var/log/", 0) != 0))
		return false;
	std::istringstream parts(path);
	std::string part;
	while (std::getline(parts, part, '/'))
		if (part == "." || part == "..") return false;
	return path.back() != '/';
}

bool valid_ipv4_on_device(const std::string& device, const std::string& address) {
	in_addr expected{};
	if (inet_pton(AF_INET, address.c_str(), &expected) != 1)
		return false;
	ifaddrs* list = nullptr;
	if (getifaddrs(&list) < 0)
		return false;
	bool found = false;
	for (auto* item = list; item; item = item->ifa_next) {
		if (!item->ifa_addr || item->ifa_addr->sa_family != AF_INET || device != item->ifa_name)
			continue;
		const auto* local = reinterpret_cast<const sockaddr_in*>(item->ifa_addr);
		if (local->sin_addr.s_addr == expected.s_addr) {
			found = true;
			break;
		}
	}
	freeifaddrs(list);
	return found;
}

bool valid_device_name(const std::string& device) {
	return !device.empty() && device.size() < IFNAMSIZ &&
		device.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-") == std::string::npos;
}
}

ArpKeepalive::ArpKeepalive() : log_thread_([this] { log_worker(); }) {}

ArpKeepalive::~ArpKeepalive() {
	{
		std::lock_guard<std::mutex> guard(log_mutex_);
		log_stopping_ = true;
	}
	log_condition_.notify_one();
	if (log_thread_.joinable())
		log_thread_.join();
	close_socket();
}

std::int64_t ArpKeepalive::wall_now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
}

void ArpKeepalive::close_socket() {
	if (fd_ >= 0)
		::close(fd_);
	fd_ = -1;
	ifindex_ = 0;
	pending_ = Pending{};
	local_mac_.clear();
}

bool ArpKeepalive::open_socket() {
	close_socket();
	if (!valid_device_name(device_) || !valid_ipv4_on_device(device_, source_ipv4_)) {
		last_error_ = "WAN IPv4 source address is not present on the selected layer-3 device";
		return false;
	}
	ifindex_ = if_nametoindex(device_.c_str());
	if (!ifindex_) {
		last_error_ = std::strerror(errno ? errno : ENODEV);
		return false;
	}
	int control = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (control < 0) {
		last_error_ = std::strerror(errno);
		return false;
	}
	ifreq request{};
	std::snprintf(request.ifr_name, sizeof(request.ifr_name), "%s", device_.c_str());
	if (ioctl(control, SIOCGIFHWADDR, &request) < 0 || request.ifr_hwaddr.sa_family != ARPHRD_ETHER) {
		last_error_ = errno ? std::strerror(errno) : "WAN device does not support Ethernet ARP";
		::close(control);
		return false;
	}
	const auto* address = reinterpret_cast<const unsigned char*>(request.ifr_hwaddr.sa_data);
	local_mac_ = mac_string(address);
	::close(control);

	fd_ = socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, htons(ETH_P_ARP));
	if (fd_ < 0) {
		last_error_ = std::strerror(errno);
		ifindex_ = 0;
		return false;
	}
	int timestamping = 1;
	if (setsockopt(fd_, SOL_SOCKET, SO_TIMESTAMPNS, &timestamping, sizeof(timestamping)) < 0) {
		last_error_ = std::string("cannot enable kernel ARP receive timestamps: ") + std::strerror(errno);
		close_socket();
		return false;
	}
	sockaddr_ll local{};
	local.sll_family = AF_PACKET;
	local.sll_protocol = htons(ETH_P_ARP);
	local.sll_ifindex = static_cast<int>(ifindex_);
	if (bind(fd_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) {
		last_error_ = std::strerror(errno);
		close_socket();
		return false;
	}
	last_error_.clear();
	return true;
}

bool ArpKeepalive::begin_incident(const std::string& reason, const JSON& original,
		std::int64_t wall_ms) {
	if (incident_active_)
		return false;
	incident_ = JSON::Object();
	incident_["detected_at_ms"] = wall_ms;
	incident_["activation_reason"] = reason;
	incident_["mode"] = config_.mode;
	incident_["original_diagnosis"] = original;
	incident_active_ = true;
	gateway_recovered_ = false;
	internet_recovered_ = false;
	if (active_)
		++outages_while_active_;
	else
		++outages_before_active_;
	return true;
}

void ArpKeepalive::finalize_incident(const std::string& reason, std::int64_t wall_ms) {
	if (!incident_active_)
		return;
	incident_["deactivated_at_ms"] = wall_ms;
	incident_["deactivation_reason"] = reason;
	incident_history_.append(incident_);
	while (incident_history_.size() > 32)
		incident_history_.erase(0);
	incident_active_ = false;
	incident_ = JSON::Object();
	gateway_recovered_ = false;
	internet_recovered_ = false;
}

void ArpKeepalive::log_worker() {
	for (;;) {
		LogJob job;
		{
			std::unique_lock<std::mutex> lock(log_mutex_);
			log_condition_.wait(lock, [this] { return log_stopping_ || !log_queue_.empty(); });
			if (log_queue_.empty() && log_stopping_) return;
			job = std::move(log_queue_.front());
			log_queue_.pop_front();
			log_queue_bytes_ -= job.bytes;
			log_write_active_ = true;
		}
		write_log_record(job.record, job.path, job.max_bytes);
		{
			std::lock_guard<std::mutex> lock(log_mutex_);
			log_write_active_ = false;
		}
		log_condition_.notify_all();
	}
}

bool ArpKeepalive::reset_history(std::string& error) {
	std::unique_lock<std::mutex> lock(log_mutex_);
	log_condition_.wait(lock, [this] { return log_queue_.empty() && !log_write_active_; });
	const std::string paths[] = { config_.log_path, config_.log_path + ".1" };
	for (const auto& path : paths) {
		if (!path_valid(path)) continue;
		struct stat st{};
		if (lstat(path.c_str(), &st) < 0) {
			if (errno == ENOENT) continue;
			error = path + ": " + std::strerror(errno);
			return false;
		}
		if (!S_ISREG(st.st_mode)) {
			error = path + ": refusing to remove a non-regular history object";
			return false;
		}
		if (unlink(path.c_str()) < 0) {
			error = path + ": " + std::strerror(errno);
			return false;
		}
	}
	recent_log_.clear();
	log_dropped_ = 0;
	requests_sent_ = responses_received_ = timeouts_ = errors_ = mac_changes_ = 0;
	rtt_count_ = 0; rtt_total_ms_ = 0; last_rtt_ms_ = max_rtt_ms_ = -1;
	rtt_samples_ms_.clear(); last_request_sent_at_ms_ = last_valid_response_at_ms_ = 0;
	period_requests_start_ = period_responses_start_ = period_timeouts_start_ = period_errors_start_ = 0;
	period_cycles_completed_start_ = cycles_completed_;
	period_cycles_successful_start_ = cycles_successful_;
	period_cycles_partial_start_ = cycles_partial_;
	period_cycles_failed_start_ = cycles_failed_;
	cycles_completed_ = cycles_successful_ = cycles_partial_ = cycles_failed_ = 0;
	cycle_replies_ = cycle_timeouts_ = cycle_errors_ = cycle_requests_sent_ = 0;
	cycle_rtt_total_ms_ = 0; cycle_min_rtt_ms_ = cycle_max_rtt_ms_ = -1;
	pending_ = Pending{}; cycle_active_ = false; cycle_records_.clear();
	if (active_) next_send_ = Clock::now();
	period_outages_ = outages_before_active_ = outages_while_active_ = recoveries_after_activation_ = 0;
	activity_periods_ = JSON(std::vector<JSON>{});
	incident_history_ = JSON(std::vector<JSON>{});
	if (incident_active_) {
		// Keep the real live condition, but make its post-reset evidence start
		// at the reset boundary so pre-reset counters and diagnosis are cleared.
		incident_ = JSON::Object();
		incident_["started_at_ms"] = wall_now_ms();
		incident_["keepalive_activation_reason"] = "history_reset_during_active_incident";
	}
	if (active_) {
		current_activity_period_ = JSON::Object();
		current_activity_period_["started_at_ms"] = wall_now_ms();
		current_activity_period_["activation_reason"] = "history_reset_while_active";
		current_activity_period_["mode"] = config_.mode;
		current_activity_period_["device"] = device_;
		current_activity_period_["source_ipv4"] = source_ipv4_;
		current_activity_period_["gateway_ipv4"] = gateway_ipv4_;
		period_requests_start_ = period_responses_start_ = period_timeouts_start_ = period_errors_start_ = requests_sent_;
		period_cycles_completed_start_ = cycles_completed_;
		period_cycles_successful_start_ = cycles_successful_;
		period_cycles_partial_start_ = cycles_partial_;
		period_cycles_failed_start_ = cycles_failed_;
		period_outages_ = 0;
	}
	error.clear();
	return true;
}

void ArpKeepalive::write_log_record(const JSON& record, const std::string& path, int max_bytes) {
	const std::string current = record.dump_minified() + "\n";
	const std::string backup = path + ".1";
	const std::size_t limit = static_cast<std::size_t>(std::clamp(max_bytes, 8192, 4194304));
	if (current.size() > limit / 2) return;
	struct stat st{};
	if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
		static_cast<std::size_t>(st.st_size) + current.size() > limit / 2) {
		unlink(backup.c_str());
		if (rename(path.c_str(), backup.c_str()) < 0 && errno != ENOENT)
			return;
	}
	int fd = open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return;
	struct stat current_stat{};
	if (fstat(fd, &current_stat) < 0 || !S_ISREG(current_stat.st_mode) ||
		(static_cast<std::size_t>(current_stat.st_size) + current.size() > limit / 2 && current_stat.st_size > 0)) {
		::close(fd);
		return;
	}
	(void)fchmod(fd, 0600);
	std::size_t offset = 0;
	while (offset < current.size()) {
		ssize_t written = write(fd, current.data() + offset, current.size() - offset);
		if (written < 0 && errno == EINTR) continue;
		if (written <= 0) break;
		offset += static_cast<std::size_t>(written);
	}
	::close(fd);
	if (offset != current.size())
		return;
}

void ArpKeepalive::log_record(const JSON& record, bool anomaly) {
	// Off suppresses routine successful probes, not lifecycle and fault evidence.
	if ((config_.log_level == "off" && !anomaly) ||
		(config_.log_level == "anomalies" && !anomaly))
		return;
	const std::string encoded = record.dump_minified();
	if (encoded.size() > 65536) return;
	{
		std::lock_guard<std::mutex> guard(log_mutex_);
		recent_log_.push_back(record);
		while (recent_log_.size() > 512) recent_log_.pop_front();
		if (!path_valid(config_.log_path)) return;
		if (log_queue_.size() >= 256 || log_queue_bytes_ + encoded.size() > 1048576) {
			++log_dropped_;
			return;
		}
		log_queue_.push_back({ record, config_.log_path, config_.log_max_bytes, encoded.size() });
		log_queue_bytes_ += encoded.size();
	}
	log_condition_.notify_one();
}

void ArpKeepalive::log_transition(const std::string& event, const std::string& reason,
		std::int64_t wall_ms, const JSON& original) {
	JSON record;
	record["event"] = event;
	record["time_ms"] = wall_ms;
	record["mode"] = config_.mode;
	record["reason"] = reason;
	if (!previous_configured_mode_.empty()) {
		record["previous_mode"] = previous_configured_mode_;
		record["new_mode"] = config_.mode;
	}
	if (!device_.empty()) record["device"] = device_;
	if (!source_ipv4_.empty()) record["source_ipv4"] = source_ipv4_;
	if (!gateway_ipv4_.empty()) record["gateway_ipv4"] = gateway_ipv4_;
	if (original.type() != JSON::NULLPTR) record["original_diagnosis"] = original;
	log_record(record, true);
}

void ArpKeepalive::set_active(bool active, const std::string& reason,
		const JSON& original, Clock::time_point now, std::int64_t wall_ms) {
	if (active == active_)
		return;
	active_ = active;
	if (active_) {
		state_ = "active";
		state_reason_ = reason;
		last_activation_reason_ = reason;
		enabled_at_ms_ = wall_ms;
		enabled_at_ = static_cast<std::time_t>(wall_ms / 1000);
		current_activity_period_ = JSON::Object();
		// Match BusyBox arping: start every activity with broadcast and use a
		// unicast target only after receiving a valid ARP reply in this period.
		observed_mac_.clear();
		cycle_active_ = false;
		cycle_attempted_ = cycle_completed_ = 0;
		cycle_records_.clear();
		current_activity_period_["started_at_ms"] = wall_ms;
		current_activity_period_["activation_reason"] = reason;
		current_activity_period_["mode"] = config_.mode;
		current_activity_period_["device"] = device_;
		current_activity_period_["source_ipv4"] = source_ipv4_;
		current_activity_period_["gateway_ipv4"] = gateway_ipv4_;
		if (original.contains("outage_id")) current_activity_period_["trigger_outage_id"] = original["outage_id"];
		if (original.contains("diagnosis")) current_activity_period_["trigger_diagnosis"] = original["diagnosis"];
		period_requests_start_ = requests_sent_;
		period_responses_start_ = responses_received_;
		period_timeouts_start_ = timeouts_;
		period_errors_start_ = errors_;
		period_outages_ = 0;
		period_cycles_completed_start_ = cycles_completed_;
		period_cycles_successful_start_ = cycles_successful_;
		period_cycles_partial_start_ = cycles_partial_;
		period_cycles_failed_start_ = cycles_failed_;
		next_send_ = now;
		log_transition("activated", reason, wall_ms, original);
		if (incident_active_) {
			incident_["keepalive_activated_at_ms"] = wall_ms;
			incident_["keepalive_activation_reason"] = reason;
		}
	} else {
		interrupt_cycle(reason, wall_ms);
		state_ = applicable_ ? "inactive" : "not_applicable";
		state_reason_ = reason;
		cycle_active_ = false; cycle_records_.clear();
		disabled_at_ms_ = wall_ms;
		disabled_at_ = static_cast<std::time_t>(wall_ms / 1000);
		current_activity_period_["ended_at_ms"] = wall_ms;
		current_activity_period_["deactivation_reason"] = reason;
		current_activity_period_["requests_sent"] = requests_sent_ - period_requests_start_;
		current_activity_period_["responses_received"] = responses_received_ - period_responses_start_;
		current_activity_period_["timeouts"] = timeouts_ - period_timeouts_start_;
		current_activity_period_["errors"] = errors_ - period_errors_start_;
		current_activity_period_["new_outages"] = period_outages_;
		current_activity_period_["cycles_completed"] = cycles_completed_ - period_cycles_completed_start_;
		current_activity_period_["cycles_successful"] = cycles_successful_ - period_cycles_successful_start_;
		current_activity_period_["cycles_partial"] = cycles_partial_ - period_cycles_partial_start_;
		current_activity_period_["cycles_failed"] = cycles_failed_ - period_cycles_failed_start_;
		activity_periods_.append(current_activity_period_);
		while (activity_periods_.size() > 128) activity_periods_.erase(0);
		log_transition("deactivated", reason, wall_ms);
		finalize_incident(reason, wall_ms);
		close_socket();
	}
}

void ArpKeepalive::configure(const ArpKeepaliveConfig& config, const std::string& device,
		const std::string& source_ipv4, const std::string& gateway_ipv4,
		const std::string& neighbor_mac, bool link_eligible, bool automatic_trigger,
		const std::string& activation_reason, const JSON& original_diagnosis,
		Clock::time_point now, std::int64_t wall_ms) {
	ArpKeepaliveConfig next = config;
	const std::string old_mode = config_.mode;
	if (next.mode != "disabled" && next.mode != "automatic" && next.mode != "always")
		next.mode = "disabled";
	if (next.log_level != "off" && next.log_level != "anomalies" && next.log_level != "full")
		next.log_level = "anomalies";
	next.interval_seconds = std::clamp(next.interval_seconds, 1, 3600);
	next.automatic_hold_seconds = std::clamp(next.automatic_hold_seconds, 60, 86400);
	next.log_max_bytes = std::clamp(next.log_max_bytes, 8192, 1048576);
	next.slow_threshold_ms = std::clamp(next.slow_threshold_ms, 10, 10000);
	next.requests_per_cycle = std::clamp(next.requests_per_cycle, 1, 5);
	const bool changed_target = device != device_ || source_ipv4 != source_ipv4_ || gateway_ipv4 != gateway_ipv4_;
	const bool changed_cycle_size = next.requests_per_cycle != config_.requests_per_cycle;
	const std::string old_device = device_, old_source = source_ipv4_, old_gateway = gateway_ipv4_;
	if (active_ && changed_cycle_size) {
		interrupt_cycle("requests per cycle changed", wall_ms);
		next_send_ = now;
	}
	config_ = std::move(next);
	device_ = device;
	source_ipv4_ = source_ipv4;
	gateway_ipv4_ = gateway_ipv4;
	neighbor_mac_ = neighbor_mac;
	link_eligible_ = link_eligible;
	if (changed_target) {
		// Neighbour-cache state is not a fresh ARP response for this activity.
		// Learn unicast destinations only from a validated reply on our socket.
		observed_mac_.clear();
		if (active_) {
			interrupt_cycle("ARP target changed", wall_ms);
			close_socket();
			cycle_active_ = false;
			cycle_records_.clear();
		}
		if (!old_device.empty() && (old_device != device_ || old_source != source_ipv4_ || old_gateway != gateway_ipv4_))
			log_transition("target_changed", "WAN device, source address, or gateway changed", wall_ms);
	}
	const bool new_incident = automatic_trigger && (config_.mode == "automatic" || config_.mode == "always") &&
		begin_incident(activation_reason.empty() ? "gateway_unreachable" : activation_reason,
			original_diagnosis, wall_ms);
	if (new_incident && config_.mode == "automatic")
		automatic_until_ = now + std::chrono::seconds(config_.automatic_hold_seconds);
	if (new_incident && active_ && config_.mode == "automatic") {
		last_activation_reason_ = activation_reason.empty() ? "confirmed diagnostic outage" : activation_reason;
		state_reason_ = last_activation_reason_;
		current_activity_period_["last_hold_renewed_at_ms"] = wall_ms;
		current_activity_period_["last_hold_renewal_reason"] = last_activation_reason_;
		current_activity_period_["automatic_hold_seconds"] = config_.automatic_hold_seconds;
		JSON renewal; renewal["event"] = "maintenance_extended"; renewal["time_ms"] = wall_ms;
		renewal["mode"] = config_.mode; renewal["reason"] = last_activation_reason_;
		renewal["automatic_hold_seconds"] = config_.automatic_hold_seconds;
		renewal["device"] = device_; renewal["source_ipv4"] = source_ipv4_; renewal["gateway_ipv4"] = gateway_ipv4_;
		renewal["original_diagnosis"] = original_diagnosis;
		log_record(renewal, true);
	}
	const bool mode_changed = old_mode != config_.mode;
	if (active_ && mode_changed) {
		previous_configured_mode_ = old_mode;
		set_active(false, config_.mode == "disabled" ? "configuration_disabled" : "configuration_mode_changed",
			JSON(), now, wall_ms);
		previous_configured_mode_.clear();
	}
	const bool desired = config_.mode == "always" ||
		(config_.mode == "automatic" && automatic_until_ != Clock::time_point{} && now < automatic_until_);
	if (config_.mode == "disabled") {
		if (active_)
			set_active(false, "configuration_disabled", original_diagnosis, now, wall_ms);
		applicable_ = false;
		state_ = "disabled";
		state_reason_ = "disabled by configuration";
		return;
	}
	if (!desired) {
		applicable_ = link_eligible_;
		if (active_)
			set_active(false, mode_changed ? "configuration_mode_changed" : "automatic_maintenance_expired", JSON(), now, wall_ms);
		else {
			state_ = link_eligible_ ? "inactive" : "not_applicable";
			state_reason_ = link_eligible_ ? "waiting for a confirmed gateway outage" : "no eligible Ethernet WAN IPv4 gateway";
		}
		return;
	}
	if (!link_eligible_ || device_.empty() || source_ipv4_.empty() || gateway_ipv4_.empty()) {
		applicable_ = false;
		if (active_)
			set_active(false, "WAN link is not ARP-capable", JSON(), now, wall_ms);
		state_ = "not_applicable";
		state_reason_ = "WAN interface has no eligible Ethernet IPv4 gateway (for example PPP)";
		return;
	}
	applicable_ = true;
	// Retry a previously failed open even when the WAN tuple did not change.
	// Otherwise the next configuration pass could mark the keepalive active
	// with fd_ still closed, silently sending no packets.
	if (fd_ < 0) {
		if (!open_socket()) {
			state_ = "error";
			state_reason_ = last_error_;
			if (active_) set_active(false, "raw ARP socket unavailable", JSON(), now, wall_ms);
			return;
		}
	}
	if (!active_)
		set_active(true, config_.mode == "always" ? "always" : activation_reason, original_diagnosis, now, wall_ms);
	state_ = active_ ? "active" : state_;
	state_reason_ = active_ ? last_activation_reason_ : state_reason_;
}

void ArpKeepalive::send_query(Clock::time_point now, std::int64_t wall_ms) {
	if (fd_ < 0 || pending_.valid || !cycle_active_ || cycle_attempted_ >= config_.requests_per_cycle)
		return;
	const int cycle_index = cycle_attempted_ + 1;
	in_addr source{}, target{};
	if (inet_pton(AF_INET, source_ipv4_.c_str(), &source) != 1 || inet_pton(AF_INET, gateway_ipv4_.c_str(), &target) != 1) {
		last_error_ = "invalid IPv4 source or gateway address";
		++errors_;
		JSON record; record["event"] = "arp_query"; record["result"] = "send_error";
		record["error"] = last_error_; record["mode"] = config_.mode;
		record["device"] = device_; record["source_ipv4"] = source_ipv4_; record["gateway_ipv4"] = gateway_ipv4_;
		record["cycle_id"] = cycle_id_; record["cycle_index"] = cycle_index;
		record["requests_expected"] = config_.requests_per_cycle;
		++cycle_attempted_; ++cycle_completed_; ++cycle_errors_;
		record_cycle_result(record, true, now, wall_ms);
		next_send_ = cycle_attempted_ < config_.requests_per_cycle ? now + std::chrono::milliseconds(100) : now;
		if (cycle_attempted_ >= config_.requests_per_cycle) finish_cycle(now, wall_ms);
		return;
	}
	std::array<unsigned char, ethernet_arp_size> packet{};
	auto* destination = const_cast<unsigned char*>(broadcast_mac);
	std::string query_type = "broadcast";
	unsigned char unicast[6]{};
	if (parse_mac(observed_mac_, unicast) && (unicast[0] & 1) == 0 &&
		std::memcmp(unicast, broadcast_mac, 6) != 0) {
		std::memcpy(packet.data(), unicast, 6);
		destination = unicast;
		query_type = "unicast";
	} else {
		std::memcpy(packet.data(), destination, 6);
	}
	unsigned char local[6]{};
	if (!parse_mac(local_mac_, local)) {
		++errors_;
		last_error_ = "invalid local Ethernet address";
		JSON record; record["event"] = "arp_query"; record["result"] = "send_error";
		record["error"] = last_error_; record["mode"] = config_.mode;
		record["device"] = device_; record["source_ipv4"] = source_ipv4_; record["gateway_ipv4"] = gateway_ipv4_;
		record["cycle_id"] = cycle_id_; record["cycle_index"] = cycle_index;
		record["requests_expected"] = config_.requests_per_cycle;
		++cycle_attempted_; ++cycle_completed_; ++cycle_errors_;
		record_cycle_result(record, true, now, wall_ms);
		next_send_ = cycle_attempted_ < config_.requests_per_cycle ? now + std::chrono::milliseconds(100) : now;
		if (cycle_attempted_ >= config_.requests_per_cycle) finish_cycle(now, wall_ms);
		return;
	}
	std::memcpy(packet.data() + 6, local, 6);
	packet[12] = 0x08; packet[13] = 0x06;
	unsigned char* arp = packet.data() + ethernet_header_size;
	arp[0] = 0x00; arp[1] = 0x01;	// Ethernet hardware
	arp[2] = 0x08; arp[3] = 0x00;	// IPv4 protocol
	arp[4] = 6; arp[5] = 4;
	arp[6] = 0; arp[7] = 1;			// ARP request
	std::memcpy(arp + 8, local, 6);
	std::memcpy(arp + 14, &source.s_addr, 4);
	if (query_type == "unicast")
		std::memcpy(arp + 18, destination, 6);
	else
		std::memcpy(arp + 18, broadcast_mac, 6);
	std::memcpy(arp + 24, &target.s_addr, 4);
	sockaddr_ll peer{};
	peer.sll_family = AF_PACKET;
	peer.sll_protocol = htons(ETH_P_ARP);
	peer.sll_ifindex = static_cast<int>(ifindex_);
	peer.sll_halen = 6;
	std::memcpy(peer.sll_addr, destination, 6);
	const auto send_steady = Clock::now();
	const auto send_realtime_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
	ssize_t sent = sendto(fd_, packet.data(), packet.size(), 0,
		reinterpret_cast<sockaddr*>(&peer), sizeof(peer));
	if (sent != static_cast<ssize_t>(packet.size())) {
		const int error = sent < 0 ? errno : EIO;
		last_error_ = std::strerror(error);
		++errors_;
		JSON record; record["event"] = "send_error"; record["time_ms"] = wall_ms;
		record["error"] = last_error_; record["error_code"] = error; record["device"] = device_;
		record["source_ipv4"] = source_ipv4_; record["gateway_ipv4"] = gateway_ipv4_;
		record["query_type"] = query_type; record["mode"] = config_.mode;
		record["cycle_id"] = cycle_id_; record["cycle_index"] = cycle_index;
		record["requests_expected"] = config_.requests_per_cycle;
		++cycle_attempted_; ++cycle_completed_; ++cycle_errors_;
		record_cycle_result(record, true, now, wall_ms);
		next_send_ = cycle_attempted_ < config_.requests_per_cycle ? now + std::chrono::milliseconds(100) : now;
		if (cycle_attempted_ >= config_.requests_per_cycle) finish_cycle(now, wall_ms);
		return;
	}
	++cycle_attempted_;
	++cycle_requests_sent_;
	++requests_sent_;
	last_request_sent_at_ms_ = send_realtime_ns / 1000000;
	++sequence_;
	pending_.valid = true;
	pending_.sequence = sequence_;
	pending_.cycle_id = cycle_id_;
	pending_.cycle_index = cycle_index;
		pending_.cycle_expected = config_.requests_per_cycle;
	pending_.sent_at = send_steady;
	pending_.sent_wall_ms = send_realtime_ns / 1000000;
	pending_.sent_realtime_ns = send_realtime_ns;
	pending_.query_type = query_type;
	next_send_ = cycle_attempted_ < config_.requests_per_cycle ? now + std::chrono::milliseconds(100) : now;
	if (incident_active_ && !incident_.contains("first_arp_query_sent_at_ms"))
		incident_["first_arp_query_sent_at_ms"] = send_realtime_ns / 1000000;
}

void ArpKeepalive::finish_pending(const std::string& result, int error, const std::string& mac,
		Clock::time_point now, std::int64_t wall_ms, std::int64_t kernel_rx_realtime_ns) {
	if (!pending_.valid)
		return;
	long long elapsed = std::max<long long>(0,
		std::chrono::duration_cast<std::chrono::milliseconds>(now - pending_.sent_at).count());
	const bool kernel_timestamp = result == "reply" && kernel_rx_realtime_ns > 0 && pending_.sent_realtime_ns > 0 &&
		kernel_rx_realtime_ns >= pending_.sent_realtime_ns &&
		kernel_rx_realtime_ns - pending_.sent_realtime_ns <= std::chrono::duration_cast<std::chrono::nanoseconds>(reply_timeout).count();
	if (kernel_timestamp) elapsed = (kernel_rx_realtime_ns - pending_.sent_realtime_ns) / 1000000;
	if (kernel_timestamp) wall_ms = kernel_rx_realtime_ns / 1000000;
	JSON record;
	record["event"] = "arp_query";
	record["sequence"] = pending_.sequence;
	record["cycle_id"] = pending_.cycle_id;
	record["cycle_index"] = pending_.cycle_index;
	record["requests_expected"] = pending_.cycle_expected;
	record["sent_at_ms"] = pending_.sent_wall_ms;
	record["response_at_ms"] = result == "reply" ? wall_ms : 0;
	record["rtt_ms"] = result == "reply" ? elapsed : -1;
	record["result"] = result;
	if (error) { record["error_code"] = error; record["error"] = std::strerror(error); }
	record["device"] = device_;
	record["source_ipv4"] = source_ipv4_;
	record["gateway_ipv4"] = gateway_ipv4_;
	record["query_type"] = pending_.query_type;
	record["mode"] = config_.mode;
	record["rtt_clock"] = kernel_timestamp ? "kernel_receive_timestamp" : "monotonic_poll_fallback";
	if (!mac.empty()) record["reply_mac"] = mac;
	if (result == "reply") {
		// Prefer the kernel RX timestamp. The 50 ms daemon maintenance cadence
		// must not be added to packet RTT. Fall back only if ancillary data was
		// unavailable, and expose that source in the record.
		if (error == 0) {
			const auto kernel_rx_ns = static_cast<std::int64_t>(error);
			(void)kernel_rx_ns;
		}
		last_valid_response_at_ms_ = wall_ms;
		++responses_received_;
		++rtt_count_;
		rtt_total_ms_ += elapsed;
		rtt_samples_ms_.push_back(elapsed);
		while (rtt_samples_ms_.size() > 512) rtt_samples_ms_.pop_front();
		last_rtt_ms_ = elapsed;
		max_rtt_ms_ = std::max(max_rtt_ms_, elapsed);
		if (!observed_mac_.empty() && observed_mac_ != mac) {
			++mac_changes_;
			JSON change = record; change["event"] = "gateway_mac_changed";
			change["previous_mac"] = observed_mac_;
			log_record(change, true);
		}
		observed_mac_ = mac;
		if (incident_active_ && !incident_.contains("first_valid_arp_reply_at_ms"))
			incident_["first_valid_arp_reply_at_ms"] = wall_ms;
		if (incident_active_ && !incident_.contains("gateway_arp_reachable_again_at_ms"))
			incident_["gateway_arp_reachable_again_at_ms"] = wall_ms;
		++cycle_replies_;
		cycle_rtt_total_ms_ += elapsed;
		cycle_min_rtt_ms_ = cycle_min_rtt_ms_ < 0 ? elapsed : std::min(cycle_min_rtt_ms_, elapsed);
		cycle_max_rtt_ms_ = std::max(cycle_max_rtt_ms_, elapsed);
		++cycle_completed_;
		record_cycle_result(record, elapsed > config_.slow_threshold_ms, now, wall_ms);
	} else if (result == "timeout") {
		++timeouts_;
		++cycle_timeouts_;
		++cycle_completed_;
		last_error_ = "ARP reply timeout";
		record_cycle_result(record, true, now, wall_ms);
		// A learned peer may have changed address while we were probing.
		// Retry discovery with broadcast after a unicast timeout.
		if (pending_.query_type == "unicast") observed_mac_.clear();
	} else {
		++errors_;
		++cycle_errors_;
		++cycle_completed_;
		last_error_ = error ? std::strerror(error) : result;
		record_cycle_result(record, true, now, wall_ms);
	}
	pending_ = Pending{};
	if (cycle_completed_ >= config_.requests_per_cycle)
		finish_cycle(now, wall_ms);
	else
		next_send_ = now + std::chrono::milliseconds(100);
}

void ArpKeepalive::record_cycle_result(const JSON& record, bool anomaly, Clock::time_point now, std::int64_t wall_ms) {
	cycle_anomaly_ = cycle_anomaly_ || anomaly;
	cycle_records_.push_back(record);
	if (config_.log_level == "full")
		log_record(record, true);
	(void)now; (void)wall_ms;
}

void ArpKeepalive::finish_cycle(Clock::time_point now, std::int64_t wall_ms) {
	if (!cycle_active_ || cycle_completed_ < config_.requests_per_cycle)
		return;
	++cycles_completed_;
	if (cycle_replies_ == static_cast<std::uint64_t>(config_.requests_per_cycle) && cycle_errors_ == 0 && cycle_timeouts_ == 0)
		++cycles_successful_;
	else if (cycle_replies_ > 0)
		++cycles_partial_;
	else
		++cycles_failed_;
	if (config_.log_level == "anomalies" && cycle_anomaly_) {
		for (auto& record : cycle_records_)
			log_record(record, true);
	}
	JSON summary; summary["event"] = "arp_cycle"; summary["cycle_id"] = cycle_id_;
	summary["started_at_ms"] = cycle_started_wall_ms_;
	summary["ended_at_ms"] = wall_ms;
	summary["requests_expected"] = config_.requests_per_cycle; summary["requests_attempted"] = cycle_attempted_;
	summary["requests_sent"] = cycle_requests_sent_;
	summary["replies"] = cycle_replies_; summary["timeouts"] = cycle_timeouts_; summary["errors"] = cycle_errors_;
	summary["minimum_rtt_ms"] = cycle_min_rtt_ms_;
	summary["average_rtt_ms"] = cycle_replies_ ? static_cast<double>(cycle_rtt_total_ms_ / cycle_replies_) : -1.0;
	summary["maximum_rtt_ms"] = cycle_max_rtt_ms_;
	summary["result"] = cycle_replies_ == static_cast<std::uint64_t>(config_.requests_per_cycle) && !cycle_errors_ && !cycle_timeouts_ ? "success" :
		(cycle_replies_ ? "partial" : "failed");
	if (config_.log_level == "anomalies" && cycle_anomaly_) log_record(summary, true);
	cycle_active_ = false;
	cycle_records_.clear();
	const auto scheduled = cycle_started_ + std::chrono::seconds(config_.interval_seconds);
	next_send_ = scheduled > now ? scheduled : now + std::chrono::seconds(config_.interval_seconds);
	(void)wall_ms;
}

void ArpKeepalive::interrupt_cycle(const std::string& reason, std::int64_t wall_ms) {
	if (!cycle_active_)
		return;
	if (cycle_attempted_ > 0) {
		JSON record; record["event"] = "arp_cycle_interrupted"; record["cycle_id"] = cycle_id_;
		record["started_at_ms"] = cycle_started_wall_ms_; record["ended_at_ms"] = wall_ms;
		record["requests_expected"] = config_.requests_per_cycle; record["requests_attempted"] = cycle_attempted_;
		record["requests_sent"] = cycle_requests_sent_; record["replies"] = cycle_replies_;
		record["timeouts"] = cycle_timeouts_; record["errors"] = cycle_errors_;
		record["minimum_rtt_ms"] = cycle_min_rtt_ms_;
		record["average_rtt_ms"] = cycle_replies_ ? static_cast<double>(cycle_rtt_total_ms_ / cycle_replies_) : -1.0;
		record["maximum_rtt_ms"] = cycle_max_rtt_ms_; record["result"] = "interrupted";
		record["reason"] = reason; record["device"] = device_; record["source_ipv4"] = source_ipv4_;
		record["gateway_ipv4"] = gateway_ipv4_; record["mode"] = config_.mode;
		log_record(record, true);
	}
	// An interrupted request is neither a timeout nor allowed to block a later
	// cycle after reactivation or a target/configuration change.
	pending_ = Pending{};
	cycle_active_ = false;
	cycle_records_.clear();
}

void ArpKeepalive::receive_replies(Clock::time_point now, std::int64_t wall_ms) {
	if (fd_ < 0)
		return;
	for (;;) {
		std::array<unsigned char, 2048> packet{};
		sockaddr_ll source{};
		socklen_t source_length = sizeof(source);
		iovec iov{packet.data(), packet.size()};
		alignas(cmsghdr) char control[CMSG_SPACE(sizeof(timespec))]{};
		msghdr message{};
		message.msg_name = &source; message.msg_namelen = source_length;
		message.msg_iov = &iov; message.msg_iovlen = 1;
		message.msg_control = control; message.msg_controllen = sizeof(control);
		ssize_t length = recvmsg(fd_, &message, MSG_DONTWAIT);
		if (length < 0) {
			if (errno == EINTR) continue;
			if (errno != EAGAIN && errno != EWOULDBLOCK) {
				last_error_ = std::strerror(errno);
				++errors_;
			}
			break;
		}
		if (!pending_.valid || source.sll_ifindex != static_cast<int>(ifindex_) ||
			source.sll_pkttype == PACKET_OUTGOING || static_cast<std::size_t>(length) < ethernet_arp_size)
			continue;
		if (packet[12] != 0x08 || packet[13] != 0x06)
			continue;
		const unsigned char* arp = packet.data() + ethernet_header_size;
		if (arp[0] != 0 || arp[1] != 1 || arp[2] != 0x08 || arp[3] != 0 || arp[4] != 6 || arp[5] != 4 || arp[6] != 0 || arp[7] != 2)
			continue;
		in_addr sender{}, target{};
		std::memcpy(&sender.s_addr, arp + 14, 4);
		std::memcpy(&target.s_addr, arp + 24, 4);
		in_addr expected_sender{}, expected_target{};
		if (inet_pton(AF_INET, gateway_ipv4_.c_str(), &expected_sender) != 1 ||
			inet_pton(AF_INET, source_ipv4_.c_str(), &expected_target) != 1 ||
			sender.s_addr != expected_sender.s_addr || target.s_addr != expected_target.s_addr)
			continue;
		unsigned char local[6]{};
		if (!parse_mac(local_mac_, local) || std::memcmp(arp + 18, local, 6) != 0 ||
			std::memcmp(packet.data() + 6, arp + 8, 6) != 0)
			continue;
		std::int64_t rx_timestamp_ns = 0;
		for (cmsghdr* cmsg = CMSG_FIRSTHDR(&message); cmsg; cmsg = CMSG_NXTHDR(&message, cmsg)) {
			if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SO_TIMESTAMPNS &&
				cmsg->cmsg_len >= CMSG_LEN(sizeof(timespec))) {
				timespec stamp{}; std::memcpy(&stamp, CMSG_DATA(cmsg), sizeof(stamp));
				rx_timestamp_ns = static_cast<std::int64_t>(stamp.tv_sec) * 1000000000LL + stamp.tv_nsec;
				break;
			}
		}
		finish_pending("reply", 0, mac_string(arp + 8), now, wall_ms, rx_timestamp_ns);
	}
	if (pending_.valid && now - pending_.sent_at >= reply_timeout)
		finish_pending("timeout", ETIMEDOUT, "", now, wall_ms);
}

void ArpKeepalive::tick(Clock::time_point now, std::int64_t wall_ms) {
	if (!active_)
		return;
	receive_replies(now, wall_ms);
	if (!active_ || pending_.valid || now < next_send_)
		return;
	if (!cycle_active_) {
		cycle_active_ = true;
		cycle_started_ = now;
		cycle_started_wall_ms_ = wall_ms;
		cycle_id_ = std::max(cycle_id_ + 1, static_cast<std::uint64_t>(std::max<std::int64_t>(wall_ms, 0)) * 1000);
		cycle_attempted_ = cycle_completed_ = 0;
		cycle_replies_ = cycle_timeouts_ = cycle_errors_ = cycle_requests_sent_ = 0;
		cycle_rtt_total_ms_ = 0; cycle_min_rtt_ms_ = cycle_max_rtt_ms_ = -1;
		cycle_anomaly_ = false;
		cycle_records_.clear();
	}
	if (cycle_attempted_ < config_.requests_per_cycle)
		send_query(now, wall_ms);
}

void ArpKeepalive::observe_diagnosis(bool gateway_reachable, bool internet_reachable,
		std::int64_t wall_ms) {
	if (!incident_active_)
		return;
	if (gateway_reachable && !gateway_recovered_) {
		gateway_recovered_ = true;
		incident_["gateway_reachable_again_at_ms"] = wall_ms;
	}
	if (internet_reachable && !internet_recovered_) {
		internet_recovered_ = true;
		incident_["internet_recovered_at_ms"] = wall_ms;
		if (active_)
			++recoveries_after_activation_;
		incident_["resolution_reason"] = "internet_recovered";
		incident_history_.append(incident_);
		while (incident_history_.size() > 32) incident_history_.erase(0);
		incident_active_ = false;
		incident_ = JSON::Object();
		gateway_recovered_ = false;
		internet_recovered_ = false;
	}
}

void ArpKeepalive::observe_outage(std::uint64_t outage_id, const std::string& diagnosis,
		std::int64_t wall_ms) {
	const bool is_trigger = incident_active_ && !incident_.contains("outage_id");
	if (incident_active_ && !incident_.contains("outage_id")) {
		incident_["outage_id"] = static_cast<unsigned long long>(outage_id);
		incident_["diagnosis"] = diagnosis;
		incident_["detected_at_ms"] = wall_ms;
	}
	if (active_ && current_activity_period_.type() == JSON::OBJECT && !is_trigger)
		++period_outages_;
	if (active_ && current_activity_period_.type() == JSON::OBJECT && !current_activity_period_.contains("trigger_outage_id")) {
		current_activity_period_["trigger_outage_id"] = static_cast<unsigned long long>(outage_id);
		current_activity_period_["trigger_diagnosis"] = diagnosis;
	}
}

JSON ArpKeepalive::status(Clock::time_point now) const {
	JSON result;
	result["mode"] = config_.mode;
	result["configured_mode"] = config_.mode;
	result["state"] = state_;
	result["active"] = active_;
	result["applicable"] = applicable_;
	result["reason"] = state_reason_;
	result["device"] = device_;
	result["source_ipv4"] = source_ipv4_;
	result["gateway_ipv4"] = gateway_ipv4_;
	result["gateway_mac"] = observed_mac_.empty() ? neighbor_mac_ : observed_mac_;
	result["interval_seconds"] = config_.interval_seconds;
	result["requests_per_cycle"] = config_.requests_per_cycle;
	result["cycle_active"] = cycle_active_;
	result["cycle_id"] = cycle_active_ ? cycle_id_ : 0;
	result["cycles_completed"] = cycles_completed_;
	result["cycles_successful"] = cycles_successful_;
	result["cycles_partial"] = cycles_partial_;
	result["cycles_failed"] = cycles_failed_;
	result["cycle_replies"] = cycle_replies_;
	result["cycle_timeouts"] = cycle_timeouts_;
	result["cycle_errors"] = cycle_errors_;
	result["cycle_requests_sent"] = cycle_requests_sent_;
	result["cycle_minimum_rtt_ms"] = cycle_min_rtt_ms_;
	result["cycle_average_rtt_ms"] = cycle_replies_ ? static_cast<double>(cycle_rtt_total_ms_ / cycle_replies_) : -1.0;
	result["cycle_maximum_rtt_ms"] = cycle_max_rtt_ms_;
	result["automatic_hold_seconds"] = config_.automatic_hold_seconds;
	result["automatic_remaining_seconds"] = automatic_until_ > now ?
		static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(automatic_until_ - now).count()) : 0;
	result["log_level"] = config_.log_level;
	result["log_path"] = config_.log_path;
	result["log_max_bytes"] = config_.log_max_bytes;
	result["slow_threshold_ms"] = config_.slow_threshold_ms;
	result["requests_sent"] = requests_sent_;
	result["responses_received"] = responses_received_;
	result["timeouts"] = timeouts_;
	result["errors"] = errors_;
	result["gateway_mac_changes"] = mac_changes_;
	result["last_rtt_ms"] = last_rtt_ms_;
	result["average_rtt_ms"] = rtt_count_ ? static_cast<double>(rtt_total_ms_ / rtt_count_) : -1.0;
	std::vector<long long> sorted_rtt(rtt_samples_ms_.begin(), rtt_samples_ms_.end());
	std::sort(sorted_rtt.begin(), sorted_rtt.end());
	result["rtt_sample_count"] = static_cast<unsigned long long>(rtt_count_);
	result["rtt_window_samples"] = static_cast<unsigned long long>(sorted_rtt.size());
	result["minimum_rtt_ms"] = sorted_rtt.empty() ? -1 : sorted_rtt.front();
	result["median_rtt_ms"] = sorted_rtt.empty() ? -1 : (sorted_rtt.size() % 2 ? sorted_rtt[sorted_rtt.size()/2] :
		(sorted_rtt[sorted_rtt.size()/2-1] + sorted_rtt[sorted_rtt.size()/2]) / 2.0);
	result["p95_rtt_ms"] = sorted_rtt.empty() ? -1 : sorted_rtt[static_cast<std::size_t>(std::ceil(sorted_rtt.size()*0.95))-1];
	result["rtt_window_limit"] = 512;
	result["maximum_rtt_ms"] = max_rtt_ms_;
	result["enabled_at"] = static_cast<long long>(enabled_at_);
	result["enabled_at_ms"] = enabled_at_ms_;
	result["last_activation_reason"] = last_activation_reason_;
	if (active_) result["activation_reason"] = last_activation_reason_;
	result["last_request_sent_at_ms"] = last_request_sent_at_ms_;
	result["last_valid_response_at_ms"] = last_valid_response_at_ms_;
	result["disabled_at"] = static_cast<long long>(disabled_at_);
	result["disabled_at_ms"] = disabled_at_ms_;
	result["outages_before_activation"] = outages_before_active_;
	result["outages_during_keepalive"] = outages_while_active_;
	result["recoveries_after_activation"] = recoveries_after_activation_;
	result["last_error"] = last_error_;
	result["activity_periods"] = activity_periods_;
	if (active_) {
		JSON current = current_activity_period_;
		current["requests_sent"] = requests_sent_ - period_requests_start_;
		current["responses_received"] = responses_received_ - period_responses_start_;
		current["timeouts"] = timeouts_ - period_timeouts_start_;
		current["errors"] = errors_ - period_errors_start_;
		current["new_outages"] = period_outages_;
		current["cycles_completed"] = cycles_completed_ - period_cycles_completed_start_;
		current["cycles_successful"] = cycles_successful_ - period_cycles_successful_start_;
		current["cycles_partial"] = cycles_partial_ - period_cycles_partial_start_;
		current["cycles_failed"] = cycles_failed_ - period_cycles_failed_start_;
		current["active"] = true;
		result["current_activity_period"] = current;
	}
	result["incidents"] = incident_history_;
	if (incident_active_) result["current_incident"] = incident_;
	return result;
}

JSON ArpKeepalive::log() const {
	std::vector<JSON> records;
	std::vector<std::string> seen;
	const std::string backup = config_.log_path + ".1";
	for (const auto& path : { backup, config_.log_path }) {
		if (!path_valid(path)) continue;
		int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
		if (fd < 0) continue;
		struct stat st{};
		if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > config_.log_max_bytes) {
			::close(fd);
			continue;
		}
		std::string data(static_cast<std::size_t>(st.st_size), '\0');
		std::size_t used = 0;
		while (used < data.size()) {
			ssize_t got = read(fd, &data[used], data.size() - used);
			if (got < 0 && errno == EINTR) continue;
			if (got <= 0) break;
			used += static_cast<std::size_t>(got);
		}
		::close(fd);
		data.resize(used);
		std::istringstream lines(data);
		std::string line;
		while (std::getline(lines, line)) {
			try {
				JSON record=JSON::parse(line); auto encoded=record.dump_minified();
				if(std::find(seen.begin(),seen.end(),encoded)==seen.end()){seen.push_back(encoded);records.push_back(std::move(record));}
			} catch (...) {}
		}
	}
	{
		std::lock_guard<std::mutex> guard(log_mutex_);
		for(const auto& record:recent_log_) {
			auto encoded=record.dump_minified();
			if(std::find(seen.begin(),seen.end(),encoded)==seen.end()){seen.push_back(encoded);records.push_back(record);}
		}
	}
	JSON result;
	result["records"] = JSON(records);
	{
		std::lock_guard<std::mutex> guard(log_mutex_);
		result["dropped_records"] = log_dropped_;
	}
	return result;
}
