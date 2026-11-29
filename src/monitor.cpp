#include "monitor.hpp"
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

std::unique_ptr<ubus> bus;
namespace {
std::string shell_quote(const std::string& s) { std::string o="'"; for(char c:s) { if(c=='\'') o += "'\\''"; else o += c; } return o+"'"; }
long long number(const std::string& s,long long d) { try { return std::stoll(s); } catch(...) { return d; } }
std::string option(UCI::PACKAGE& p,const char* type,const char* name,const char* key,const std::string& d) { try { if(p.contains(type) && p[type].contains(name) && p[type][name].contains(key)) return p[type][name][key].to_string(); } catch(...) {} return d; }
}

Monitor::Monitor(): started(std::chrono::steady_clock::now()), last_recovery(started-std::chrono::hours(24)) { reload(); }
void Monitor::reload() {
    try {
        UCI::PACKAGE p("wanguard");
        cfg.wan=option(p,"monitor","main","interface",cfg.wan);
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
    } catch(const std::exception& e) { logger::warning << "Cannot load UCI config: " << e.what() << std::endl; }
}
int Monitor::interval() const { return cfg.interval * 1000; }
bool Monitor::probe(const std::string& host) const {
    if(host.empty() || host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:")!=std::string::npos) return false;
    std::string cmd="ping -n -c 1 -W "+std::to_string(cfg.timeout)+" "+shell_quote(host)+" >/dev/null 2>&1";
    int r=std::system(cmd.c_str()); return r!=-1 && WIFEXITED(r) && WEXITSTATUS(r)==0;
}
void Monitor::sound(bool on) const {
    if(!cfg.alert) return;
    const char* path="/dev/console";
    std::ofstream console(path);
    if(console) console << (on ? '\a' : '\0') << std::flush;
}
void Monitor::event(const std::string& type,const std::string& detail) {
    JSON e; e["time"]=std::to_string((long long)time(nullptr)); e["type"]=type; e["diagnosis"]=diagnosis; e["detail"]=detail;
    events.push_back(e); while(events.size()>(size_t)cfg.history_size) events.pop_front();
    logger::info["wanguard"] << type << ": " << detail << std::endl;
}
void Monitor::tick() {
    if(!cfg.enabled) { diagnosis="disabled"; return; }
    JSON s; bool link=false, address=false;
    try {
        JSON wan=bus->call("network.interface."+cfg.wan,"status");
        try { link=wan["up"].to_bool(); } catch(...) { link=false; } address=wan["ipv4-address"].size()>0;
        s["interface_up"]=link; s["has_ipv4"]=address; s["wan_status"]=wan;
    } catch(...) { s["interface_up"]=false; s["has_ipv4"]=false; }
    std::istringstream targets(cfg.ping_targets); std::string target; bool upstream=false;
    while(targets>>target) upstream = probe(target) || upstream;
    bool dns=false; if(!cfg.dns_name.empty()) dns=(std::system(("nslookup "+shell_quote(cfg.dns_name)+" >/dev/null 2>&1").c_str())==0);
    s["upstream_reachable"]=upstream; s["dns_resolves"]=dns;
    diagnosis=!link?"interface_down":!address?"no_ipv4":!upstream?"upstream_unreachable":!dns?"dns_failure":"healthy";
    bool bad=diagnosis!="healthy"; checks=s;
    if(bad) { ++failures; successes=0; if(!outage && failures>=cfg.fail_count) { outage=true; ++outages; outage_started=std::chrono::steady_clock::now(); event("outage_started",diagnosis); sound(true); syslog::critical["wanguard"] << "WAN outage: " << diagnosis << std::endl; } }
    else { ++successes; failures=0; if(outage && successes>=cfg.recover_count) { outage=false; ++recoveries; sound(false); event("outage_recovered",diagnosis); } }
    if(outage && cfg.recovery!="none" && recovery_attempts<cfg.max_attempts) {
        auto now=std::chrono::steady_clock::now();
        if(std::chrono::duration_cast<std::chrono::seconds>(now-outage_started).count()>=cfg.min_outage && std::chrono::duration_cast<std::chrono::seconds>(now-last_recovery).count()>=cfg.cooldown) {
            ++recovery_attempts; last_recovery=now; event("recovery_started",cfg.recovery);
            try { if(cfg.recovery=="ifdown_ifup") { bus->call("network.interface."+cfg.wan,"down"); bus->call("network.interface."+cfg.wan,"up"); }
                  else if(cfg.recovery=="reboot") std::system("/sbin/reboot"); }
            catch(...) { event("recovery_failed",cfg.recovery); syslog::error["wanguard"] << "Recovery action failed" << std::endl; }
        }
    }
}
JSON Monitor::status() const {
    JSON j; j["state"]=diagnosis; j["outage"]=outage; j["checks"]=checks;
    j["uptime_seconds"]=(long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-started).count();
    j["outages"]=outages; j["recoveries"]=recoveries; j["recovery_attempts"]=recovery_attempts; return j;
}
JSON Monitor::history() const { std::vector<JSON> a; for(const auto& e:events) a.push_back(e); return JSON(a); }
