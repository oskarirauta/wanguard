#pragma once

#include <chrono>
#include <optional>
#include <string>

enum class RecoveryPhase {
	idle,
	requesting_down,
	waiting_up,
	requesting_up,
	verifying,
	requesting_reboot
};

enum class RecoveryResult { none, failed, requested, verified, inconclusive };

inline const char* recovery_phase_name(RecoveryPhase phase) {
	switch(phase) {
		case RecoveryPhase::requesting_down: return "requesting_down";
		case RecoveryPhase::waiting_up: return "waiting_up";
		case RecoveryPhase::requesting_up: return "requesting_up";
		case RecoveryPhase::verifying: return "verifying";
		case RecoveryPhase::requesting_reboot: return "requesting_reboot";
		default: return "idle";
	}
}

struct RecoveryGates {
	bool enabled = false;
	bool outage = false;
	bool conclusive = false;
	bool connectivity_lost = false;
	bool dns_problem = false;
	bool allow_dns_recovery = false;
	bool call_pending = false;
	bool minimum_outage_elapsed = false;
	bool cooldown_elapsed = false;
	std::string action = "none";
	RecoveryPhase phase = RecoveryPhase::idle;
	int attempts = 0;
	int maximum_attempts = 0;
};

inline bool recovery_allowed(const RecoveryGates& g) {
	bool supported_action = g.action == "ifdown_ifup" || g.action == "reboot";
	bool qualifying_failure = g.connectivity_lost || (g.dns_problem && g.allow_dns_recovery);
	return g.enabled && g.outage && g.conclusive && qualifying_failure && supported_action &&
		!g.call_pending && g.phase == RecoveryPhase::idle &&
		g.attempts < g.maximum_attempts && g.minimum_outage_elapsed && g.cooldown_elapsed;
}

struct BootBounceGate {
	bool enabled = false;
	bool monitor_enabled = false;
	bool paused = false;
	bool interface_configured = false;
	bool conclusive = false;
	bool connectivity_lost = false;
	bool busy = false;
	int attempts = 0;
	int maximum_attempts = 0;
	long long seconds_since_ready = 0;
	long long delay_seconds = 0;
};

inline bool boot_bounce_allowed(const BootBounceGate& g) {
	return g.enabled && g.monitor_enabled && !g.paused && g.interface_configured &&
		g.conclusive && g.connectivity_lost && !g.busy &&
		g.attempts < g.maximum_attempts && g.seconds_since_ready >= g.delay_seconds;
}

class BootBounceWindow {
public:
	using Clock = std::chrono::steady_clock;
	bool arm(Clock::time_point now) {
		if(since) return false;
		since=now;
		return true;
	}
	bool cancel() {
		if(!since) return false;
		since.reset();
		return true;
	}
	long long elapsed(Clock::time_point now) const {
		return since?std::chrono::duration_cast<std::chrono::seconds>(now-*since).count():0;
	}
	bool pending() const { return since.has_value(); }
private:
	std::optional<Clock::time_point> since;
};

class RecoveryMachine {
public:
	RecoveryPhase phase() const { return current; }
	int attempts() const { return total_attempts; }
	int outage_attempts() const { return attempt_count; }
	bool can_retry() const { return !verification_unknown; }
	void end_outage() {
		attempt_count = 0;
		verification_unknown = false;
	}

	bool begin(const std::string& action) {
		if(current != RecoveryPhase::idle || (action != "ifdown_ifup" && action != "reboot")) return false;
		++attempt_count;
		++total_attempts;
		current = action == "ifdown_ifup" ? RecoveryPhase::requesting_down : RecoveryPhase::requesting_reboot;
		return true;
	}

	RecoveryResult down_complete(bool ok) {
		if(current != RecoveryPhase::requesting_down) return RecoveryResult::none;
		// A missing acknowledgement cannot rule out an executed down request.
		current = RecoveryPhase::waiting_up;
		return ok ? RecoveryResult::none : RecoveryResult::failed;
	}

	bool begin_up() {
		if(current != RecoveryPhase::waiting_up) return false;
		current = RecoveryPhase::requesting_up;
		return true;
	}

	void retry_up() {
		if(current==RecoveryPhase::requesting_up) current=RecoveryPhase::waiting_up;
	}

	RecoveryResult up_complete(bool ok) {
		if(current != RecoveryPhase::requesting_up) return RecoveryResult::none;
		current = ok ? RecoveryPhase::verifying : RecoveryPhase::idle;
		last_verification_failed = false;
		return ok ? RecoveryResult::none : RecoveryResult::failed;
	}

	RecoveryResult reboot_complete(bool ok) {
		if(current != RecoveryPhase::requesting_reboot) return RecoveryResult::none;
		current = RecoveryPhase::idle;
		return ok ? RecoveryResult::requested : RecoveryResult::failed;
	}

	RecoveryResult observe(bool conclusive, bool recovered) {
		if(current != RecoveryPhase::verifying || !conclusive) return RecoveryResult::none;
		if(recovered) {
			current = RecoveryPhase::idle;
			return RecoveryResult::verified;
		}
		last_verification_failed = true;
		return RecoveryResult::none;
	}

	void verification_unknown_sample() { last_verification_failed = false; }

	RecoveryResult verification_timeout() {
		if(current != RecoveryPhase::verifying) return RecoveryResult::none;
		current = RecoveryPhase::idle;
		verification_unknown = !last_verification_failed;
		return last_verification_failed ? RecoveryResult::failed : RecoveryResult::inconclusive;
	}

	bool cancel_verification() {
		if(current!=RecoveryPhase::verifying) return false;
		current=RecoveryPhase::idle;
		return true;
	}

private:
	RecoveryPhase current = RecoveryPhase::idle;
	int attempt_count = 0;
	int total_attempts = 0;
	bool last_verification_failed = false;
	bool verification_unknown = false;
};
