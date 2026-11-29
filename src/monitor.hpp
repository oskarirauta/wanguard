#pragma once
#include <deque>
#include <string>
#include <chrono>
#include "json.hpp"

class Monitor {
public:
    Monitor();
    void tick();
    JSON status() const;
    JSON history() const;
    void reload();
    int interval() const;
private:
    struct Config {
        std::string wan = "wan";
        int interval = 10, fail_count = 3, recover_count = 2, timeout = 2;
        int history_size = 100, min_outage = 120, max_attempts = 1, cooldown = 1800;
        bool enabled = true, alert = false;
        std::string recovery = "none", dns_name = "example.com";
        std::string ping_targets = "1.1.1.1 8.8.8.8";
    } cfg;
    std::deque<JSON> events;
    JSON checks;
    std::string diagnosis = "starting";
    bool outage = false;
    int failures = 0, successes = 0, recoveries = 0, outages = 0;
    int recovery_attempts = 0;
    std::chrono::steady_clock::time_point started, outage_started, last_recovery;
    void event(const std::string& type, const std::string& detail);
    bool probe(const std::string& target, const std::string& device) const;
    void sound(bool on) const;
};
