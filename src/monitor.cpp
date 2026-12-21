#include "monitor.hpp"
#include "diagnosis.hpp"
#include "config_bootstrap.hpp"
#include "persistent_history.hpp"
#include <fstream>
#include <unistd.h>
#include "ubus.hpp"
#include "logger.hpp"
#include "syslog.hpp"
#include "uci.hpp"
#include <algorithm>
#include <ctime>
#include <memory>
#include <map>
#include <sys/ioctl.h>
#include <linux/kd.h>
#include <fcntl.h>
#include <future>
#include <thread>
#include <cerrno>
#include <cstring>
#include <cctype>
#include <net/if.h>
#include <sys/stat.h>
#include <atomic>

std::unique_ptr<ubus> bus;
namespace {
long long number(const std::string& s,long long d) { try { size_t n=0; auto v=std::stoll(s,&n); return n==s.size()?v:d; } catch(...) { return d; } }
bool normal_log_event(const std::string& type) {
	return type=="initial_connectivity_failure" || type=="connectivity_established" ||
		type=="connectivity_lost" || type=="connectivity_restored" ||
		type=="monitor_pause_started" || type=="monitor_pause_ended";
}
std::string option(UCI::PACKAGE& p,const char* type,const char* name,const char* key,const std::string& fallback) {
	if(p.contains(type) && p[type].contains(name) && p[type][name].contains(key))
		return p[type][name][key].to_string();
	return fallback;
}
std::string list_option(UCI::PACKAGE& p,const char* type,const char* name,const char* key,const std::string& d) {
	if(!p.contains(type) || !p[type].contains(name) || !p[type][name].contains(key)) return d;
	auto& values=p[type][name][key];
	if(values.type()!=UCI::TYPE::ARRAY) return values.to_string();
	std::string result;
	for(const auto& value:values) {
		if(!result.empty()) result+=' ';
		result+=value.to_string();
	}
	return result.empty()?d:result;
}
const std::string& fallback_config() {
	static const std::string value=
		"config monitor 'main'\n"
		"\toption enabled '0'\n"
		"\toption interface 'wan'\n"
		"\toption startup_grace '120'\n"
		"\toption interval '10'\n"
		"\toption failure_threshold '3'\n"
		"\toption recovery_threshold '2'\n"
		"\toption timeout '2'\n"
		"\tlist ping_targets '1.1.1.1'\n"
		"\tlist ping_targets '8.8.8.8'\n"
		"\toption dns_name 'example.com'\n"
		"\toption local_dns_server '127.0.0.1'\n"
		"\tlist dns_servers '1.1.1.1'\n"
		"\tlist dns_servers '8.8.8.8'\n\n"
		"config recovery 'policy'\n"
		"\toption action 'none'\n"
		"\toption minimum_outage '120'\n"
		"\toption max_attempts '1'\n"
		"\toption cooldown '1800'\n"
		"\toption verification_timeout '180'\n"
		"\toption on_dns_failure '0'\n"
		"\toption boot_bounce '0'\n"
		"\toption boot_bounce_delay '180'\n"
		"\toption boot_bounce_max '3'\n\n"
		"config history 'limits'\n"
		"\toption max_events '100'\n"
		"\toption persistent_path ''\n"
		"\toption persistent_max_events '500'\n"
		"\toption persistent_max_bytes '262144'\n\n"
		"config arp_keepalive 'keepalive'\n"
		"\toption mode 'disabled'\n"
		"\toption interval '1'\n"
		"\toption requests_per_cycle '1'\n"
		"\toption automatic_hold '1800'\n"
		"\toption log_level 'anomalies'\n"
		"\toption log_path '/tmp/wanguard-arp.log'\n"
		"\toption log_max_bytes '131072'\n"
		"\toption slow_threshold_ms '250'\n\n"
		"config alert 'local'\n"
		"\toption pcspeaker '0'\n";
	return value;
}
bool ensure_config_file() {
	std::string contents=fallback_config();
	std::ifstream example("/usr/share/wanguard/wanguard.config.example");
	if(example) contents.assign(std::istreambuf_iterator<char>(example),{});
	int error=0;
	auto result=create_config_if_missing("/etc/config/wanguard",contents,error);
	if(result==ConfigBootstrapResult::created)
		logger::warning["wanguard"] << "Created disabled example configuration at /etc/config/wanguard; enable monitoring after reviewing it." << std::endl;
	else if(result==ConfigBootstrapResult::failed) {
		logger::error["wanguard"] << "Cannot create /etc/config/wanguard: " << std::strerror(error) << "; monitoring remains disabled." << std::endl;
		return false;
	}
	return true;
}
constexpr const char* reboot_guard_path="/etc/wanguard-reboot.pending";

int arm_reboot_guard() {
	const int directory=open("/etc",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	if(directory<0) return errno;
	const int marker=open(reboot_guard_path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	int error=marker<0?errno:0;
	if(marker>=0) {
		if(fsync(marker)<0) error=errno;
		if(close(marker)<0 && !error) error=errno;
		if(fsync(directory)<0 && !error) error=errno;
	}
	close(directory);
	return error;
}

bool valid_reason(const std::string& reason) {
	if(reason.size()>160) return false;
	for(unsigned char c:reason) if(c<0x20 || c==0x7f) return false;
	return true;
}
bool unlink_regular_history(const std::string& path, std::string& error) {
	if (path.empty()) return true;
	struct stat st{};
	if (lstat(path.c_str(), &st) < 0) {
		if (errno == ENOENT) return true;
		error = path + ": " + std::strerror(errno); return false;
	}
	if (!S_ISREG(st.st_mode)) { error = path + ": refusing to remove a non-regular history object"; return false; }
	if (unlink(path.c_str()) < 0) { error = path + ": " + std::strerror(errno); return false; }
	return true;
}
std::string session_identifier(std::int64_t wall_ms) {
	static std::atomic<unsigned long long> sequence{0};
	return std::to_string(wall_ms) + "-" + std::to_string(static_cast<long long>(getpid())) + "-" + std::to_string(++sequence);
}
std::optional<uint64_t> read_counter(const std::string& device, const char* name) {
	if(device.empty() || device.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")!=std::string::npos) return std::nullopt;
	std::ifstream f("/sys/class/net/"+device+"/statistics/"+name);
	uint64_t value;
	if(f>>value) return value;
	return std::nullopt;
}
uint64_t counter(const std::string& device, const char* name) {
	return read_counter(device,name).value_or(0);
}
JSON traffic_json(const TrafficLoad& load, TrafficLoad::Clock::time_point now) {
	JSON value;
	auto sample=load.sample(now);
	value["level"]=sample?sample->level:"unknown";
	if(!sample) return value;
	value["sample_age_ms"]=std::chrono::duration_cast<std::chrono::milliseconds>(now-sample->at).count();
	value["window_seconds"]=30;
	for(size_t index=0;index<2;++index) {
		JSON direction;
		direction["bps"]=sample->bps[index];
		if(sample->observed_peak_bps[index]>0) direction["observed_peak_bps"]=sample->observed_peak_bps[index];
		if(sample->idle_bps[index]>0) direction["idle_bps"]=sample->idle_bps[index];
		value[index==0?"download":"upload"]=direction;
	}
	return value;
}
std::int64_t wall_time_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
}
JSON neighbor_json(const NeighborResult& result, const GatewayNeighborTarget& target,
		bool last_known, const char* source) {
	JSON j;
	j["available"]=result.available; j["found"]=result.found;
	j["state"]=result.state_name; j["state_bits"]=result.state;
	j["observed_at_ms"]=wall_time_ms(); j["source"]=source;
	if(!target.address.empty()) j["gateway"]=target.address;
	if(!target.device.empty()) j["device"]=target.device;
	if(last_known) j["last_known_gateway"]=true;
	if(!result.mac.empty()) j["mac"]=result.mac;
	if(result.error_code) {
		j["error_code"]=result.error_code;
		j["error"]=std::strerror(result.error_code);
	}
	return j;
}
JSON probe_json(const std::string& method,const std::string& target,const std::string& device,const ProbeResult& r) {
	JSON j; j["method"]=method; j["target"]=target; j["success"]=r.success;
	j["observed_at_ms"]=wall_time_ms();
	j["available"]=r.available; j["timed_out"]=r.timed_out; j["duration_ms"]=r.duration_ms;
	j["truncated"]=r.truncated;
	j["error_code"]=r.error_code; j["device"]=device;
	if(r.error_code) j["error"]=std::strerror(r.error_code);
	if(r.response_code>=0) j["dns_response_code"]=r.response_code;
	if(r.answer_count) j["dns_answer_count"]=r.answer_count;
	return j;
}
}

Monitor::Monitor(std::chrono::steady_clock::time_point process_started,std::time_t process_wall_started,
		const volatile std::sig_atomic_t& signal):
	stop_signal(signal), started(process_started), last_recovery(started-std::chrono::hours(24)), wall_started(process_wall_started),
	next_check(started), previous_metrics(started), last_heartbeat(started) {
	std::string error;
	reload(error);
	if(!cfg.persistent_history_path.empty()) {
		int state_error=0;
		persistent_state=read_persistent_state(cfg.persistent_history_path+".state",524288,state_error);
		const bool have_snapshot=!state_error && persistent_state.type()==JSON::OBJECT &&
			persistent_state["schema_version"].to_number()==1 &&
			persistent_state["checkpoint_wall_ms"].to_number()>0 &&
			persistent_state["outage_totals"].type()==JSON::OBJECT;
		const std::int64_t checkpoint_ms=have_snapshot ? persistent_state["checkpoint_wall_ms"].to_number() : 0;
		if(!state_error && persistent_state.type()==JSON::OBJECT && !have_snapshot) {
			persistent_state_warning=true;
			logger::warning["wanguard"] << "Persistent statistics snapshot " << cfg.persistent_history_path
				<< ".state has an unsupported or incomplete schema; retained event history remains available." << std::endl;
			persistent_state=JSON();
		}
		if(state_error) {
			persistent_state_warning=true;
			logger::warning["wanguard"] << "Persistent statistics snapshot " << cfg.persistent_history_path
				<< ".state is unreadable or invalid (" << std::strerror(state_error)
				<< "); retained event history remains available." << std::endl;
		}
		if(have_snapshot) {
			const auto& totals=persistent_state["outage_totals"];
			std::map<std::string,std::uint64_t> counts;
			const auto& stored_counts=totals["diagnosis_counts"];
			if(stored_counts.type()==JSON::OBJECT)
				for(auto it=stored_counts.begin();it!=stored_counts.end();++it)
					counts[it.name()]=static_cast<std::uint64_t>(std::max<long long>(0,it->to_number()));
			if(totals.type()==JSON::OBJECT)
				outage_statistics.restore_totals(totals["confirmed"].to_number(),totals["recovered"].to_number(),
					totals["downtime_ms"].to_number(),totals["completed_ms"].to_number(),
					totals["shortest_ms"].to_number(),totals["longest_ms"].to_number(),counts);
			const auto& stored_samples=persistent_state["periodicity_samples"];
			if(stored_samples.type()==JSON::ARRAY) {
				for(std::size_t i=0;i<stored_samples.size();++i) {
					PeriodicitySample sample;
					sample.started_at_ms=stored_samples[i]["started_at_ms"].to_number();
					sample.condition_epoch=stored_samples[i]["condition_epoch"].to_number();
					sample.arp_active=stored_samples[i]["arp_active"].to_bool();
					sample.arp_mode=stored_samples[i]["arp_mode"].to_string();
					sample.context_known=stored_samples[i]["context_known"].to_bool();
					periodicity_samples.push_back(sample); condition_epoch=std::max(condition_epoch,sample.condition_epoch);
				}
			}
			const auto& stored_periods=persistent_state["arp_activity_periods"];
			if(stored_periods.type()==JSON::ARRAY) persisted_arp_activity_periods=stored_periods;
			const auto& prior_active=persistent_state["current_arp_activity_period"];
			if(prior_active.type()==JSON::OBJECT) {
				JSON interrupted=prior_active;
				interrupted["interrupted_by_daemon_restart"]=true;
				interrupted["end_time_known"]=false;
				persisted_arp_activity_periods.append(interrupted);
				while(persisted_arp_activity_periods.size()>128) persisted_arp_activity_periods.erase(0);
			}
		}
		std::map<std::uint64_t, ConfirmedOutage> restored;
		std::map<std::uint64_t, PeriodicitySample> restored_samples;
		for(const auto& line:read_persistent_events(cfg.persistent_history_path,
			static_cast<size_t>(cfg.persistent_history_bytes))) {
			try {
				JSON event_record=JSON::parse(line);
				const std::string type=event_record["type"].to_string();
				if(type!="diagnostic_outage_started" && type!="diagnostic_outage_recovered") continue;
				JSON detail=JSON::parse(event_record["detail"].to_string());
				const auto id=static_cast<std::uint64_t>(detail["outage_id"].to_number());
				if(!id) continue;
				auto& outage=restored[id]; outage.id=id;
				outage.started_at_ms=detail["started_at_ms"].to_number();
				outage.diagnosis=detail["diagnosis"].to_string();
				if(type=="diagnostic_outage_started") {
					PeriodicitySample sample;
					sample.started_at_ms=outage.started_at_ms;
					sample.condition_epoch=detail["condition_epoch"].to_number();
					sample.arp_active=detail["arp_active"].to_bool();
					sample.arp_mode=detail["arp_mode"].to_string();
					sample.context_known=detail["context_known"].to_bool();
					restored_samples[id]=sample;
				}
				if(type=="diagnostic_outage_recovered") {
					outage.ended_at_ms=detail["ended_at_ms"].to_number();
					outage.observed_duration_ms=detail["observed_duration_ms"].to_number();
					outage.recovered=true;
				}
			} catch(...) {}
		}
		for(const auto& [id, outage]:restored) {
			outage_statistics.restore(outage, false);
			const bool new_after_checkpoint=!have_snapshot || outage.started_at_ms>checkpoint_ms;
			if(new_after_checkpoint) outage_statistics.account_started(outage);
			if(outage.recovered && (!have_snapshot || outage.ended_at_ms>checkpoint_ms))
				outage_statistics.account_recovered(outage, false);
			if(outage.started_at_ms>checkpoint_ms) {
				auto sample=restored_samples.find(id);
				periodicity_samples.push_back(sample==restored_samples.end() ?
					PeriodicitySample{outage.started_at_ms,0,false,"unknown",false} : sample->second);
				if(sample!=restored_samples.end()) condition_epoch=std::max(condition_epoch,sample->second.condition_epoch);
			}
		}
		while(periodicity_samples.size()>128) periodicity_samples.pop_front();
	}
	next_check=started+std::chrono::seconds(cfg.startup_grace);
	checks=JSON::Object();
	const auto initial_coverage=!cfg.enabled?CoverageState::configuration_disabled:
		(startup_grace_remaining_seconds(started,std::chrono::steady_clock::now(),cfg.startup_grace)>0?CoverageState::soft_start:CoverageState::unknown);
	coverage.begin(initial_coverage,started);
	const auto wall_now_ms=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	if (persistent_state.type() == JSON::OBJECT && persistent_state["monitoring_session_started_at_ms"].to_number() > 0) {
		session_started_at_ms = persistent_state["monitoring_session_started_at_ms"].to_number();
		session_id = persistent_state["monitoring_session_id"].to_string();
		session_confirmed_baseline = persistent_state["session_confirmed_baseline"].to_number();
		session_recovered_baseline = persistent_state["session_recovered_baseline"].to_number();
		session_downtime_baseline_ms = persistent_state["session_downtime_baseline_ms"].to_number();
		session_arp_requests_baseline = persistent_state["session_arp_requests_baseline"].to_number();
		session_arp_replies_baseline = persistent_state["session_arp_replies_baseline"].to_number();
		session_arp_timeouts_baseline = persistent_state["session_arp_timeouts_baseline"].to_number();
		session_arp_errors_baseline = persistent_state["session_arp_errors_baseline"].to_number();
		if (persistent_state["session_coverage_segments"].type() == JSON::ARRAY)
			session_coverage.restore(persistent_state["session_coverage_segments"], persistent_state["session_coverage_totals_seconds"],
				persistent_state["checkpoint_wall_ms"].to_number(), wall_now_ms,
				persistent_state["session_coverage_truncated"].to_bool(), persistent_state["schema_version"].to_number() >= 2);
		if (persistent_state["monitoring_sessions"].type() == JSON::ARRAY)
			historical_sessions = persistent_state["monitoring_sessions"];
	}
	if (!session_started_at_ms) {
		session_started_at_ms = wall_now_ms;
		session_id = session_identifier(wall_now_ms);
		session_confirmed_baseline = outage_statistics.confirmed_total();
		session_recovered_baseline = outage_statistics.recovered_total();
		session_downtime_baseline_ms = outage_statistics.downtime_total_ms();
		const JSON arp = arp_keepalive.status(ArpKeepalive::Clock::now());
		session_arp_requests_baseline = arp["requests_sent"].to_number();
		session_arp_replies_baseline = arp["responses_received"].to_number();
		session_arp_timeouts_baseline = arp["timeouts"].to_number();
		session_arp_errors_baseline = arp["errors"].to_number();
	}
	if(persistent_state.type()==JSON::OBJECT) {
		persistent_coverage.restore(persistent_state["coverage_segments"],persistent_state["coverage_totals_seconds"],
			persistent_state["checkpoint_wall_ms"].to_number(),wall_now_ms,persistent_state["coverage_truncated"].to_bool(),
			persistent_state["schema_version"].to_number() >= 2);
		persistent_coverage.transition(initial_coverage,wall_now_ms);
	} else persistent_coverage.begin(initial_coverage,wall_now_ms);
	if (!persistent_state.contains("session_coverage_segments"))
		session_coverage.begin(initial_coverage, wall_now_ms);
	else
		session_coverage.transition(initial_coverage, wall_now_ms);
	session_coverage.set_arp_context(arp_keepalive.active(),cfg.arp_keepalive_mode,wall_now_ms);
	persistent_coverage.set_arp_context(arp_keepalive.active(),cfg.arp_keepalive_mode,wall_now_ms);
	last_persistent_checkpoint=std::chrono::steady_clock::now();
	event("monitor_starting","started_at="+std::to_string((long long)wall_started)+"; startup_grace_seconds="+std::to_string(cfg.startup_grace));
}
bool Monitor::reload(std::string& error) {
	error.clear();
	if(stop_signal) {
		error="Daemon is stopping.";
		return false;
	}
	const bool initial_load=!configuration_initialized;
	Config candidate;
	try {
		if(!ensure_config_file()) throw std::runtime_error("UCI configuration file is unavailable.");
		UCI::PACKAGE p("wanguard");
		candidate.wan=option(p,"monitor","main","interface","wan");
		if(candidate.wan.empty() || candidate.wan.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")!=std::string::npos) candidate.wan="wan";
		candidate.interval=std::clamp<long long>(number(option(p,"monitor","main","interval","10"),10),2,3600);
		candidate.fail_count=std::clamp<long long>(number(option(p,"monitor","main","failure_threshold","3"),3),1,20);
		candidate.recover_count=std::clamp<long long>(number(option(p,"monitor","main","recovery_threshold","2"),2),1,20);
		candidate.timeout=std::clamp<long long>(number(option(p,"monitor","main","timeout","2"),2),1,30);
		candidate.startup_grace=std::clamp<long long>(number(option(p,"monitor","main","startup_grace","120"),120),0,1800);
		candidate.history_size=std::clamp<long long>(number(option(p,"history","limits","max_events","100"),100),10,1000);
		candidate.persistent_history_path=option(p,"history","limits","persistent_path","");
		if(candidate.persistent_history_path.size()>256 || (!candidate.persistent_history_path.empty() &&
			(candidate.persistent_history_path.front()!='/' || candidate.persistent_history_path.find_first_of("\n\r")!=std::string::npos))) {
			logger::warning["wanguard"] << "Ignoring invalid history persistent_path; expected an absolute path up to 256 characters." << std::endl;
			candidate.persistent_history_path.clear();
		}
		candidate.persistent_history_size=std::clamp<long long>(number(option(p,"history","limits","persistent_max_events","500"),500),10,5000);
		candidate.persistent_history_bytes=std::clamp<long long>(number(option(p,"history","limits","persistent_max_bytes","262144"),262144),4096,4194304);
		candidate.enabled=option(p,"monitor","main","enabled","0")=="1";
		candidate.alert=option(p,"alert","local","pcspeaker","0")=="1";
		candidate.recovery=option(p,"recovery","policy","action","none");
		if(candidate.recovery!="none" && candidate.recovery!="ifdown_ifup" && candidate.recovery!="reboot") candidate.recovery="none";
		candidate.min_outage=std::clamp<long long>(number(option(p,"recovery","policy","minimum_outage","120"),120),30,86400);
		candidate.max_attempts=std::clamp<long long>(number(option(p,"recovery","policy","max_attempts","1"),1),0,10);
		candidate.cooldown=std::clamp<long long>(number(option(p,"recovery","policy","cooldown","1800"),1800),60,86400);
		candidate.verify_timeout=std::clamp<long long>(number(option(p,"recovery","policy","verification_timeout","180"),180),30,900);
		candidate.boot_bounce=option(p,"recovery","policy","boot_bounce","0")=="1";
		candidate.boot_bounce_delay=std::clamp<long long>(number(option(p,"recovery","policy","boot_bounce_delay","180"),180),60,86400);
		candidate.boot_bounce_max=std::clamp<long long>(number(option(p,"recovery","policy","boot_bounce_max","3"),3),1,10);
		candidate.dns_name=option(p,"monitor","main","dns_name","example.com");
		candidate.ping_targets=list_option(p,"monitor","main","ping_targets","1.1.1.1 8.8.8.8");
		candidate.local_dns_server=option(p,"monitor","main","local_dns_server","127.0.0.1");
		candidate.dns_servers=list_option(p,"monitor","main","dns_servers","1.1.1.1 8.8.8.8");
		candidate.recover_dns=option(p,"recovery","policy","on_dns_failure","0")=="1";
		candidate.arp_keepalive_mode=option(p,"arp_keepalive","keepalive","mode","disabled");
		if(candidate.arp_keepalive_mode!="disabled" && candidate.arp_keepalive_mode!="automatic" && candidate.arp_keepalive_mode!="always") candidate.arp_keepalive_mode="disabled";
		candidate.arp_keepalive_interval=std::clamp<long long>(number(option(p,"arp_keepalive","keepalive","interval","1"),1),1,3600);
		candidate.arp_keepalive_requests_per_cycle=std::clamp<long long>(number(option(p,"arp_keepalive","keepalive","requests_per_cycle","1"),1),1,5);
		candidate.arp_keepalive_hold=std::clamp<long long>(number(option(p,"arp_keepalive","keepalive","automatic_hold","1800"),1800),60,86400);
		candidate.arp_keepalive_log_level=option(p,"arp_keepalive","keepalive","log_level","anomalies");
		if(candidate.arp_keepalive_log_level!="off" && candidate.arp_keepalive_log_level!="anomalies" && candidate.arp_keepalive_log_level!="full") candidate.arp_keepalive_log_level="anomalies";
		candidate.arp_keepalive_log_path=option(p,"arp_keepalive","keepalive","log_path","/tmp/wanguard-arp.log");
		candidate.arp_keepalive_log_bytes=std::clamp<long long>(number(option(p,"arp_keepalive","keepalive","log_max_bytes","131072"),131072),8192,1048576);
		candidate.arp_keepalive_slow_ms=std::clamp<long long>(number(option(p,"arp_keepalive","keepalive","slow_threshold_ms","250"),250),10,10000);
	} catch(const std::exception& e) {
		error=e.what();
		logger::warning << "Cannot load UCI config: " << error << std::endl;
		if(initial_load) {
			diagnosis=previous_diagnosis="disabled";
			diagnosis_reason="Cannot load UCI configuration: "+error;
		} else {
			event("monitor_configuration_reload_failed",error);
		}
		return false;
	}

	const bool was_enabled=cfg.enabled;
	const bool changed_interface=cfg.wan!=candidate.wan;
	if(changed_interface) { traffic_load={}; traffic_device.clear(); }
	else traffic_load.reset_window();
	traffic_before_suspicion=JSON();
	if(cfg.persistent_history_path!=candidate.persistent_history_path)
		persistent_history_warning=false;
	cancel_boot_bounce("configuration_reloaded");
	probe_outage_confirmation.reset();
	icmp_loss_streak=0;
	cfg=std::move(candidate);
	configuration_initialized=true;
	++config_generation;
	while(events.size()>static_cast<size_t>(cfg.history_size)) events.pop_front();

	const auto now=std::chrono::steady_clock::now();
	const bool grace=startup_grace_remaining_seconds(started,now,cfg.startup_grace)>0;
	next_check=grace?started+std::chrono::seconds(cfg.startup_grace):now;
	if(changed_interface || was_enabled!=cfg.enabled || initial_load) {
		if (!initial_load) ++condition_epoch;
		outage_statistics.mark_unknown();
		evidence_outage_id=0;
		if(changed_interface) {
			diagnostics = {};
			last_gateway={};
			connectivity_lifecycle.change_interface();
			// Keep already observed incidents when the selected WAN interface changes.
			recovery_machine.end_outage();
		} else {
			connectivity_lifecycle.suspend();
		}
		recovery_machine.cancel_verification();
		outage=false;
		outage_connectivity_loss=false;
		connectivity_lost=dns_problem=false;
		failures=successes=0;
		last_check_available=false;
		last_check_walltime=0;
		last_check_diagnosis="none";
		last_check_confidence="inconclusive";
		last_check_reason.clear();
		last_check_conclusive=false;
		checks=JSON::Object();
		have_previous_counters=false;
		rx_bps=tx_bps=0;
		diagnosis=previous_diagnosis=paused?"paused":cfg.enabled?"starting":"disabled";
		diagnosis_confidence="inconclusive";
		diagnosis_conclusive=false;
		diagnosis_reason=paused?"Monitoring paused.":cfg.enabled?
			"Waiting for a fresh check.":"Monitoring is disabled by UCI configuration.";
		if(!paused && !initial_load)
			transition_coverage(!cfg.enabled?CoverageState::configuration_disabled:
				grace?CoverageState::soft_start:CoverageState::unknown,now);
		if(!initial_load && was_enabled!=cfg.enabled)
			event(cfg.enabled?"monitor_configuration_enabled":"monitor_configuration_disabled",
			      cfg.enabled?"UCI monitoring enabled.":"UCI monitoring disabled.");
	}
	if(!initial_load)
		event("monitor_configuration_reloaded","interface="+cfg.wan+"; enabled="+(cfg.enabled?"true":"false")+"; interval_seconds="+std::to_string(cfg.interval)+"; recovery_action="+cfg.recovery);
	return true;
}
int Monitor::interval() const {
	// Keep packet receive latency independent of the regular WAN probe interval.
	// Kernel socket timestamps give the actual RX time; this short event-loop
	// cadence also bounds handling latency without delaying ICMP/DNS workers.
	if(arp_keepalive.active()) return 5;
	if(stop_signal || recovery_call_pending || recovery_machine.phase()==RecoveryPhase::waiting_up) return 100;
	if(!cfg.enabled) return 1000;
	if(paused) {
		if(!pause_duration_seconds) return 1000;
		auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(pause_deadline-std::chrono::steady_clock::now()).count();
		return static_cast<int>(std::clamp<long long>(ms,100,1000));
	}
	if(startup_grace_remaining_seconds(started,std::chrono::steady_clock::now(),cfg.startup_grace)>0) return 1000;
	if(status_pending || worker_active || outage_statistics.active() || recovery_call_pending || recovery_machine.phase()==RecoveryPhase::waiting_up) return 100;
	auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(next_check-std::chrono::steady_clock::now()).count();
	return (int)std::clamp<long long>(ms,100,1000);
}

void Monitor::update_arp_from_status(const JSON& status, bool trigger, const JSON& original) {
	const bool arp_was_active = arp_keepalive.active();
	std::string device, gateway, source, neighbor_mac;
	bool up=false, has_carrier=true, carrier_known=false;
	JSON addresses, routes;
	try {
		if(status.contains("ipv4_addresses")) {
			device=status["l3_device"].to_string(); addresses=status["ipv4_addresses"]; routes=status["netifd_routes"];
			up=status["interface_up"].to_bool();
			carrier_known=status["physical_carrier_known"].to_bool(); has_carrier=status["physical_carrier"].to_bool();
			if(status["gateway_neighbor"].contains("mac")) neighbor_mac=status["gateway_neighbor"]["mac"].to_string();
		} else {
			device=status["l3_device"].to_string(); addresses=status["ipv4-address"]; routes=status["route"];
			up=status["up"].to_bool();
			if(!device.empty() && device.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")==std::string::npos) {
				std::ifstream carrier_file("/sys/class/net/"+device+"/carrier"); int value=1;
				if(carrier_file>>value) { carrier_known=true; has_carrier=value==1; }
			}
		}
		if(addresses.type()==JSON::ARRAY && addresses.size()) source=addresses[0]["address"].to_string();
		for(size_t i=0;i<routes.size();++i) if(is_ipv4_default_route(routes[i]["target"].to_string(),routes[i]["mask"].to_string())) {
			gateway=routes[i]["nexthop"].to_string(); break;
		}
	} catch(...) { device.clear(); source.clear(); gateway.clear(); }
	bool ethernet=false;
	if(!device.empty() && device.size()<IFNAMSIZ && device.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")==std::string::npos) {
		std::ifstream type_file("/sys/class/net/"+device+"/type");
		int hardware_type=0;
		if(type_file>>hardware_type) ethernet=hardware_type==1; // ARPHRD_ETHER
	}
	const bool eligible=up && ethernet && (!carrier_known || has_carrier) && !device.empty() && !source.empty() && !gateway.empty();
	if(neighbor_mac.empty() && eligible) {
		auto neighbor=query_ipv4_neighbor(gateway,device);
		if(neighbor.found) neighbor_mac=neighbor.mac;
	}
	ArpKeepaliveConfig config;
	config.mode=cfg.arp_keepalive_mode; config.interval_seconds=cfg.arp_keepalive_interval;
	config.requests_per_cycle=cfg.arp_keepalive_requests_per_cycle;
	config.automatic_hold_seconds=cfg.arp_keepalive_hold; config.log_level=cfg.arp_keepalive_log_level;
	config.log_path=cfg.arp_keepalive_log_path; config.log_max_bytes=cfg.arp_keepalive_log_bytes;
	config.slow_threshold_ms=cfg.arp_keepalive_slow_ms;
	JSON diagnosis_copy=original;
	if(diagnosis_copy.type()==JSON::NULLPTR) diagnosis_copy=checks;
	const std::string activation_reason = trigger ?
		"confirmed_diagnostic_outage:" + diagnosis_copy["diagnosis"].to_string() : "configured_mode";
	const auto wall_now_ms=std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
	arp_keepalive.configure(config,device,source,gateway,neighbor_mac,eligible,trigger,
		activation_reason,diagnosis_copy,ArpKeepalive::Clock::now(),wall_now_ms);
	const bool arp_context_changed = (!previous_arp_mode.empty() && previous_arp_mode != config.mode) ||
		(!previous_arp_device.empty() && previous_arp_device != device) ||
		(!previous_arp_source.empty() && previous_arp_source != source) ||
		(!previous_arp_gateway.empty() && previous_arp_gateway != gateway);
	if (arp_was_active != arp_keepalive.active() || arp_context_changed) {
		++condition_epoch;
		previous_arp_active = arp_keepalive.active();
	}
	persistent_coverage.set_arp_context(arp_keepalive.active(),config.mode,wall_now_ms);
	session_coverage.set_arp_context(arp_keepalive.active(),config.mode,wall_now_ms);
	if((arp_was_active != arp_keepalive.active() || arp_context_changed) && !trigger)
		checkpoint_persistent_state(true);
	previous_arp_mode = config.mode; previous_arp_device = device;
	previous_arp_source = source; previous_arp_gateway = gateway;
}
void Monitor::sound(bool on) const {
    if(!cfg.alert) return;
    int fd=open("/dev/console",O_WRONLY|O_NOCTTY|O_CLOEXEC);
    if(fd<0) return;
    if(on) ioctl(fd,KDMKTONE,(unsigned long)((180u<<16)|(1193180u/880u)));
    else ioctl(fd,KIOCSOUND,0);
    close(fd);
}
void Monitor::event(const std::string& type,const std::string& detail) {
    JSON e; e["time"]=std::to_string((long long)time(nullptr)); e["type"]=type; e["diagnosis"]=diagnosis; e["detail"]=detail;
	e["uptime_seconds"]=(long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-started).count();
	e["confidence"]=diagnosis_confidence; e["conclusive"]=diagnosis_conclusive;
	e["monitor_paused"]=paused; e["monitor_enabled"]=cfg.enabled; e["coverage_state"]=coverage_state_name(coverage.state());
	e["last_check_available"]=last_check_available;
	if(last_check_available) {
		e["last_check_at"]=(long long)last_check_walltime;
		e["last_check_age_seconds"]=(long long)std::max<long long>(0,std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-last_check_monotime).count());
		e["last_check_diagnosis"]=last_check_diagnosis;
		e["last_check_confidence"]=last_check_confidence;
		e["last_check_conclusive"]=last_check_conclusive;
	}
	if(type=="monitor_pause_started" && pause_wall_started) {
		e["pause_started_at"]=(long long)pause_wall_started; e["pause_reason"]=pause_reason;
		e["pause_duration_seconds"]=pause_duration_seconds;
	}
	if((type=="monitor_pause_ended" || type=="monitor_stopping") && pause_wall_started) {
		e["pause_started_at"]=(long long)pause_wall_started;
		e["pause_reason"]=pause_reason;
		if(type=="monitor_stopping")
			e["pause_elapsed_seconds"]=(long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-pause_started).count();
		if(type=="monitor_pause_ended") {
			e["pause_ended_at"]=(long long)time(nullptr);
			e["pause_duration_seconds"]=(long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-pause_started).count();
			auto start=detail.find("ended_by=");
			auto end=start==std::string::npos?start:detail.find(';',start);
			e["pause_ended_by"]=start==std::string::npos?"unknown":detail.substr(start+9,end==std::string::npos?std::string::npos:end-start-9);
		}
	}
	if(type=="monitor_stopping") e["session_summary"]=coverage_status(std::chrono::steady_clock::now());
    if(type!="diagnostic_outage_observation") e["observations"]=checks;
    events.push_back(e); while(events.size()>(size_t)cfg.history_size) events.pop_front();
    if(!cfg.persistent_history_path.empty()) {
		static const std::vector<std::string> persisted_types={
			"monitor_starting","monitor_started","monitor_stopping","diagnosis_changed",
			"diagnostic_outage_started","diagnostic_outage_recovered","diagnostic_outage_observation",
			"connectivity_established",
			"connectivity_lost","connectivity_restored","initial_connectivity_failure",
			"monitor_pause_started","monitor_pause_ended","monitor_configuration_reloaded",
			"monitor_configuration_reload_failed","monitor_configuration_enabled",
			"monitor_configuration_disabled","monitoring_session_started","monitoring_history_reset",
			"recovery_started","recovery_verified",
			"recovery_failed","recovery_verification_failed","recovery_verification_timeout",
			"recovery_interface_up_requested","recovery_verification_skipped",
			"reboot_requested","reboot_blocked","recovery_down_unconfirmed",
			"recovery_up_unconfirmed","outage_started","outage_recovered"
		};
		if(type.starts_with("wan_bounce_") || std::find(persisted_types.begin(),persisted_types.end(),type)!=persisted_types.end()) {
			int error=0;
			if(!append_persistent_event(cfg.persistent_history_path,e.dump_minified(),
				static_cast<size_t>(cfg.persistent_history_size),
				static_cast<size_t>(cfg.persistent_history_bytes),error)) {
				if(!persistent_history_warning) {
					logger::warning["wanguard"] << "Cannot persist event history to "
						<< cfg.persistent_history_path << ": " << std::strerror(error) << std::endl;
					persistent_history_warning=true;
				}
			} else persistent_history_warning=false;
		}
	}
    auto& log=normal_log_event(type)?logger::info:logger::verbose;
	log["wanguard"] << type << ": " << detail << std::endl;
}
JSON Monitor::coverage_status(std::chrono::steady_clock::time_point now) const {
	JSON j; j["state"]=coverage_state_name(coverage.state());
	double soft=coverage.seconds(CoverageState::soft_start,now);
	double disabled=coverage.seconds(CoverageState::configuration_disabled,now);
	double planned=coverage.seconds(CoverageState::planned_pause,now);
	double available=coverage.seconds(CoverageState::available,now);
	double degraded=coverage.seconds(CoverageState::dns_degraded,now);
	double downtime=coverage.seconds(CoverageState::confirmed_downtime,now);
	double unknown=coverage.seconds(CoverageState::unknown,now);
	j["soft_start_seconds"]=soft; j["configuration_disabled_seconds"]=disabled;
	j["planned_pause_seconds"]=planned;
	j["planned_wan_bounce_seconds"]=coverage.seconds(CoverageState::planned_wan_bounce,now); j["available_seconds"]=available;
	j["dns_degraded_seconds"]=degraded; j["confirmed_downtime_seconds"]=downtime;
	double measured=available+degraded+downtime;
	j["unknown_seconds"]=unknown; j["measured_seconds"]=measured;
	j["measurement_coverage_percent"]=(measured+unknown)>0?100.0*measured/(measured+unknown):0.0;
	return j;
}

void Monitor::transition_coverage(CoverageState state,std::chrono::steady_clock::time_point now) {
	coverage.transition(state,now);
	const auto wall_ms=std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
	persistent_coverage.transition(state,wall_ms);
	session_coverage.transition(state,wall_ms);
}

void Monitor::checkpoint_persistent_state(bool force) {
	if(cfg.persistent_history_path.empty()) return;
	const auto steady_now=std::chrono::steady_clock::now();
	if(!force && last_persistent_checkpoint!=std::chrono::steady_clock::time_point{} &&
		steady_now-last_persistent_checkpoint<std::chrono::seconds(60)) return;
	const auto wall_ms=std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
	JSON state; state["schema_version"]=2; state["checkpoint_wall_ms"]=wall_ms;
	state["coverage_segments"]=persistent_coverage.snapshot(wall_ms);
	state["coverage_totals_seconds"]=persistent_coverage.totals(wall_ms);
	state["coverage_truncated"]=persistent_coverage.truncated();
	state["monitoring_session_id"] = session_id;
	state["monitoring_session_started_at_ms"] = session_started_at_ms;
	state["session_confirmed_baseline"] = session_confirmed_baseline;
	state["session_recovered_baseline"] = session_recovered_baseline;
	state["session_downtime_baseline_ms"] = session_downtime_baseline_ms;
	const JSON arp_for_baseline = arp_keepalive.status(steady_now);
	state["session_arp_requests_baseline"] = session_arp_requests_baseline;
	state["session_arp_replies_baseline"] = session_arp_replies_baseline;
	state["session_arp_timeouts_baseline"] = session_arp_timeouts_baseline;
	state["session_arp_errors_baseline"] = session_arp_errors_baseline;
	state["session_coverage_segments"] = session_coverage.snapshot(wall_ms);
	state["session_coverage_totals_seconds"] = session_coverage.totals(wall_ms);
	state["session_coverage_truncated"] = session_coverage.truncated();
	state["monitoring_sessions"] = historical_sessions;
	JSON totals; totals["confirmed"]=static_cast<unsigned long long>(outage_statistics.confirmed_total());
	totals["recovered"]=static_cast<unsigned long long>(outage_statistics.recovered_total());
	totals["downtime_ms"]=static_cast<unsigned long long>(outage_statistics.downtime_total_ms());
	totals["completed_ms"]=static_cast<unsigned long long>(outage_statistics.completed_duration_total_ms());
	totals["shortest_ms"]=outage_statistics.shortest_duration_ms(); totals["longest_ms"]=outage_statistics.longest_duration_ms();
	JSON diagnosis_counts;
	for(const auto& [name,count]:outage_statistics.diagnosis_counts()) diagnosis_counts[name]=static_cast<unsigned long long>(count);
	totals["diagnosis_counts"]=diagnosis_counts; state["outage_totals"]=totals;
	JSON samples(std::vector<JSON>{});
	for(const auto& sample:periodicity_samples) {
		JSON item; item["started_at_ms"]=sample.started_at_ms; item["condition_epoch"]=static_cast<unsigned long long>(sample.condition_epoch);
		item["arp_active"]=sample.arp_active; item["arp_mode"]=sample.arp_mode; item["context_known"]=sample.context_known;
		samples.append(item);
	}
	state["periodicity_samples"]=samples;
	const JSON arp_status=arp_for_baseline;
	state["arp_activity_periods"]=arp_status["activity_periods"];
	if(arp_status.contains("current_activity_period"))
		state["current_arp_activity_period"]=arp_status["current_activity_period"];
	int error=0;
	if(!write_persistent_state(cfg.persistent_history_path+".state",state,524288,error)) {
		if(!persistent_state_warning)
			logger::warning["wanguard"] << "Cannot checkpoint persistent statistics at "
				<< cfg.persistent_history_path << ".state: " << std::strerror(error) << std::endl;
		persistent_state_warning=true;
		return;
	}
	persistent_state_warning=false;
	last_persistent_checkpoint=steady_now;
	persistent_state=state;
}
bool Monitor::pause(const std::string& reason,int duration_seconds,std::string& error) {
	if(!cfg.enabled) { error="Monitoring is disabled in UCI configuration."; return false; }
	if(duration_seconds<0 || duration_seconds>604800) { error="Pause duration must be between 0 and 604800 seconds."; return false; }
	if(!valid_reason(reason)) { error="Pause reason must be at most 160 characters and contain no control characters."; return false; }
	error.clear();
	if(paused) return true;
	auto now=std::chrono::steady_clock::now();
	++config_generation;
	cancel_boot_bounce("monitor_paused");
	traffic_load.reset_window();
	traffic_before_suspicion=JSON();
	probe_outage_confirmation.reset();
	icmp_loss_streak=0;
	paused=true; pause_reason=reason; pause_started=now; pause_wall_started=std::time(nullptr); pause_duration_seconds=duration_seconds;
	pause_deadline=duration_seconds?now+std::chrono::seconds(duration_seconds):std::chrono::steady_clock::time_point{};
	transition_coverage(CoverageState::planned_pause,now);
	outage_statistics.mark_unknown();
	evidence_outage_id=0;
	connectivity_lifecycle.suspend();
	if(recovery_machine.phase()==RecoveryPhase::verifying) recovery_machine.cancel_verification();
	event("monitor_pause_started","reason="+(reason.empty()?"unspecified":reason)+"; duration_seconds="+std::to_string(duration_seconds)+"; outage_interrupted="+(outage?"true":"false"));
	outage=false; outage_connectivity_loss=false; failures=0; successes=0; sound(false);
	diagnosis="paused"; diagnosis_reason=reason.empty()?"Monitoring paused by operator.":"Monitoring paused: "+reason;
	diagnosis_confidence="inconclusive"; diagnosis_conclusive=false; previous_diagnosis="paused";
	last_heartbeat=now;
	return true;
}
bool Monitor::resume(const std::string& reason,std::string& error) {
	if(!valid_reason(reason)) { error="Resume reason must be at most 160 characters and contain no control characters."; return false; }
	error.clear();
	if(paused) end_pause("manual",reason);
	return true;
}
void Monitor::end_pause(const std::string& ended_by,const std::string& reason) {
	if(!paused) return;
	auto now=std::chrono::steady_clock::now();
	long long duration=std::chrono::duration_cast<std::chrono::seconds>(now-pause_started).count();
	paused=false;
	pause_deadline=std::chrono::steady_clock::time_point{};
	++condition_epoch;
	transition_coverage(!cfg.enabled?CoverageState::configuration_disabled:
		(startup_grace_remaining_seconds(started,now,cfg.startup_grace)>0 && !first_check_completed?CoverageState::soft_start:CoverageState::unknown),now);
	++config_generation;
	diagnosis=cfg.enabled?"starting":"disabled";
	diagnosis_reason=cfg.enabled?"Monitoring resumed; waiting for a fresh check.":"Monitoring remains disabled by UCI configuration.";
	diagnosis_confidence="inconclusive"; diagnosis_conclusive=false;
	have_previous_counters=false;
	previous_diagnosis="paused"; last_heartbeat=now;
	next_check=first_check_completed?now:started+std::chrono::seconds(cfg.startup_grace);
	event("monitor_pause_ended","ended_by="+ended_by+"; duration_seconds="+std::to_string(duration)+"; reason="+(reason.empty()?"none":reason));
	pause_wall_started=0; pause_duration_seconds=0; pause_reason.clear();
}
void Monitor::shutdown(const std::string& reason) {
	if(shutdown_recorded) return;
	shutdown_recorded=true; sound(false);
	cancel_boot_bounce("daemon_stopping");
	if(recovery_machine.phase()==RecoveryPhase::verifying) recovery_machine.cancel_verification();
	event("monitor_stopping","reason="+reason+"; uptime_seconds="+std::to_string(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-started).count()));
	checkpoint_persistent_state(true);
}
bool Monitor::shutdown_ready() const {
	auto phase=recovery_machine.phase();
	return phase!=RecoveryPhase::requesting_down && phase!=RecoveryPhase::waiting_up && phase!=RecoveryPhase::requesting_up;
}
Monitor::ProbeSnapshot Monitor::collect(const JSON& wan,const Config& cfg,
		const GatewayNeighborTarget& last_gateway, snapshots::Phase previous) {
	ProbeSnapshot out; JSON s; DiagnosisFacts f;
	s["sources"]["interface"]="ubus: network.interface."+cfg.wan+" status";
	s["sources"]["carrier"]="sysfs: /sys/class/net/<l3_device>/carrier";
	s["sources"]["icmp"]="native ICMP echo socket";
	s["sources"]["dns"]="native UDP DNS query";
	s["sources"]["gateway_neighbor"]="rtnetlink RTM_GETNEIGH";
	try { f.interface_up=wan["up"].to_bool(); } catch(...) {}
	f.has_ipv4=wan["ipv4-address"].size()>0;
	std::string device;
	const auto wan_device=wan["l3_device"];
	if(wan_device.type()==JSON::STRING) device=wan_device.to_string();
	if(!device.empty() && device.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")==std::string::npos) {
		std::ifstream carrier_file("/sys/class/net/"+device+"/carrier"); int value=1;
		if(carrier_file>>value) { f.carrier_known=true; f.carrier=value==1; }
	}
	std::string gateway;
	try {
		const JSON routes=wan["route"];
		f.route_information_available=wan.contains("route") && routes.type()==JSON::ARRAY;
		for(size_t i=0;i<routes.size();++i) if(is_ipv4_default_route(routes[i]["target"].to_string(),routes[i]["mask"].to_string())) {
			f.has_default_route=true;
			const JSON next_hop=routes[i]["nexthop"];
			if(next_hop.type()==JSON::STRING) gateway=next_hop.to_string();
			f.gateway_configured=!gateway.empty();
			break;
		}
	} catch(...) {}
	s["interface_up"]=f.interface_up; s["ipv4_addresses"]=wan["ipv4-address"]; s["has_ipv4"]=f.has_ipv4;
	s["netifd_route_information_available"]=f.route_information_available; s["netifd_routes"]=wan["route"];
	s["physical_carrier_known"]=f.carrier_known; s["physical_carrier"]=f.carrier;
	s["l3_device"]=device; s["gateway"]=gateway; s["gateway_configured"]=f.gateway_configured; s["has_default_route"]=f.has_default_route;
	const bool can_probe=(!f.carrier_known || f.carrier) && f.interface_up && f.has_ipv4 && f.has_default_route && !device.empty();
	ProbeResult gw;
	if(can_probe && !gateway.empty()) gw=icmp_probe(gateway,device,cfg.timeout);
	const auto gateway_probe=probe_json("icmp_echo_gateway",gateway,device,gw);
	const GatewayNeighborTarget current_gateway{gateway,device};
	if(current_gateway.valid()) out.gateway_target=current_gateway;
	const auto& target=out.gateway_target.address.empty()?last_gateway:out.gateway_target;
	NeighborResult neighbor;
	if(!target.address.empty()) neighbor=query_ipv4_neighbor(target.address,target.device);
	else neighbor.state_name="not_applicable";
	s["gateway_neighbor"]=neighbor_json(neighbor,target,
		!target.address.empty() && out.gateway_target.address.empty(),"neighbor_table");
	JSON ping_tests(std::vector<JSON>{}), dns_tests(std::vector<JSON>{});
	if(can_probe) {
		f.gateway_probe_available=gw.available; f.gateway_ping=gw.success;
		if(gw.available && gw.timed_out) ++f.icmp_timeouts;
		ping_tests.append(gateway_probe);
		std::istringstream targets(cfg.ping_targets); std::string target; int count=0; bool all_available=true;
		while(count<3 && targets>>target) {
			++count;
			ProbeResult p=icmp_probe(target,device,cfg.timeout);
			f.upstream_probe_available=f.upstream_probe_available||p.available;
			all_available=all_available&&p.available;
			f.upstream_ping=f.upstream_ping||p.success;
			if(p.available && p.timed_out) ++f.icmp_timeouts;
			ping_tests.append(probe_json("icmp_echo_upstream",target,device,p));
		}
		f.upstream_probe_set_complete=count>0 && all_available;
		ProbeResult local=dns_probe(cfg.dns_name,cfg.local_dns_server,"",std::min(cfg.timeout,3));
		f.local_dns_available=local.available; f.local_dns=local.success;
		JSON local_json=probe_json("dns_local",cfg.local_dns_server,"",local); local_json["name"]=cfg.dns_name; dns_tests.append(local_json);
		std::istringstream servers(cfg.dns_servers); std::string server; int servers_count=0; bool all_servers_available=true;
		while(servers_count<2 && servers>>server) {
			++servers_count;
			ProbeResult p=dns_probe(cfg.dns_name,server,device,std::min(cfg.timeout,3));
			f.external_dns_available=f.external_dns_available||p.available;
			all_servers_available=all_servers_available&&p.available;
			f.external_dns=f.external_dns||p.success;
			JSON external_json=probe_json("dns_external",server,device,p); external_json["name"]=cfg.dns_name; dns_tests.append(external_json);
		}
		f.external_dns_set_complete=servers_count>0 && all_servers_available;
	}

	s["gateway_probe_available"]=f.gateway_probe_available; s["gateway_reachable"]=f.gateway_ping;
	s["upstream_probe_available"]=f.upstream_probe_available; s["upstream_probe_set_complete"]=f.upstream_probe_set_complete; s["upstream_reachable"]=f.upstream_ping;
	s["local_dns_probe_available"]=f.local_dns_available; s["external_dns_probe_available"]=f.external_dns_available; s["external_dns_set_complete"]=f.external_dns_set_complete;
	s["local_dns_resolves"]=f.local_dns; s["external_dns_resolves"]=f.external_dns;
	long long icmp_rtt_total_ms=0;
	int icmp_replies=0;
	for(const auto& probe:ping_tests) {
		if(!probe["success"].to_bool()) continue;
		icmp_rtt_total_ms+=probe["duration_ms"].to_number();
		++icmp_replies;
	}
	s["icmp_timeout_seconds"]=cfg.timeout;
	s["icmp_timeouts"]=f.icmp_timeouts;
	s["icmp_replies"]=icmp_replies;
	if(icmp_replies) s["icmp_reply_average_rtt_ms"]=static_cast<double>(icmp_rtt_total_ms)/icmp_replies;
	s["ping_tests"]=ping_tests; s["dns_tests"]=dns_tests;
	Diagnosis result=classify_wan(f);
	out.diagnosis=result; out.checks=s;
	if (snapshots::phase(result, previous) != previous) {
		try {
			out.diagnostic_sample = snapshots::capture(cfg.wan, device, result, s);
		} catch (const std::exception&) {
			out.diagnostic_sample["capture_failed"] = true;
		}
	}
	out.rx_bytes=counter(device,"rx_bytes"); out.tx_bytes=counter(device,"tx_bytes");
	return out;
}

void Monitor::observe_outage_neighbor(const JSON& neighbor, bool at_outage_start) {
	if(neighbor.type()!=JSON::OBJECT || !neighbor["available"].to_bool()) return;
	const auto observed_at=neighbor["observed_at_ms"].to_number();
	if(observed_at<last_neighbor_sample_ms) return;
	last_neighbor_sample_ms=observed_at;
	const GatewayNeighborTarget target{neighbor["gateway"].to_string(),neighbor["device"].to_string()};
	if(target!=outage_neighbor_target) {
		outage_neighbor_target=target;
		neighbor_loss_observed=false;
		neighbor_return_observed=false;
	}
	const auto state=neighbor["state"].to_string();
	const bool missing=state=="missing" || state=="FAILED" || state=="INCOMPLETE";
	std::string stage;
	if(missing && !neighbor_loss_observed) {
		neighbor_loss_observed=true;
		if(!at_outage_start) stage="neighbor_unresolved";
	} else if(neighbor_loss_observed && !neighbor_return_observed &&
		(state=="REACHABLE" || state=="STALE") && !neighbor["mac"].to_string().empty()) {
		neighbor_return_observed=true;
		stage="neighbor_returned";
	}
	if(stage.empty()) return;
	JSON detail;
	detail["outage_id"]=evidence_outage_id;
	detail["stage"]=stage;
	detail["observed_at_ms"]=observed_at;
	detail["neighbor"]=neighbor;
	event("diagnostic_outage_observation",detail.dump_minified());
}

void Monitor::observe_outage_probes(const JSON& snapshot, OutageTransition transition) {
	const auto active_id=outage_statistics.active_id();
	if(transition==OutageTransition::started) {
		evidence_outage_id=active_id;
		outage_neighbor_target={};
		last_neighbor_sample_ms=0;
		neighbor_loss_observed=neighbor_return_observed=false;
		external_icmp_observed=external_dns_observed=false;
	}
	if(!evidence_outage_id) return;
	if(active_id || transition==OutageTransition::recovered)
		observe_outage_neighbor(snapshot["gateway_neighbor"],transition==OutageTransition::started);
	auto record_reply=[&](const JSON& probes, const char* method, const char* stage, bool& recorded) {
		if(recorded || probes.type()!=JSON::ARRAY) return;
		for(const auto& probe:probes) {
			if(probe["method"].to_string()!=method || !probe["success"].to_bool()) continue;
			JSON detail;
			detail["outage_id"]=evidence_outage_id;
			detail["stage"]=stage;
			detail["observed_at_ms"]=probe["observed_at_ms"];
			detail["target"]=probe["target"];
			detail["device"]=probe["device"];
			event("diagnostic_outage_observation",detail.dump_minified());
			recorded=true;
			break;
		}
	};
	record_reply(snapshot["ping_tests"],"icmp_echo_upstream","external_icmp_reply",external_icmp_observed);
	record_reply(snapshot["dns_tests"],"dns_external","external_dns_reply",external_dns_observed);
	if(!active_id && external_icmp_observed && external_dns_observed) evidence_outage_id=0;
}

void Monitor::apply(const ProbeSnapshot& result) {
	if(stop_signal || paused || !cfg.enabled) return;
	/* Do not turn the deliberately disrupted link into a new outage.
	 * Fresh healthy evidence ends the gap; the verification deadline still
	 * bounds it when the link does not come back. */
	if (coverage.state()==CoverageState::planned_wan_bounce) {
		if (!result.diagnosis.conclusive || result.diagnosis.connectivity_lost) {
			if(result.diagnosis.conclusive) recovery_machine.observe(true,false);
			else recovery_machine.verification_unknown_sample();
			next_check=std::chrono::steady_clock::now()+std::chrono::seconds(cfg.interval);
			return;
		}
	}
	const Diagnosis observed=probe_outage_confirmation.observe(result.diagnosis);
	const bool online_with_loss=observed.conclusive && !observed.connectivity_lost &&
		result.checks["icmp_timeouts"].to_number()>0;
	if(!online_with_loss) icmp_loss_streak=0;
	else if(icmp_loss_streak<2) ++icmp_loss_streak;
	first_check_completed=true;
	if(!result.gateway_target.address.empty()) last_gateway=result.gateway_target;
	diagnosis=observed.code; diagnosis_reason=observed.reason;
	if(icmp_loss_streak>=2 && diagnosis=="icmp_packet_loss") {
		diagnosis="icmp_packet_loss_repeated";
		diagnosis_reason="ICMP timeouts occurred in consecutive checks while external reachability still worked.";
	}
	diagnosis_confidence=observed.confidence; diagnosis_conclusive=observed.conclusive;
	last_check_available=true; last_check_walltime=std::time(nullptr); last_check_monotime=std::chrono::steady_clock::now();
	last_check_diagnosis=diagnosis; last_check_reason=diagnosis_reason;
	last_check_confidence=diagnosis_confidence; last_check_conclusive=diagnosis_conclusive;
	connectivity_lost=observed.connectivity_lost; dns_problem=observed.dns_problem;
	auto metric_now=std::chrono::steady_clock::now();
	CoverageState sample_coverage=!observed.conclusive?CoverageState::unknown:
		(connectivity_lost?CoverageState::confirmed_downtime:dns_problem?CoverageState::dns_degraded:CoverageState::available);
	transition_coverage(sample_coverage,metric_now);
	if (!observed.conclusive) {
		if (previous_sample_conclusive) ++condition_epoch;
		previous_sample_conclusive = false;
	} else {
		previous_sample_conclusive = true;
	}
	std::string device=result.checks["l3_device"].to_string();
	if(!device.empty() && device!=traffic_device) {
		traffic_load={};
		traffic_device=device;
		next_traffic_sample={};
	}
	if(observed.code=="connectivity_probe_suspected") traffic_before_suspicion=traffic_before_check;
	else if(!observed.connectivity_lost) traffic_before_suspicion=JSON();
	if(device!=previous_device) { have_previous_counters=false; rx_bps=0; tx_bps=0; previous_device=device; }
	if(!have_previous_counters) { rx_bps=0; tx_bps=0; }
	if(result.ubus_ok && !device.empty()) {
		double elapsed=std::chrono::duration<double>(metric_now-previous_metrics).count();
		if(have_previous_counters && elapsed>0 && result.rx_bytes>=previous_rx_bytes && result.tx_bytes>=previous_tx_bytes) {
			rx_bps=(long long)((result.rx_bytes-previous_rx_bytes)*8.0/elapsed);
			tx_bps=(long long)((result.tx_bytes-previous_tx_bytes)*8.0/elapsed);
		}
		previous_rx_bytes=result.rx_bytes; previous_tx_bytes=result.tx_bytes; previous_metrics=metric_now; have_previous_counters=true;
	} else {
		have_previous_counters=false; rx_bps=0; tx_bps=0;
	}
	JSON s=result.checks;
	if(online_with_loss) s["icmp_loss_repeated"]=icmp_loss_streak>=2;
	s["rx_bps"]=rx_bps; s["tx_bps"]=tx_bps; checks=s;
	if (observed.code!="connectivity_probe_suspected")
		diagnostics.observe(snapshots::phase(observed, diagnostics.state()), result.diagnostic_sample);
	JSON original_diagnosis; original_diagnosis["diagnosis"]=diagnosis;
	original_diagnosis["reason"]=diagnosis_reason; original_diagnosis["confidence"]=diagnosis_confidence;
	original_diagnosis["checks"]=checks;
	const auto wall_now_ms=std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
	auto outage_transition=outage_statistics.observe(diagnosis_conclusive,connectivity_lost,
		wall_now_ms,metric_now,diagnosis);
	if (outage_transition == OutageTransition::started)
		original_diagnosis["outage_id"] = static_cast<unsigned long long>(outage_statistics.active_id());
	// Automatic keepalive follows every conclusive diagnostic outage, independently
	// of the separate connectivity-lifecycle alert threshold.
	const bool arp_incident = confirmed_outage_triggers_arp_keepalive(diagnosis_conclusive, connectivity_lost);
	const bool arp_active_at_outage_start=arp_keepalive.active();
	const auto outage_condition_epoch=condition_epoch;
	const std::string outage_arp_mode=cfg.arp_keepalive_mode;
	update_arp_from_status(checks, arp_incident, original_diagnosis);
	const bool gateway_reachable=checks["gateway_reachable"].to_bool();
	const bool internet_reachable=checks["upstream_reachable"].to_bool() || checks["external_dns_resolves"].to_bool();
	arp_keepalive.observe_diagnosis(gateway_reachable,internet_reachable,wall_now_ms);
	if(outage_transition==OutageTransition::started) {
		const auto start_elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(metric_now-started).count();
		periodicity_samples.push_back({wall_now_ms, outage_condition_epoch,
			arp_active_at_outage_start, outage_arp_mode, true});
		while(periodicity_samples.size()>128) periodicity_samples.pop_front();
		JSON incident; incident["outage_id"]=static_cast<unsigned long long>(outage_statistics.active_id());
		incident["started_at_ms"]=wall_now_ms; incident["diagnosis"]=diagnosis;
		incident["arp_active"]=arp_active_at_outage_start; incident["arp_mode"]=outage_arp_mode;
		incident["condition_epoch"]=static_cast<unsigned long long>(outage_condition_epoch); incident["context_known"]=true;
		arp_keepalive.observe_outage(outage_statistics.active_id(), diagnosis, wall_now_ms);
		incident["reason"]=diagnosis_reason; incident["monotonic_elapsed_ms"]=start_elapsed;
		const bool probe_outage=diagnosis=="gateway_unreachable" || diagnosis=="upstream_unreachable";
		incident["traffic_before"]=probe_outage && traffic_before_suspicion.type()==JSON::OBJECT ?
			traffic_before_suspicion : traffic_before_check;
		incident["traffic_during"]=traffic_json(traffic_load,metric_now);
		traffic_before_suspicion=JSON();
		event("diagnostic_outage_started",incident.dump_minified());
	} else if(outage_transition==OutageTransition::recovered) {
		const auto& incident=outage_statistics.records().back();
		JSON summary; summary["outage_id"]=static_cast<unsigned long long>(incident.id);
		summary["started_at_ms"]=incident.started_at_ms; summary["ended_at_ms"]=incident.ended_at_ms;
		summary["observed_duration_ms"]=incident.observed_duration_ms;
		summary["diagnosis"]=incident.diagnosis; summary["recovered"]=true;
		event("diagnostic_outage_recovered",summary.dump_minified());
	}
	observe_outage_probes(checks,outage_transition);
	if(outage_transition!=OutageTransition::none) checkpoint_persistent_state(true);
    if(diagnosis!=previous_diagnosis) {
        event(previous_diagnosis=="starting"?"monitor_started":"diagnosis_changed",previous_diagnosis+" -> "+diagnosis+": "+diagnosis_reason);
        previous_diagnosis=diagnosis;
    }
	if(!observed.conclusive) {
		cancel_boot_bounce("inconclusive_sample");
		recovery_machine.verification_unknown_sample();
		next_check=metric_now+std::chrono::seconds(observed.code=="connectivity_probe_suspected"?1:cfg.interval);
		return;
	}
	if (!connectivity_lost) {
		cancel_boot_bounce("connectivity_restored");
		boot_bounce_attempts=0;
	}
	const std::string lifecycle_event=connectivity_lifecycle.observe(true,connectivity_lost,cfg.fail_count,cfg.recover_count);
	if(!lifecycle_event.empty()) {
		event(lifecycle_event,diagnosis+": "+diagnosis_reason);
		if(lifecycle_event=="initial_connectivity_failure" || lifecycle_event=="connectivity_lost") outage_connectivity_loss=true;
	}
	bool bad=connectivity_lost || dns_problem;
	if(bad) {
		++failures; successes=0;
		if(!outage && failures>=cfg.fail_count) {
			outage=true; ++outages; outage_started=std::chrono::steady_clock::now();
			if(!connectivity_lost) event("outage_started",diagnosis+": "+diagnosis_reason);
			sound(true);
			if(connectivity_lost) syslog::critical["wanguard"] << "WAN connectivity outage: " << diagnosis << ": " << diagnosis_reason << std::endl;
			else syslog::warning["wanguard"] << "WAN DNS degradation: " << diagnosis << ": " << diagnosis_reason << std::endl;
		}
	}
	else {
		if(successes<=cfg.recover_count) ++successes;
		failures=0;
		recovery_machine.verification_unknown_sample();
		if(successes==cfg.recover_count) {
			recovery_machine.end_outage();
			if(unlink(reboot_guard_path)<0 && errno!=ENOENT)
				logger::warning["wanguard"] << "Cannot clear reboot guard: " << std::strerror(errno) << std::endl;
			reboot_guard_warning=false;
		}
		if(successes>=cfg.recover_count && recovery_machine.observe(true,true)==RecoveryResult::verified)
			event("recovery_verified",active_recovery_action);
		if(outage && successes>=cfg.recover_count) {
			outage=false; ++recoveries; sound(false);
			if(!outage_connectivity_loss) event("outage_recovered",diagnosis);
			outage_connectivity_loss=false;
		}
	}
	if(bad) recovery_machine.observe(true,false);
	auto now=std::chrono::steady_clock::now();
	RecoveryGates gates;
	gates.enabled=cfg.enabled && !stop_signal && recovery_machine.can_retry(); gates.outage=outage; gates.conclusive=observed.conclusive;
	gates.connectivity_lost=connectivity_lost; gates.dns_problem=dns_problem; gates.allow_dns_recovery=cfg.recover_dns;
	gates.call_pending=recovery_call_pending; gates.action=cfg.recovery; gates.phase=recovery_machine.phase();
	gates.attempts=recovery_machine.outage_attempts(); gates.maximum_attempts=cfg.max_attempts;
	gates.minimum_outage_elapsed=std::chrono::duration_cast<std::chrono::seconds>(now-outage_started).count()>=cfg.min_outage;
	gates.cooldown_elapsed=std::chrono::duration_cast<std::chrono::seconds>(now-last_recovery).count()>=cfg.cooldown;
	if(recovery_allowed(gates) && !stop_signal) {
		if(cfg.recovery=="reboot") {
			const int error=arm_reboot_guard();
			if(error) {
				if(!reboot_guard_warning) {
					event("reboot_blocked",error==EEXIST?
						"Previous automatic reboot has not been followed by confirmed recovery.":
						std::string("Cannot store reboot guard: ")+std::strerror(error));
					logger::warning["wanguard"] << "Automatic reboot blocked: " << std::strerror(error) << std::endl;
					reboot_guard_warning=true;
				}
				next_check=metric_now+std::chrono::seconds(cfg.interval);
				return;
			}
		}
		if(cfg.recovery=="reboot") {
			if(!stop_signal && recovery_machine.begin(cfg.recovery)) {
				cancel_boot_bounce("another_recovery_action");
				last_recovery=now;
				active_recovery_action=cfg.recovery;
				recovery_call_pending=true;
				++config_generation;
				const auto request=++recovery_request;
				recovery_phase_started=now;
				event("recovery_started",cfg.recovery);
				syslog::warning["wanguard"] << "Automatic reboot: " << diagnosis << ": " << diagnosis_reason << std::endl;
				bus->call_async("system","reboot",JSON(),[this,request](const JSON&,bool ok) {
					if(request!=recovery_request) return;
					recovery_call_pending=false;
					if(recovery_machine.reboot_complete(ok)==RecoveryResult::requested)
						event("reboot_requested","system.reboot");
					else
						event("recovery_failed","System reboot request was not acknowledged; reboot guard remains armed.");
				});
			}
		} else {
			begin_interface_bounce("recovery_policy");
		}
	}
	if(!stop_signal && cfg.boot_bounce && connectivity_lost &&
	    recovery_machine.phase()==RecoveryPhase::idle && recovery_machine.can_retry() &&
	    boot_bounce_attempts<cfg.boot_bounce_max) {
		if(boot_bounce_window.arm(now)) {
			bounce_event("wan_bounce_scheduled","trigger=boot_bounce;interface="+cfg.wan+
				";reason="+diagnosis+";delay_seconds="+std::to_string(cfg.boot_bounce_delay));
		}
		BootBounceGate gate;
		gate.enabled=cfg.boot_bounce; gate.monitor_enabled=cfg.enabled; gate.paused=paused;
		gate.interface_configured=!cfg.wan.empty(); gate.conclusive=observed.conclusive;
		gate.connectivity_lost=connectivity_lost; gate.busy=recovery_call_pending;
		gate.attempts=boot_bounce_attempts; gate.maximum_attempts=cfg.boot_bounce_max;
		gate.seconds_since_ready=boot_bounce_window.elapsed(now);
		gate.delay_seconds=cfg.boot_bounce_delay;
		if(boot_bounce_allowed(gate)) begin_interface_bounce("boot_bounce");
	}
	next_check=metric_now+std::chrono::seconds(cfg.interval);
}
void Monitor::bounce_event(const std::string& type,const std::string& detail) {
	event(type,detail);
	syslog::warning["wanguard"] << type << ": " << detail << std::endl;
}

void Monitor::cancel_boot_bounce(const std::string& reason) {
	if(!boot_bounce_window.cancel()) return;
	bounce_event("wan_bounce_cancelled","trigger=boot_bounce;interface="+cfg.wan+";reason="+reason);
}

bool Monitor::begin_interface_bounce(const std::string& trigger) {
	if(stop_signal || recovery_call_pending) return false;
	if(!recovery_machine.begin("ifdown_ifup")) return false;
	const auto now=std::chrono::steady_clock::now();
	last_recovery=now;
	active_recovery_action="ifdown_ifup";
	recovery_call_pending=true;
	++config_generation;
	const auto request=++recovery_request;
	recovery_phase_started=now;
	recovery_interface=cfg.wan;
	up_requests=0;
	bounce_trigger=trigger;
	bounce_down_acknowledged=false;
	probe_outage_confirmation.reset();
	icmp_loss_streak=0;
	if(trigger=="boot_bounce") { ++boot_bounce_attempts; boot_bounce_window.cancel(); }
	else cancel_boot_bounce("another_recovery_action");
	outage_statistics.mark_unknown();
	++condition_epoch;
	transition_coverage(CoverageState::planned_wan_bounce,now);
	std::string detail="action=ifdown_ifup;trigger="+trigger+";interface="+recovery_interface+
		";reason="+(trigger=="manual_bounce"?"operator_request":diagnosis)+
		";diagnosis="+diagnosis+";attempt="+
		std::to_string(trigger=="boot_bounce"?boot_bounce_attempts:recovery_machine.outage_attempts());
	if(trigger=="boot_bounce") detail+=";maximum_attempts="+std::to_string(cfg.boot_bounce_max);
	bounce_event("wan_bounce_started",detail);
	if(bounce_trigger=="boot_bounce" && boot_bounce_attempts>=cfg.boot_bounce_max)
		bounce_event("wan_bounce_limit_reached","interface="+recovery_interface+";attempts="+
			std::to_string(boot_bounce_attempts)+";maximum_attempts="+std::to_string(cfg.boot_bounce_max));
	bus->call_async("network.interface."+recovery_interface,"down",JSON(),[this,request](const JSON&,bool ok) {
		if(request==recovery_request) complete_down(ok);
	});
	return true;
}
bool Monitor::bounce(std::string& error) {
	error.clear();
	if(stop_signal) { error="Daemon is stopping."; return false; }
	if(paused) { error="Monitoring is paused."; return false; }
	if(!cfg.enabled) { error="Monitoring is disabled."; return false; }
	if(cfg.wan.empty()) { error="WAN interface is not configured."; return false; }
	if(recovery_machine.phase()!=RecoveryPhase::idle || recovery_call_pending) {
		error="A recovery action is already running."; return false;
	}
	if(!begin_interface_bounce("manual_bounce")) {
		error="Could not start the WAN bounce."; return false;
	}
	return true;
}
void Monitor::complete_down(bool ok) {
	++recovery_request;
	recovery_call_pending=false;
	bounce_down_acknowledged=ok;
	recovery_machine.down_complete(ok);
	recovery_phase_started=std::chrono::steady_clock::now();
	if(!ok) event("recovery_down_unconfirmed","netifd down was not acknowledged; up will still be requested.");
}

void Monitor::complete_up(bool ok) {
	++recovery_request;
	recovery_call_pending=false;
	const auto now=std::chrono::steady_clock::now();
	recovery_phase_started=now;
	if(!ok && up_requests<2) {
		recovery_machine.retry_up();
		event("recovery_up_unconfirmed","netifd up was not acknowledged; retrying up.");
		return;
	}
	if(recovery_machine.up_complete(ok)==RecoveryResult::failed) {
		if(coverage.state()==CoverageState::planned_wan_bounce) transition_coverage(CoverageState::unknown,now);
		bounce_event("wan_bounce_failed","trigger="+bounce_trigger+";interface="+recovery_interface+";reason=up_not_acknowledged");
		event("recovery_failed","netifd up could not be confirmed");
		syslog::error["wanguard"] << "WAN recovery up could not be confirmed" << std::endl;
		return;
	}
	++config_generation;
	successes=0;
	next_check=now;
	bounce_event("wan_bounce_completed","trigger="+bounce_trigger+";interface="+recovery_interface+
		";up_acknowledged=true;down_acknowledged="+(bounce_down_acknowledged?"true":"false"));

	event("recovery_interface_up_requested",recovery_interface);
	if(stop_signal || paused || !cfg.enabled || recovery_interface!=cfg.wan) {
		recovery_machine.cancel_verification();
		if(coverage.state()==CoverageState::planned_wan_bounce) transition_coverage(CoverageState::unknown,now);
	}
}

void Monitor::tick() {
	const auto now=std::chrono::steady_clock::now();
	if(!stop_signal) {
		checkpoint_persistent_state(false);
		arp_keepalive.tick(now,std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::system_clock::now().time_since_epoch()).count());
	}
	auto phase=recovery_machine.phase();
	if(recovery_call_pending && now-recovery_phase_started>=std::chrono::seconds(5)) {
		if(phase==RecoveryPhase::requesting_down) complete_down(false);
		else if(phase==RecoveryPhase::requesting_up) complete_up(false);
		else if(phase==RecoveryPhase::requesting_reboot) {
			++recovery_request;
			recovery_call_pending=false;
			recovery_machine.reboot_complete(false);
			event("recovery_failed","System reboot acknowledgement timed out; reboot guard remains armed.");
		}
	}
	phase=recovery_machine.phase();
	if(phase==RecoveryPhase::waiting_up && now-recovery_phase_started>=std::chrono::seconds(2)) {
		recovery_machine.begin_up();
		recovery_call_pending=true;
		++up_requests;
		recovery_phase_started=now;
		const auto request=++recovery_request;
		bounce_event("wan_bounce_up_requested","trigger="+bounce_trigger+";interface="+recovery_interface+
			";reason=restore_interface;up_attempt="+std::to_string(up_requests)+
			";down_acknowledged="+(bounce_down_acknowledged?"true":"false"));
		bus->call_async("network.interface."+recovery_interface,"up",JSON(),[this,request](const JSON&,bool ok) {
			if(request==recovery_request) complete_up(ok);
		});
	}
	if(stop_signal) return;

