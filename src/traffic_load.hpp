#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>

class TrafficLoad {
public:
	using Clock = std::chrono::steady_clock;
	using Rates = std::array<double, 2>;
	using Counters = std::array<std::uint64_t, 2>;
	struct Sample {
		Clock::time_point at;
		Rates bps, observed_peak_bps, idle_bps;
		const char* level;
	};

	void reset_window() {
		points.clear();
		latest.reset();
		level=candidate=-1;
	}

	void observe(Clock::time_point now, Counters bytes, bool learn) {
		using namespace std::chrono_literals;
		if(!points.empty() && (now-points.back().at>8s ||
		    bytes[0]<points.back().bytes[0] || bytes[1]<points.back().bytes[1]))
			reset_window();
		if(learn && !first_healthy_sample) first_healthy_sample=now;
		points.push_back({now,bytes,learn});
		while(points.size()>1 && now-points[1].at>=30s) points.pop_front();
		if(points.size()>2 && points.back().learn && points[points.size()-2].learn &&
		    points[points.size()-3].learn) {
			auto last=rate(points[points.size()-2],points.back());
			auto previous=rate(points[points.size()-3],points[points.size()-2]);
			for(size_t i=0;i<2;++i) {
				const double sustained=std::min(last[i],previous[i]);
				if(sustained>=256000) peaks[i]=std::max(peaks[i],sustained);
			}
		}
		if(now-points.front().at<30s) return;
		auto bps=rate(points.front(),points.back());
		if(first_healthy_sample && points.front().at-*first_healthy_sample>=3min &&
		    learn && bps[0]<=idle_ceiling && bps[1]<=idle_ceiling &&
		    now-last_quiet>=30s && std::all_of(points.begin(),points.end(),[](const auto& p){return p.learn;})) {
			last_quiet=now;
			for(size_t i=0;i<2;++i) {
				quiet[i].push_back(bps[i]);
				if(quiet[i].size()>24) quiet[i].pop_front();
				if(quiet[i].size()<3) continue;
				auto sorted=quiet[i];
				std::sort(sorted.begin(),sorted.end());
				const double target=std::clamp(sorted[sorted.size()/4]*1.5+8000,8000.,idle_ceiling);
				idle[i]=idle[i]==0 || target<idle[i]?target:idle[i]+(target-idle[i])*0.125;
			}
		}
		int next=-1;
		if(idle[0] && idle[1] && bps[0]<=idle[0] && bps[1]<=idle[1]) next=0;
		else if((peaks[0] || bps[0]<=idle[0]) && (peaks[1] || bps[1]<=idle[1]) && (peaks[0] || peaks[1])) {
			const double fraction=std::max(peaks[0]?bps[0]/peaks[0]:0,peaks[1]?bps[1]/peaks[1]:0);
			next=fraction>=0.8?4:fraction>=0.5?3:fraction>=0.2?2:1;
		}
		if(next==candidate) level=next;
		candidate=next;
		constexpr const char* labels[]={"idle","low","moderate","busy","high"};
		latest=Sample{now,bps,peaks,idle,level<0?"unknown":labels[level]};
	}

	std::optional<Sample> sample(Clock::time_point now) const {
		if(latest && now-latest->at<=std::chrono::seconds(10)) return latest;
		return std::nullopt;
	}

private:
	struct Point { Clock::time_point at; Counters bytes; bool learn; };
	static Rates rate(const Point& before,const Point& after) {
		const double elapsed=std::chrono::duration<double>(after.at-before.at).count();
		if(elapsed<=0) return {};
		return {(after.bytes[0]-before.bytes[0])*8.0/elapsed,(after.bytes[1]-before.bytes[1])*8.0/elapsed};
	}
	static constexpr double idle_ceiling=128000;
	std::deque<Point> points;
	std::array<std::deque<double>,2> quiet;
	std::optional<Clock::time_point> first_healthy_sample;
	Clock::time_point last_quiet{};
	Rates peaks{},idle{};
	std::optional<Sample> latest;
	int level=-1,candidate=-1;
};
