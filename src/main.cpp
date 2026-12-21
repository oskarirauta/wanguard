#include "monitor.hpp"
#include "ubus.hpp"
#include "logger.hpp"
#include "uci.hpp"
#include "signal.hpp"
#include "uloop.hpp"
#include "usage.hpp"
#include <chrono>
#include <csignal>
#include <ctime>
#include <iostream>
#include <memory>
#include <limits>

#ifndef WANGUARD_VERSION
#define WANGUARD_VERSION "0.9.27"
#endif

extern std::unique_ptr<ubus> bus;
namespace {
volatile std::sig_atomic_t received_signal=0;
SIG daemon_signals={
	.TERM=[](int signal){ received_signal=signal; },
	.INT=[](int signal){ received_signal=signal; }
};
}

int main(int argc,char** argv) {
    usage_t usage={
        .args={argc,argv},
        .info={
            .name="wanguard",
            .version=WANGUARD_VERSION,
            .author="Oskari Rauta",
            .copyright="2026, Oskari Rauta",
            .usage="[options]",
            .options_title="\nOptions:",
            .description="\nOpenWrt WAN connection monitor. Runtime policy and probe targets are configured through UCI.\n"
        },
        .options={
            {"help",{.key="h",.word="help",.desc="Show this help and exit"}},
            {"verbose",{.key="v",.word="verbose",.desc="Enable verbose event logging"}},
            {"debug",{.key="d",.word="debug",.desc="Enable debug logging"}},
            {"version",{.key="V",.word="version",.desc="Show version and exit"}}
        }
    };

    if(usage["help"]) {
        std::cout << usage << "\n" << usage.help() << std::endl;
        return 0;
    }
    if(usage["version"]) {
        std::cout << usage.version() << std::endl;
        return 0;
    }
    if(!usage.validated) {
        std::cerr << "Command-line argument errors:\n" << usage.errors() << "\n" << usage.help() << std::endl;
        return 2;
    }

    if(usage["debug"])
        logger::loglevel(logger::debug);
    else if(usage["verbose"])
        logger::loglevel(logger::verbose);

    const auto process_started=std::chrono::steady_clock::now();
    const auto process_wall_started=std::time(nullptr);
    logger::prefix="wanguard";
    std::unique_ptr<Monitor> monitor;
    try {
        daemon_signals.install();
        bus=std::make_unique<ubus>();
        monitor=std::make_unique<Monitor>(process_started,process_wall_started,received_signal);
        bus->add_object("wanguard", {
            { .name="status", .cb=[&monitor](const std::string&,const JSON&,JSON& r){
                r=monitor->status();
                r["version"]=WANGUARD_VERSION;
            } },
            { .name="snapshots", .cb=[&monitor](const std::string&,const JSON&,JSON& r){ r=monitor->snapshots_data(); } },
            { .name="history", .cb=[&monitor](const std::string&,const JSON&,JSON& r){ r["events"]=monitor->history(); } },
            { .name="arp_log", .cb=[&monitor](const std::string&,const JSON&,JSON& r){ r=monitor->arp_log(); } },
            { .name="start_session", .cb=[&monitor](const std::string&,const JSON&,JSON& r){ std::string error; const bool ok=monitor->start_session(error); r["ok"]=ok; if(!ok) r["error"]=error; } },
            { .name="reset_history", .cb=[&monitor](const std::string&,const JSON&,JSON& r){ std::string error; const bool ok=monitor->reset_history(error); r["ok"]=ok; if(!ok) r["error"]=error; } },
            { .name="reload", .cb=[&monitor](const std::string&,const JSON&,JSON& r){ std::string error;
                const bool ok=monitor->reload(error);
                r["ok"]=ok;
                if(!ok) r["error"]=error; } },
            { .name="pause", .cb=[&monitor](const std::string&,const JSON& args,JSON& r){
                long long duration=0; std::string reason;
                try { if(args.contains("duration")) duration=args["duration"].to_number(); } catch(...) { duration=-1; }
                try { if(args.contains("reason")) reason=args["reason"].to_string(); } catch(...) {}
                std::string error;
                bool ok=duration>=0 && duration<=604800 && monitor->pause(reason,static_cast<int>(duration),error);
                r["ok"]=ok; if(!ok) r["error"]=error.empty()?"Pause duration is invalid.":error;
            } },
            { .name="resume", .cb=[&monitor](const std::string&,const JSON& args,JSON& r){
                std::string reason; try { if(args.contains("reason")) reason=args["reason"].to_string(); } catch(...) {}
                std::string error; bool ok=monitor->resume(reason,error);
                r["ok"]=ok; if(!ok) r["error"]=error;
            } },
            { .name="bounce", .cb=[&monitor](const std::string&,const JSON&,JSON& r){
                std::string error; bool ok=monitor->bounce(error);
                r["ok"]=ok; if(!ok) r["error"]=error;
            } }
        });
        uloop::task::add([&monitor]() -> int {
            monitor->tick();
            if(received_signal && monitor->shutdown_ready()) {
                monitor->shutdown(SIG::to_string(received_signal));
                // ubus owns uloop timers and file descriptors. Tear it down
                // while uloop is still initialized, before run() calls
                // uloop_done(); the global unique_ptr otherwise outlives it.
                bus.reset();
                uloop::exit(0);
                return 1000;
            }
            return monitor->interval();
        }, 0);
        uloop::run();
        monitor->shutdown(received_signal?SIG::to_string(received_signal):"event_loop_exit");
        // process is about to exit; leave installed handlers in place during
        // static teardown rather than changing signal disposition mid-cleanup.
    } catch(const std::exception& e) {
        if(monitor) monitor->shutdown("exception");
        // Construction may have initialized uloop even if startup failed.
        bus.reset();
        logger::error << "Startup failed: " << e.what() << std::endl;
        return 1;
    }
    return 0;
}