	phase=recovery_machine.phase();
	if(phase==RecoveryPhase::verifying && now-recovery_phase_started>=std::chrono::seconds(cfg.verify_timeout)) {
		if(coverage.state()==CoverageState::planned_wan_bounce) {
			transition_coverage(CoverageState::unknown,now);
			++config_generation; // A sample begun during the bounce is not a new outage sample.
			next_check=now;
		}
		const auto result=recovery_machine.verification_timeout();
		if(result==RecoveryResult::failed)
			event("recovery_verification_failed","WAN was still unhealthy at the verification deadline.");
		else
			event("recovery_verification_timeout","WAN recovery remained inconclusive at the verification deadline.");
	}
	const bool may_measure=cfg.enabled && !paused && shutdown_ready() && phase!=RecoveryPhase::requesting_reboot && phase!=RecoveryPhase::requesting_down &&
		phase!=RecoveryPhase::waiting_up && phase!=RecoveryPhase::requesting_up;
	if(may_measure && !traffic_device.empty() && now>=next_traffic_sample) {
		next_traffic_sample=now+std::chrono::seconds(5);
		auto rx=read_counter(traffic_device,"rx_bytes"), tx=read_counter(traffic_device,"tx_bytes");
		if(rx && tx) traffic_load.observe(now,{*rx,*tx},
			coverage.state()==CoverageState::available && recovery_machine.phase()==RecoveryPhase::idle &&
			now-last_check_monotime<=std::chrono::seconds(cfg.interval+5));
		else traffic_load.reset_window();
	}
	const bool track_neighbor=may_measure && outage_statistics.active() && evidence_outage_id;
	const JSON& last_checks=checks;
	const bool using_last_gateway=track_neighbor &&
		(last_checks["gateway"].to_string()!=last_gateway.address || last_checks["l3_device"].to_string()!=last_gateway.device);
	for(const auto& update:neighbor_updates.read(track_neighbor?last_gateway:GatewayNeighborTarget{})) {
		observe_outage_neighbor(neighbor_json(update,last_gateway,using_last_gateway,"neighbor_update"));
	}
	if(worker_active && worker.wait_for(std::chrono::milliseconds(0))==std::future_status::ready) {
		try {
			auto result=worker.get();
			worker_active=false;
			if(may_measure && worker_generation==config_generation && !stop_signal) apply(result);
		} catch(const std::exception& e) {
			if(may_measure && worker_generation==config_generation && !stop_signal) {
				cancel_boot_bounce("probe_worker_failed");
				probe_outage_confirmation.reset();
				icmp_loss_streak=0;
				recovery_machine.verification_unknown_sample();
				++condition_epoch;
				if(coverage.state()!=CoverageState::planned_wan_bounce) transition_coverage(CoverageState::unknown,now);
				event("probe_worker_failed",e.what());
			}
		}
		worker_active=false;
	}
	if(coverage.state()==CoverageState::soft_start && startup_grace_remaining_seconds(started,now,cfg.startup_grace)==0)
		{ ++condition_epoch; transition_coverage(CoverageState::unknown,now); }
	if(paused && pause_duration_seconds && now>=pause_deadline) end_pause("automatic","pause duration elapsed");
	if(cfg.arp_keepalive_mode=="always" && !cfg.enabled && !arp_status_pending && now>=next_arp_status) {
		arp_status_pending=true; next_arp_status=now+std::chrono::seconds(5);
		bus->call_async("network.interface."+cfg.wan,"status",JSON(),[this](const JSON& status,bool ok) {
			arp_status_pending=false;
			if(ok) update_arp_from_status(status,false,JSON());
		});
	}

