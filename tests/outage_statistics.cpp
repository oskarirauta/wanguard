#include "outage_statistics.hpp"
#include <cassert>
#include <chrono>

int main() {
	using Clock = OutageStatistics::Clock;
	OutageStatistics stats;
	const auto base = Clock::time_point{};
	const std::int64_t wall = 1796603713000LL;
	assert(stats.observe(true, true, wall, base, "gateway_unreachable") == OutageTransition::started);
	assert(stats.observe(true, false, wall + 30000, base + std::chrono::seconds(30), "healthy") == OutageTransition::recovered);
	assert(stats.observe(true, true, wall + 333000, base + std::chrono::seconds(333), "gateway_unreachable") == OutageTransition::started);
	assert(stats.observe(true, false, wall + 363000, base + std::chrono::seconds(363), "healthy") == OutageTransition::recovered);
	assert(stats.observe(true, true, wall + 666000, base + std::chrono::seconds(666), "gateway_unreachable") == OutageTransition::started);
	assert(stats.observe(true, false, wall + 696000, base + std::chrono::seconds(696), "healthy") == OutageTransition::recovered);
	assert(stats.confirmed_total() == 3);
	assert(stats.recovered_total() == 3);
	assert(!stats.active());
	assert(stats.downtime_total_ms() == 90000);
	assert(stats.completed_duration_total_ms() / 3 == 30000);
	assert(stats.shortest_duration_ms() == 30000 && stats.longest_duration_ms() == 30000);
	assert(stats.records().size() == 3);

	OutageStatistics unknown;
	assert(unknown.observe(true, true, wall, base, "upstream_unreachable") == OutageTransition::started);
	unknown.observe(true, true, wall + 10000, base + std::chrono::seconds(10), "upstream_unreachable");
	unknown.observe(false, false, wall + 20000, base + std::chrono::seconds(20), "probe_unavailable");
	assert(unknown.observe(true, false, wall + 90000, base + std::chrono::seconds(90), "healthy") == OutageTransition::recovered);
	assert(unknown.downtime_total_ms() == 20000); // The interval ends at the first inconclusive sample; later unknown time is excluded.

	OutageStatistics restored;
	ConfirmedOutage archived{42, wall, wall + 30000, 30000, "gateway_unreachable", true};
	restored.restore(archived);
	restored.restore(archived); // Replaying the same retained event must be idempotent.
	assert(restored.confirmed_total() == 1 && restored.recovered_total() == 1);
	assert(restored.downtime_total_ms() == 30000);
}
