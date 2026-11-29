#include "monitor.hpp"
#include "diagnosis.hpp"
#include <fstream>
#include <sstream>
#include <cstdlib>
#include <cstdio>
#include <sys/wait.h>
#include <unistd.h>
#include "ubus.hpp"
#include "logger.hpp"
#include "syslog.hpp"
#include "uci.hpp"
#include <algorithm>
#include <ctime>
#include <memory>
#include <sys/ioctl.h>
#include <linux/kd.h>
#include <fcntl.h>

std::unique_ptr<ubus> bus;
namespace {
std::string shell_quote(const std::string& s) { std::string o="'"; for(char c:s) { if(c=='\'') o += "'\\''"; else o += c; } return o+"'"; }
long long number(const std::string& s,long long d) { try { size_t n=0; auto v=std::stoll(s,&n); return n==s.size()?v:d; } catch(...) { return d; } }
std::string option(UCI::PACKAGE& p,const char* type,const char* name,const char* key,const std::string& d) { try { if(p.contains(type) && p[type].contains(name) && p[type][name].contains(key)) return p[type][name][key].to_string(); } catch(...) {} return d; }
uint64_t counter(const std::string& device, const char* name) {
	if(device.empty() || device.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")!=std::string::npos) return 0;
	std::ifstream f("/sys/class/net/"+device+"/statistics/"+name);
	uint64_t value=0; f>>value; return value;
}
}

Monitor::Monitor(): started(std::chrono::steady_clock::now()), last_recovery(started-std::chrono::hours(24)), previous_metrics(started), last_heartbeat(started) { reload(); }
void Monitor::reload() {
    bool was_enabled=cfg.enabled;
    try {
        UCI::PACKAGE p("wanguard");
        cfg.wan=option(p,"monitor","main","interface",cfg.wan);
        if(cfg.wan.empty() || cfg.wan.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")!=std::string::npos) cfg.wan="wan";
        cfg.interval=std::clamp((int)number(option(p,"monitor","main","interval","10"),10),2,3600);
        cfg.fail_count=std::clamp((int)number(option(p,"monitor","main","failure_threshold","3"),3),1,20);
        cfg.recover_count=std::clamp((int)number(option(p,"monitor","main","recovery_threshold","2"),2),1,20);
        cfg.timeout=std::clamp((int)number(option(p,"monitor","main","timeout","2"),2),1,30);
        cfg.history_size=std::clamp((int)number(option(p,"history","limits","max_events","100"),100),10,1000);
        cfg.enabled=option(p,"monitor","main","enabled","1")!="0";
        cfg.alert=option(p,"alert","local","pcspeaker","0")=="1";
        cfg.recovery=option(p,"recovery","policy","action","none");
        if(cfg.recovery!="none" && cfg.recovery!="ifdown_ifup" && cfg.recovery!="reboot") cfg.recovery="none";
        cfg.min_outage=std::clamp((int)number(option(p,"recovery","policy","minimum_outage","120"),120),30,86400);
        cfg.max_attempts=std::clamp((int)number(option(p,"recovery","policy","max_attempts","1"),1),0,10);
        cfg.cooldown=std::clamp((int)number(option(p,"recovery","policy","cooldown","1800"),1800),60,86400);
        cfg.dns_name=option(p,"monitor","main","dns_name",cfg.dns_name);
        cfg.ping_targets=option(p,"monitor","main","ping_targets",cfg.ping_targets);
        if(was_enabled && !cfg.enabled) {
            if(outage) event("monitor_disabled",diagnosis);
            outage=false; failures=0; successes=0; sound(false);
            diagnosis="disabled";
        }
    } catch(const std::exception& e) { logger::warning << "Cannot load UCI config: " << e.what() << std::endl; }
}
int Monitor::interval() const { return cfg.interval * 1000; }
bool Monitor::probe(const std::string& host, const std::string& device) const {
    if(host.empty() || device.empty() || host.front()=='-' || host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:")!=std::string::npos) return false;
    std::string bind;
    if(!device.empty() && device.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-") == std::string::npos)
        bind = " -I " + shell_quote(device);
    std::string cmd="ping -n -c 1 -W "+std::to_string(cfg.timeout)+bind+" "+shell_quote(host)+" >/dev/null 2>&1";
    int r=std::system(cmd.c_str()); return r!=-1 && WIFEXITED(r) && WEXITSTATUS(r)==0;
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
    events.push_back(e); while(events.size()>(size_t)cfg.history_size) events.pop_front();
    logger::info["wanguard"] << type << ": " << detail << std::endl;
}
void Monitor::tick() {
    if(!cfg.enabled) { diagnosis="disabled"; return; }
    JSON s; bool link=false, carrier=true, address=false, has_route=false, gateway_reachable=false;
    std::string device, gateway;
    try {
        JSON wan=bus->call("network.interface."+cfg.wan,"status");
        try { link=wan["up"].to_bool(); } catch(...) { link=false; } address=wan["ipv4-address"].size()>0;
        try { device=wan["l3_device"].to_string(); } catch(...) {}
        if(!device.empty() && device.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-") == std::string::npos) {
            std::ifstream f("/sys/class/net/"+device+"/carrier");
            int value=1;
            if(f >> value) carrier=value==1;
        }
        try {
            JSON routes=wan["route"];
            for(size_t i=0;i<routes.size();++i) {
                if(routes[i]["target"].to_string()=="0.0.0.0" && (routes[i]["mask"].to_string().empty() || routes[i]["mask"].to_string()=="0.0.0.0")) {
                    has_route=true; gateway=routes[i]["nexthop"].to_string(); break;
                }
            }
        } catch(...) {}
        s["interface_up"]=link; s["has_ipv4"]=address; s["wan_status"]=wan;
    } catch(...) { s["interface_up"]=false; s["has_ipv4"]=false; }
    if(!gateway.empty()) gateway_reachable=probe(gateway,device);
    std::istringstream targets(cfg.ping_targets); std::string target; bool upstream=false; int target_count=0;
    while(target_count++<4 && targets>>target) upstream = probe(target,device) || upstream;
    bool dns=false; if(!cfg.dns_name.empty() && cfg.dns_name.front()!='-' && cfg.dns_name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") == std::string::npos)
        dns=(std::system(("timeout 4 nslookup "+shell_quote(cfg.dns_name)+" >/dev/null 2>&1").c_str())==0);
    s["physical_carrier"]=carrier; s["l3_device"]=device; s["gateway"]=gateway; s["gateway_reachable"]=gateway_reachable;
    s["has_default_route"]=has_route; s["upstream_reachable"]=upstream; s["dns_resolves"]=dns;
    diagnosis=classify_wan(carrier,link,address,has_route,gateway_reachable,upstream,dns);
    auto metric_now=std::chrono::steady_clock::now();
    uint64_t rx=counter(device,"rx_bytes"), tx=counter(device,"tx_bytes");
    double elapsed=std::chrono::duration<double>(metric_now-previous_metrics).count();
    if(have_previous_counters && elapsed>0 && rx>=previous_rx_bytes && tx>=previous_tx_bytes) {
        rx_bps=(long long)((rx-previous_rx_bytes)*8.0/elapsed);
        tx_bps=(long long)((tx-previous_tx_bytes)*8.0/elapsed);
    }
    previous_rx_bytes=rx; previous_tx_bytes=tx; previous_metrics=metric_now; have_previous_counters=true;
    s["rx_bps"]=rx_bps; s["tx_bps"]=tx_bps;
    bool bad=diagnosis!="healthy"; checks=s;
    if(diagnosis!=previous_diagnosis) {
        event(previous_diagnosis=="starting"?"monitor_started":"diagnosis_changed",previous_diagnosis+" -> "+diagnosis);
        previous_diagnosis=diagnosis;
    }
    if(bad) { ++failures; successes=0; if(!outage && failures>=cfg.fail_count) { outage=true; ++outages; outage_started=std::chrono::steady_clock::now(); event("outage_started",diagnosis); sound(true); syslog::critical["wanguard"] << "WAN outage: " << diagnosis << std::endl; } }
    else { ++successes; failures=0; if(outage && successes>=cfg.recover_count) { outage=false; ++recoveries; sound(false); event("outage_recovered",diagnosis); } }
    if(outage && cfg.recovery!="none" && recovery_attempts<cfg.max_attempts) {
        auto now=std::chrono::steady_clock::now();
        if(std::chrono::duration_cast<std::chrono::seconds>(now-outage_started).count()>=cfg.min_outage && std::chrono::duration_cast<std::chrono::seconds>(now-last_recovery).count()>=cfg.cooldown) {
            ++recovery_attempts; last_recovery=now; event("recovery_started",cfg.recovery);
            try { if(cfg.recovery=="ifdown_ifup") { bus->call("network.interface."+cfg.wan,"down"); bus->call("network.interface."+cfg.wan,"up"); }
                  else if(cfg.recovery=="reboot") bus->call("system","reboot"); }
            catch(...) { event("recovery_failed",cfg.recovery); syslog::error["wanguard"] << "Recovery action failed" << std::endl; }
        }
    }
    auto now=std::chrono::steady_clock::now();
    auto report_period=outage?std::chrono::seconds(300):std::chrono::seconds(900);
    if(now-last_heartbeat>=report_period) {
        long long duration=outage?std::chrono::duration_cast<std::chrono::seconds>(now-outage_started).count():0;
        event(outage?"outage_ongoing":"heartbeat",outage?"duration_seconds="+std::to_string(duration):"monitor healthy");
        last_heartbeat=now;
    }
}
JSON Monitor::status() const {
    JSON j; j["state"]=diagnosis; j["outage"]=outage; j["checks"]=checks;
    j["uptime_seconds"]=(long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-started).count();
    j["outage_seconds"]=outage?(long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-outage_started).count():0;
    j["interface"]=cfg.wan; j["recovery_action"]=cfg.recovery;
    j["rx_bps"]=checks["rx_bps"]; j["tx_bps"]=checks["tx_bps"];
    j["outages"]=outages; j["recoveries"]=recoveries; j["recovery_attempts"]=recovery_attempts; return j;
}
JSON Monitor::history() const { std::vector<JSON> a; for(const auto& e:events) a.push_back(e); return JSON(a); }
