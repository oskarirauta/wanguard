#pragma once

#include <string>

class ConnectionLifecycle {
public:
	std::string observe(bool conclusive,bool connectivity_lost,int failure_threshold,int recovery_threshold) {
		if(!conclusive) return {};
		if(connectivity_lost) {
			healthy_samples=0;
			++failure_samples;
			if(!failure_active_ && failure_samples>=failure_threshold) {
				failure_active_=true;
				if(!established_) { ++initial_failures; return "initial_connectivity_failure"; }
				++losses; return "connectivity_lost";
			}
			return {};
		}

		failure_samples=0;
		++healthy_samples;
		if(healthy_samples<recovery_threshold) return {};
		if(!established_) {
			established_=true;
			if(failure_active_) failure_active_=false;
			++establishments;
			return "connectivity_established";
		}
		if(failure_active_) {
			failure_active_=false;
			++restorations;
			return "connectivity_restored";
		}
		return {};
	}

	bool established() const { return established_; }
	bool failure_active() const { return failure_active_; }
	const char* state() const {
		if(!established_) return failure_active_ ? "initial_failure" : "acquiring";
		return failure_active_ ? "offline" : "online";
	}
	int initial_failures_count() const { return initial_failures; }
	int losses_count() const { return losses; }
	int establishments_count() const { return establishments; }
	int restorations_count() const { return restorations; }
	void change_interface() {
		established_=false;
		failure_active_=false;
		suspend();
	}
	void suspend() {
		failure_samples=0;
		healthy_samples=0;
	}

private:
	bool established_=false;
	bool failure_active_=false;
	int failure_samples=0;
	int healthy_samples=0;
	int initial_failures=0;
	int losses=0;
	int establishments=0;
	int restorations=0;
};