	if(!may_measure || stop_signal || !shutdown_ready() || recovery_call_pending) return;
	if(startup_grace_remaining_seconds(started,std::chrono::steady_clock::now(),cfg.startup_grace)>0) return;
	if(!worker_active && !status_pending && std::chrono::steady_clock::now()>=next_check) {
		traffic_before_check=traffic_json(traffic_load,std::chrono::steady_clock::now());
		status_pending=true;
		const auto generation=config_generation;
		const auto interface=cfg.wan;
		const auto config=cfg;
		bus->call_async("network.interface."+interface,"status",JSON(),[this,generation,config](const JSON& status,bool ok) {
			status_pending=false;
			if(stop_signal || !cfg.enabled || paused || generation!=config_generation) return;
			if(!ok) {
				ProbeSnapshot failed; failed.ubus_ok=false; failed.diagnosis={"ubus_unavailable","Could not read the WAN interface status from netifd.",false,false,false};
				failed.checks["status_source"]="ubus call failed"; apply(failed); return;
			}
			auto promise=std::make_shared<std::promise<ProbeSnapshot>>();
			worker=promise->get_future(); worker_active=true; worker_generation=generation;
			const auto target=last_gateway;
			const auto previous=diagnostics.state();
			try { std::thread([promise,status,config,target,previous]() { try { promise->set_value(collect(status,config,target,previous)); } catch(...) { promise->set_exception(std::current_exception()); } }).detach(); }
			catch(const std::exception& e) { worker_active=false; ProbeSnapshot failed; failed.diagnosis={"probe_worker_failed",e.what(),false,false,false}; apply(failed); }
		});
	}
	auto report_period=outage?std::chrono::seconds(300):std::chrono::seconds(900);
	if(now-last_heartbeat>=report_period) {
		long long duration=outage?std::chrono::duration_cast<std::chrono::seconds>(now-outage_started).count():0;
		event(outage?"outage_ongoing":"heartbeat",outage?"duration_seconds="+std::to_string(duration):"monitor process healthy; wan_diagnosis="+diagnosis);
		last_heartbeat=now;
	}
}
JSON Monitor::status() const {
    JSON j; j["state"]=diagnosis; j["reason"]=diagnosis_reason; j["outage"]=outage; j["checks"]=checks;
    auto now=std::chrono::steady_clock::now();
	const auto status_wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	j["status_at_ms"] = status_wall_ms;
	j["traffic_load"]=traffic_json(traffic_load,now);
	long long last_check_age=last_check_available?std::max<long long>(0,std::chrono::duration_cast<std::chrono::seconds>(now-last_check_monotime).count()):-1;
	const bool check_data_stale=coverage.state()==CoverageState::planned_wan_bounce || paused || !cfg.enabled || !last_check_available || diagnosis=="starting" || last_check_age>cfg.interval;
	j["confidence"]=(paused || !cfg.enabled)?"inconclusive":diagnosis_confidence;
	j["conclusive"]=!paused && cfg.enabled && diagnosis_conclusive;
	j["last_check_available"]=last_check_available;
	j["last_check_at"]=(long long)last_check_walltime;
	j["last_check_age_seconds"]=last_check_age;
	j["last_check_diagnosis"]=last_check_diagnosis; j["last_check_reason"]=last_check_reason;
	j["last_check_confidence"]=last_check_confidence; j["last_check_conclusive"]=last_check_conclusive;
	j["checks_stale"]=check_data_stale; j["connectivity_state_stale"]=check_data_stale;
	j["metrics_stale"]=check_data_stale; j["metrics_age_seconds"]=last_check_age;
	int grace_remaining=cfg.enabled?startup_grace_remaining_seconds(started,now,cfg.startup_grace):0;
    j["started_at"]=(long long)wall_started;
    j["startup_grace_seconds"]=cfg.startup_grace;
	j["startup_grace_remaining_seconds"]=grace_remaining;
	j["startup_grace_active"]=grace_remaining>0;
	j["monitor_enabled"]=cfg.enabled; j["paused"]=paused;
	if(paused) {
		j["pause_reason"]=pause_reason; j["pause_started_at"]=(long long)pause_wall_started;
		j["pause_elapsed_seconds"]=(long long)std::chrono::duration_cast<std::chrono::seconds>(now-pause_started).count();
		j["pause_duration_seconds"]=pause_duration_seconds;
		j["pause_remaining_seconds"]=pause_duration_seconds?std::max<long long>(0,std::chrono::duration_cast<std::chrono::seconds>(pause_deadline-now).count()):0;
	}
    j["uptime_seconds"]=(long long)std::chrono::duration_cast<std::chrono::seconds>(now-started).count();
	JSON session; session["id"] = session_id; session["started_at_ms"] = session_started_at_ms;
	session["elapsed_seconds"] = std::max<std::int64_t>(0, status_wall_ms - session_started_at_ms) / 1000.0;
	session["recovered_outages"] = outage_statistics.recovered_total() >= session_recovered_baseline ? outage_statistics.recovered_total() - session_recovered_baseline : 0;
	j["monitoring_session"] = session;
    j["outage_seconds"]=outage?(long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-outage_started).count():0;
    j["interface"]=cfg.wan; j["recovery_action"]=cfg.recovery;
    j["connectivity_lost"]=connectivity_lost; j["dns_problem"]=dns_problem;
    j["connectivity_state"]=connectivity_lifecycle.state(); j["ever_connected"]=connectivity_lifecycle.established();
    j["initial_connectivity_failures"]=connectivity_lifecycle.initial_failures_count();
    j["connectivity_losses"]=connectivity_lifecycle.losses_count();
    j["connectivity_establishments"]=connectivity_lifecycle.establishments_count();
    j["connectivity_restorations"]=connectivity_lifecycle.restorations_count();
	const auto active_duration=outage_statistics.active_duration_ms(now);
	JSON outage_summary;
	outage_summary["scope"]=cfg.persistent_history_path.empty()?"current_daemon_session":"retained_persistent_history_plus_current_session";
	outage_summary["confirmed_outages"]=static_cast<unsigned long long>(outage_statistics.confirmed_total());
	outage_summary["recovered_outages"]=static_cast<unsigned long long>(outage_statistics.recovered_total());
	outage_summary["active_outage"]=outage_statistics.currently_confirmed_down();
		outage_summary["unrecovered_incident"]=outage_statistics.active();
		outage_summary["unresolved_incidents_after_restart"] = outage_statistics.confirmed_total() > outage_statistics.recovered_total() + (outage_statistics.active() ? 1 : 0) ?
			outage_statistics.confirmed_total() - outage_statistics.recovered_total() - (outage_statistics.active() ? 1 : 0) : 0;
	outage_summary["active_duration_seconds"]=static_cast<double>(active_duration)/1000.0;
	outage_summary["total_observed_downtime_seconds"]=static_cast<double>(outage_statistics.downtime_total_ms())/1000.0;
	outage_summary["retained_incident_limit"]=OutageStatistics::retained_limit;
	JSON incidents(std::vector<JSON>{});
	double duration_sum=static_cast<double>(outage_statistics.completed_duration_total_ms())/1000.0;
	const auto& outage_records=outage_statistics.records();
	for(size_t i=0;i<outage_records.size();++i) {
		const auto& record=outage_records[i]; JSON item;
		item["id"]=static_cast<unsigned long long>(record.id);
		item["started_at_ms"]=record.started_at_ms; item["ended_at_ms"]=record.ended_at_ms;
		item["observed_duration_seconds"]=static_cast<double>(record.recovered?record.observed_duration_ms:(i+1==outage_records.size()?active_duration:record.observed_duration_ms))/1000.0;
		item["diagnosis"]=record.diagnosis; item["recovered"]=record.recovered;
		incidents.append(item);
	}
	outage_summary["recent_incidents"]=incidents;
	JSON diagnosis_counts;
	for(const auto& [name,count]:outage_statistics.diagnosis_counts())
		diagnosis_counts[name]=static_cast<unsigned long long>(count);
	outage_summary["diagnosis_counts"]=diagnosis_counts;
	outage_summary["completed_duration_sample_count"]=static_cast<unsigned long long>(outage_statistics.recovered_total());
	outage_summary["average_completed_duration_seconds"]=outage_statistics.recovered_total()?duration_sum/outage_statistics.recovered_total():0;
	outage_summary["shortest_completed_duration_seconds"]=static_cast<double>(outage_statistics.shortest_duration_ms())/1000.0;
	outage_summary["longest_completed_duration_seconds"]=static_cast<double>(outage_statistics.longest_duration_ms())/1000.0;
	outage_summary["latest_outage_started_at_ms"]=outage_records.empty()?0:outage_records.back().started_at_ms;
	outage_summary["latest_outage_ended_at_ms"]=outage_records.empty()?0:outage_records.back().ended_at_ms;
	JSON coverage_json=coverage_status(now);
	const auto wall_now_ms=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	double available=persistent_coverage.seconds(CoverageState::available,wall_now_ms);
	double degraded=persistent_coverage.seconds(CoverageState::dns_degraded,wall_now_ms);
	double downtime=persistent_coverage.seconds(CoverageState::confirmed_downtime,wall_now_ms);
	double tracked=persistent_coverage.elapsed_seconds(wall_now_ms);
	double known=available+degraded+downtime;
	coverage_json["available_seconds"]=available; coverage_json["dns_degraded_seconds"]=degraded;
	coverage_json["confirmed_downtime_seconds"]=downtime;
	coverage_json["planned_wan_bounce_seconds"]=persistent_coverage.seconds(CoverageState::planned_wan_bounce,wall_now_ms);
	coverage_json["tracking_elapsed_seconds"]=tracked;
	coverage_json["known_state_seconds"]=known;
	coverage_json["unknown_or_unmeasured_seconds"]=std::max(0.0,tracked-known);
	coverage_json["overall_measurement_coverage_percent"]=tracked>0?100.0*known/tracked:0.0;
	coverage_json["connectivity_availability_percent"]=(known-downtime)>0?100.0*(known-downtime)/known:0.0;
	coverage_json["history_start_at_ms"]=persistent_coverage.start_ms();
	coverage_json["history_truncated"]=persistent_coverage.truncated();
	coverage_json["scope"]=cfg.persistent_history_path.empty()?"current_daemon_session":"persistent_history_including_unknown_offline_gaps";
	j["coverage"]=coverage_json;
	auto make_arp_comparison = [&](std::int64_t window_ms, std::int64_t cutoff_ms) {
		JSON comparison;
		const auto period_samples = periodicity_samples_in_window(periodicity_samples, cutoff_ms, wall_now_ms);
		for(const auto& item:std::vector<std::pair<std::string,bool>>{{"passive",false},{"active",true}}) {
			const double tracked_context=persistent_coverage.tracked_seconds_for_arp(item.second,wall_now_ms,window_ms);
			const double measured_context=persistent_coverage.measured_seconds_for_arp(item.second,wall_now_ms,window_ms);
			const double downtime_context=persistent_coverage.downtime_seconds_for_arp(item.second,wall_now_ms,window_ms);
			std::uint64_t outage_starts=0;
			for(const auto& sample:period_samples) if(sample.arp_active==item.second) ++outage_starts;
			JSON value; value["tracked_seconds"]=tracked_context; value["measured_seconds"]=measured_context;
			value["confirmed_downtime_seconds"]=downtime_context;
			value["measurement_coverage_percent"]=tracked_context>0?100.0*measured_context/tracked_context:0.0;
			value["availability_percent"]=measured_context>0?100.0*(measured_context-downtime_context)/measured_context:0.0;
			value["retained_outage_starts"]=static_cast<unsigned long long>(outage_starts);
			value["outage_count_scope"]="bounded retained diagnostic outage start samples in this period";
			comparison[item.first]=value;
		}
		const double tracked_total=persistent_coverage.elapsed_seconds(wall_now_ms,window_ms);
		const double classified_total=comparison["passive"]["tracked_seconds"].to_number()+comparison["active"]["tracked_seconds"].to_number();
		comparison["unclassified_seconds"]=std::max(0.0,tracked_total-classified_total);
		return comparison;
	};
	JSON arp_comparison=make_arp_comparison(0,0);
	j["arp_activity_comparison"]=arp_comparison;
	j["diagnostic_outages"]=outage_summary;
	JSON windows;
	const std::vector<std::pair<std::string,long long>> window_specs={{"1h",3600},{"12h",43200},{"24h",86400},{"7d",604800},{"all",0}};
	for(const auto& [name,requested_seconds]:window_specs) {
		const auto requested_ms=requested_seconds?requested_seconds*1000:0;
		const double window_elapsed=persistent_coverage.elapsed_seconds(wall_now_ms,requested_ms);
		double w_available=persistent_coverage.seconds(CoverageState::available,wall_now_ms,requested_ms);
		double w_degraded=persistent_coverage.seconds(CoverageState::dns_degraded,wall_now_ms,requested_ms);
		double w_downtime=persistent_coverage.seconds(CoverageState::confirmed_downtime,wall_now_ms,requested_ms);
		const double w_known=w_available+w_degraded+w_downtime;
		JSON window;
		window["requested_seconds"]=requested_seconds;
		window["actual_tracking_seconds"]=window_elapsed;
		window["history_truncated"]=persistent_coverage.truncated();
		window["window_fully_available"]=requested_seconds==0 || window_elapsed>=requested_seconds;
		window["available_seconds"]=w_available;
		window["dns_degraded_seconds"]=w_degraded;
		window["confirmed_downtime_seconds"]=w_downtime;
		window["known_state_seconds"]=w_known;
		window["planned_wan_bounce_seconds"]=persistent_coverage.seconds(CoverageState::planned_wan_bounce,wall_now_ms,requested_ms);
		window["unknown_or_unmeasured_seconds"]=std::max(0.0,window_elapsed-w_known);
		window["measurement_coverage_percent"]=window_elapsed>0?100.0*w_known/window_elapsed:0.0;
		window["connectivity_availability_percent"]=w_known>0?100.0*(w_known-w_downtime)/w_known:0.0;
		std::uint64_t outage_count=0,recovered_count=0;
		double completed_seconds=0,shortest=0,longest=0;
		const auto cutoff_ms=requested_seconds?wall_now_ms-requested_ms:0;
		window["arp_activity_comparison"] = make_arp_comparison(requested_ms, cutoff_ms);
		bool details_truncated=outage_statistics.confirmed_total()>outage_records.size();
		for(const auto& record:outage_records) {
			if(cutoff_ms && record.started_at_ms<cutoff_ms) continue;
			++outage_count;
			if(record.recovered) {
				++recovered_count;
				const double seconds=record.observed_duration_ms/1000.0;
				completed_seconds+=seconds;
				shortest=shortest==0?seconds:std::min(shortest,seconds);
				longest=std::max(longest,seconds);
			}
		}
		if(requested_seconds==0) {
			outage_count=outage_statistics.confirmed_total();
			recovered_count=outage_statistics.recovered_total();
			completed_seconds=static_cast<double>(outage_statistics.completed_duration_total_ms())/1000.0;
			shortest=static_cast<double>(outage_statistics.shortest_duration_ms())/1000.0;
			longest=static_cast<double>(outage_statistics.longest_duration_ms())/1000.0;
		}
		window["confirmed_outages"]=outage_count;
		window["recovered_outages"]=recovered_count;
		window["incident_details_truncated"]=details_truncated;
		const bool active_in_window=outage_statistics.active() && !outage_records.empty() &&
			(!requested_seconds || outage_records.back().started_at_ms>=cutoff_ms);
		window["active_outage"]=active_in_window;
		window["average_completed_outage_seconds"]=recovered_count?completed_seconds/recovered_count:0;
		window["shortest_completed_outage_seconds"]=shortest;
		window["longest_completed_outage_seconds"]=longest;
		windows[name]=window;
	}
	const double session_elapsed = session_coverage.elapsed_seconds(wall_now_ms);
	const double session_available = session_coverage.seconds(CoverageState::available, wall_now_ms);
	const double session_degraded = session_coverage.seconds(CoverageState::dns_degraded, wall_now_ms);
	const double session_downtime = session_coverage.seconds(CoverageState::confirmed_downtime, wall_now_ms);
	const double session_known = session_available + session_degraded + session_downtime;
	const std::uint64_t session_outages = outage_statistics.confirmed_total() >= session_confirmed_baseline ? outage_statistics.confirmed_total() - session_confirmed_baseline : 0;
	const std::uint64_t session_recovered = outage_statistics.recovered_total() >= session_recovered_baseline ? outage_statistics.recovered_total() - session_recovered_baseline : 0;
	JSON session_window;
	session_window["requested_seconds"] = 0;
	session_window["actual_tracking_seconds"] = session_elapsed;
	session_window["available_history_since_ms"] = session_started_at_ms;
	session_window["window_fully_available"] = true;
	session_window["history_truncated"] = session_coverage.truncated();
	session_window["available_seconds"] = session_available;
	session_window["dns_degraded_seconds"] = session_degraded;
	session_window["confirmed_downtime_seconds"] = session_downtime;
	session_window["known_state_seconds"] = session_known;
	session_window["unknown_or_unmeasured_seconds"] = std::max(0.0, session_elapsed - session_known);
	session_window["measurement_coverage_percent"] = session_elapsed > 0 ? 100.0 * session_known / session_elapsed : 0.0;
	session_window["connectivity_availability_percent"] = session_known > 0 ? 100.0 * (session_known - session_downtime) / session_known : 0.0;
	session_window["confirmed_outages"] = std::max<std::uint64_t>(session_outages, outage_statistics.active() ? 1 : 0);
	session_window["recovered_outages"] = session_recovered;
	session_window["active_outage"] = outage_statistics.currently_confirmed_down();
	const auto session_window_ms=std::max<std::int64_t>(0,wall_now_ms-session_started_at_ms);
	session_window["arp_activity_comparison"] = make_arp_comparison(session_window_ms, session_started_at_ms);
	windows["session"] = session_window;
	j["statistics_windows"]=windows;
	JSON persistence;
	persistence["enabled"]=!cfg.persistent_history_path.empty();
	persistence["path"]=cfg.persistent_history_path;
	persistence["max_events"]=cfg.persistent_history_size;
	persistence["max_bytes"]=cfg.persistent_history_bytes;
	persistence["aggregate_scope"]=cfg.persistent_history_path.empty()?
		"current daemon session only; no persistent event history configured":
		"outage totals and coverage checkpoints persist across restarts; detailed events and recent incidents are bounded by configured limits";
	persistence["snapshot_path"]=cfg.persistent_history_path.empty()?"":cfg.persistent_history_path+".state";
	persistence["checkpoint_interval_seconds"]=60;
	persistence["snapshot_warning"]=persistent_state_warning;
	j["history_persistence"]=persistence;
	auto make_periodicity = [&](const std::deque<PeriodicitySample>& source, bool filter, bool active_state) {
		auto p = summarize_periodicity(source, filter, active_state);
		std::string status;
		if (p.interval_count < 2 && p.excluded_interval_count > 0) status = "conditions_not_comparable";
		else if (p.enough_samples) status = p.regular_spacing ? "confirmed_regular_spacing" : "sufficient_samples_irregular";
		else if (p.event_count < 3 || p.interval_count < 2) status = "insufficient_samples";
		else status = p.regular_spacing ? "possible_periodic_spacing" : "preliminary_irregular_spacing";
		JSON value; value["status"] = status; value["periodic"] = p.periodic;
		value["event_count"] = p.event_count; value["candidate_interval_count"] = p.candidate_interval_count;
		value["interval_count"] = p.interval_count; value["excluded_interval_count"] = p.excluded_interval_count;
		JSON exclusion_reasons(std::vector<JSON>{}); for(const auto& reason:p.excluded_interval_reasons) exclusion_reasons.append(JSON(reason));
		value["excluded_interval_reasons"] = exclusion_reasons;
		value["minimum_events"] = 5; value["preliminary_samples_required"] = 3;
		value["possible_periodic_pattern"] = p.possible_periodic;
		value["outlier_count"] = p.outlier_count; value["outlier_threshold_seconds"] = p.outlier_threshold_seconds;
		JSON outliers(std::vector<JSON>{}); for (double v : p.outlier_intervals_seconds) outliers.append(JSON(v));
		value["outlier_intervals_seconds"] = outliers;
		JSON intervals(std::vector<JSON>{}); for (double v : p.intervals_seconds) intervals.append(JSON(v));
		value["intervals_seconds"] = intervals;
		value["mean_seconds"] = p.mean_seconds; value["median_seconds"] = p.median_seconds;
		value["standard_deviation_seconds"] = p.standard_deviation_seconds;
		value["variation_percent"] = p.variation_percent; value["maximum_variation_percent"] = 10;
		value["retained_event_limit"] = 128; value["filter"] = filter ? (active_state ? "arp_active" : "arp_passive") : "all";
		value["confidence"] = p.enough_samples ? (p.regular_spacing ? "confirmed" : "sufficient_samples_irregular") :
			(p.possible_periodic ? "preliminary" : "insufficient_data");
		value["sample_definition"] = "One sample per contiguous conclusive diagnostic connectivity outage. Intervals crossing an ARP-state, monitoring-gap, or unknown-context boundary are excluded.";
		return value;
	};
	JSON period = make_periodicity(periodicity_samples, false, false);
	JSON periodicity_windows;
	for(const auto& [name,requested_seconds]:window_specs) {
		const auto cutoff_ms=requested_seconds?wall_now_ms-requested_seconds*1000:0;
		const auto samples=periodicity_samples_in_window(periodicity_samples, cutoff_ms, wall_now_ms);
		JSON value=make_periodicity(samples,false,false);
		value["arp_passive"]=make_periodicity(samples,true,false);
		value["arp_active"]=make_periodicity(samples,true,true);
		periodicity_windows[name]=value;
	}
	const auto session_samples=periodicity_samples_in_window(periodicity_samples, session_started_at_ms, wall_now_ms);
	JSON session_period=make_periodicity(session_samples,false,false);
	session_period["arp_passive"]=make_periodicity(session_samples,true,false);
	session_period["arp_active"]=make_periodicity(session_samples,true,true);
	periodicity_windows["session"]=session_period;
	period["arp_passive"] = make_periodicity(periodicity_samples, true, false);
	period["arp_active"] = make_periodicity(periodicity_samples, true, true);
	period["current_session"] = session_period;
	period["check_interval_seconds"] = cfg.interval;
	j["periodicity"]=period;
	j["periodicity_windows"]=periodicity_windows;
    j["recovery_phase"]=recovery_phase_name(recovery_machine.phase());
	j["boot_bounce_pending"]=boot_bounce_window.pending();
	j["boot_bounce_attempts"]=boot_bounce_attempts;
	if(boot_bounce_window.pending())
		j["boot_bounce_remaining_seconds"]=std::max<long long>(0,cfg.boot_bounce_delay-boot_bounce_window.elapsed(now));
	    j["check_in_progress"]=!paused && (status_pending || worker_active);
    j["rx_bps"]=rx_bps; j["tx_bps"]=tx_bps;
    j["outages"]=outages; j["recoveries"]=recoveries; j["recovery_attempts"]=recovery_machine.attempts();
	j["recovery_attempts_total"]=recovery_machine.attempts();
	j["recovery_attempts_current_outage"]=recovery_machine.outage_attempts();
	JSON arp_status=arp_keepalive.status(now);
	JSON periods=persisted_arp_activity_periods;
	if(periods.type()!=JSON::ARRAY) periods=JSON(std::vector<JSON>{});
	const auto& runtime_periods=arp_status["activity_periods"];
	if(runtime_periods.type()==JSON::ARRAY) {
		for(std::size_t i=0;i<runtime_periods.size();++i) {
			const auto started=runtime_periods[i]["started_at_ms"].to_number();
			bool seen=false;
			for(std::size_t k=0;k<periods.size();++k) if(periods[k]["started_at_ms"].to_number()==started) { seen=true; break; }
			if(!seen) periods.append(runtime_periods[i]);
		}
	}
	while(periods.size()>128) periods.erase(0);
	arp_status["activity_periods"]=periods;
	arp_status["activity_history_scope"]=cfg.persistent_history_path.empty()?"current daemon session":"persistent checkpointed history; gaps across daemon restarts are unknown";
	session["arp_requests"] = arp_status["requests_sent"].to_number() >= session_arp_requests_baseline ? arp_status["requests_sent"].to_number() - session_arp_requests_baseline : 0;
	session["arp_replies"] = arp_status["responses_received"].to_number() >= session_arp_replies_baseline ? arp_status["responses_received"].to_number() - session_arp_replies_baseline : 0;
	session["arp_timeouts"] = arp_status["timeouts"].to_number() >= session_arp_timeouts_baseline ? arp_status["timeouts"].to_number() - session_arp_timeouts_baseline : 0;
	session["arp_errors"] = arp_status["errors"].to_number() >= session_arp_errors_baseline ? arp_status["errors"].to_number() - session_arp_errors_baseline : 0;
	j["monitoring_session"] = session;
	j["monitoring_sessions"] = historical_sessions;
	j["arp_keepalive"]=arp_status;
	return j;
}
JSON Monitor::history() const {
	std::vector<JSON> result;
	std::vector<std::string> seen;
	if(!cfg.persistent_history_path.empty()) {
		for(const auto& line:read_persistent_events(cfg.persistent_history_path,
			static_cast<size_t>(cfg.persistent_history_bytes))) {
			try {
				JSON e=JSON::parse(line);
				std::string encoded=e.dump_minified();
				if(std::find(seen.begin(),seen.end(),encoded)==seen.end()) {
					seen.push_back(std::move(encoded));
					result.push_back(std::move(e));
				}
			} catch(...) {}
		}
	}
	for(const auto& e:events) {
		std::string encoded=e.dump_minified();
		if(std::find(seen.begin(),seen.end(),encoded)==seen.end()) {
			seen.push_back(std::move(encoded));
			result.push_back(e);
		}
	}
	return JSON(result);
}
JSON Monitor::arp_log() const { return arp_keepalive.log(); }
bool Monitor::start_session(std::string& error) {
	if (worker_active || status_pending) { error = "A measurement is in progress; start a new session after it completes."; return false; }
	const auto wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	checkpoint_persistent_state(true);
	const JSON previous_status = status();
	JSON previous_session = previous_status["monitoring_session"];
	previous_session["ended_at_ms"] = wall_ms;
	previous_session["statistics"] = previous_status["statistics_windows"]["session"];
	previous_session["periodicity"] = previous_status["periodicity"]["current_session"];
	JSON previous_arp;
	previous_arp["requests"] = previous_session["arp_requests"];
	previous_arp["replies"] = previous_session["arp_replies"];
	previous_arp["timeouts"] = previous_session["arp_timeouts"];
	previous_arp["errors"] = previous_session["arp_errors"];
	previous_session["arp"] = previous_arp;
	historical_sessions.append(previous_session);
	while (historical_sessions.size() > 32) historical_sessions.erase(0);
	session_started_at_ms = wall_ms;
	session_id = session_identifier(wall_ms);
	if (cfg.enabled) next_check = std::chrono::steady_clock::now();
	session_confirmed_baseline = outage_statistics.confirmed_total();
	session_recovered_baseline = outage_statistics.recovered_total();
	session_downtime_baseline_ms = outage_statistics.downtime_total_ms();
	const JSON arp = arp_keepalive.status(ArpKeepalive::Clock::now());
	session_arp_requests_baseline = arp["requests_sent"].to_number();
	session_arp_replies_baseline = arp["responses_received"].to_number();
	session_arp_timeouts_baseline = arp["timeouts"].to_number();
	session_arp_errors_baseline = arp["errors"].to_number();
	session_coverage.begin(coverage.state(), wall_ms);
	session_coverage.set_arp_context(arp_keepalive.active(), cfg.arp_keepalive_mode, wall_ms);
	event("monitoring_session_started", "session_id=" + session_id + "; started_at_ms=" + std::to_string(wall_ms));
	checkpoint_persistent_state(true);
	error.clear();
	return true;
}

