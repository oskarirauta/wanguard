#include "traffic_load.hpp"
#include <cassert>
#include <string_view>

int main() {
	using namespace std::chrono_literals;
	TrafficLoad load;
	TrafficLoad::Counters counters{};
	auto now=TrafficLoad::Clock::time_point{}+1h;
	load.observe(now,counters,true);
	auto run=[&](int intervals, std::uint64_t down_bps, std::uint64_t up_bps, bool learn=true) {
		for(int i=0;i<intervals;++i) {
			now+=5s;
			counters[0]+=down_bps*5/8;
			counters[1]+=up_bps*5/8;
			load.observe(now,counters,learn);
		}
		return *load.sample(now);
	};
	auto startup_quiet=run(35,0,0);
	assert(startup_quiet.idle_bps[0]==0 && std::string_view(startup_quiet.level)!="idle");
	auto streaming=run(24,4000000,200000);
	assert(streaming.idle_bps[0]==0 && std::string_view(streaming.level)!="idle");
	auto quiet=run(25,64000,32000);
	assert(std::string_view(quiet.level)=="idle");
	auto quieter=run(42,16000,8000);
	assert(quieter.idle_bps[0]<quiet.idle_bps[0]);
	auto speedtest=run(8,940000000,940000000);
	assert(speedtest.observed_peak_bps[0]==940000000 && std::string_view(speedtest.level)=="high");
	run(8,16000,8000);
	auto burst=run(1,188000000,8000); // One second at 940 Mbit/s in a five-second sample.
	assert(burst.bps[0]<32000000 && std::string_view(burst.level)!="high");
	auto no_learning=run(8,1000000000,1000000000,false);
	assert(no_learning.observed_peak_bps[0]==940000000);
	assert(!load.sample(now+11s));
	load.observe(now+12s,{},true);
	assert(!load.sample(now+12s));
}
