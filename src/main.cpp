#include "monitor.hpp"
#include "ubus.hpp"
#include "logger.hpp"
#include "uci.hpp"
#include <chrono>
#include <ctime>
#include <memory>

extern std::unique_ptr<ubus> bus;
int main() {
    const auto process_started=std::chrono::steady_clock::now();
    const auto process_wall_started=std::time(nullptr);
    logger::prefix="wanguardd";
    try {
        bus=std::make_unique<ubus>();
        Monitor monitor(process_started,process_wall_started);
        bus->add_object("wanguard", {
            { .name="status", .cb=[&monitor](const std::string&,const JSON&,JSON& r){ r=monitor.status(); } },
            { .name="history", .cb=[&monitor](const std::string&,const JSON&,JSON& r){ r["events"]=monitor.history(); } },
            { .name="reload", .cb=[&monitor](const std::string&,const JSON&,JSON& r){ monitor.reload(); r["ok"]=true; } }
        });
        uloop::task::add([&monitor]() -> int { monitor.tick(); return monitor.interval(); }, 0);
        uloop::run();
    } catch(const std::exception& e) {
        logger::error << "Startup failed: " << e.what() << std::endl;
        return 1;
    }
    return 0;
}