bool Monitor::reset_history(std::string& error) {
	if (worker_active || status_pending) { error = "A measurement is in progress; reset history after it completes."; return false; }
	const std::string path = cfg.persistent_history_path;
	if (!path.empty()) {
		// Preflight every known persistent object before removing any of them.
		for (const auto& candidate : { path, path + ".state" }) {
			struct stat st{};
			if (lstat(candidate.c_str(), &st) < 0) {
				if (errno == ENOENT) continue;
				error = candidate + ": " + std::strerror(errno); return false;
			}
			if (!S_ISREG(st.st_mode)) { error = candidate + ": refusing to remove a non-regular history object"; return false; }
		}
	}
	if (!arp_keepalive.reset_history(error)) return false;
	if (!path.empty() && (!unlink_regular_history(path, error) || !unlink_regular_history(path + ".state", error))) return false;
	const auto now = std::chrono::steady_clock::now();
	const auto wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	const bool was_active = outage_statistics.active();
	const std::string active_diagnosis = diagnosis;
	diagnostics = {};
	events.clear(); periodicity_samples.clear(); historical_sessions = JSON(std::vector<JSON>{}); persisted_arp_activity_periods = JSON(std::vector<JSON>{});
	outage_statistics = OutageStatistics{}; evidence_outage_id=0; connectivity_lifecycle = ConnectionLifecycle{};
	persistent_state = JSON(); persistent_history_warning = false; persistent_state_warning = false;
	coverage.begin(coverage.state(), now);
	persistent_coverage.begin(coverage.state(), wall_ms);
	session_coverage.begin(coverage.state(), wall_ms);
	if (was_active && diagnosis_conclusive)
		outage_statistics.observe(true, true, wall_ms, now, active_diagnosis);
	session_started_at_ms = wall_ms; session_id = session_identifier(wall_ms);
	if (cfg.enabled) next_check = now;
	session_confirmed_baseline = session_recovered_baseline = session_downtime_baseline_ms = 0;
	session_arp_requests_baseline = session_arp_replies_baseline = session_arp_timeouts_baseline = session_arp_errors_baseline = 0;
	persistent_coverage.set_arp_context(arp_keepalive.active(), cfg.arp_keepalive_mode, wall_ms);
	session_coverage.set_arp_context(arp_keepalive.active(), cfg.arp_keepalive_mode, wall_ms);
	last_persistent_checkpoint = std::chrono::steady_clock::time_point{};
	event("monitoring_history_reset", "A new monitoring history began; UCI configuration and active keepalive state were preserved.");
	checkpoint_persistent_state(true);
	error.clear();
	return true;
}
