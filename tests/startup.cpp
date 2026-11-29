#include "startup.hpp"
#include <cassert>

int main() {
	auto start=std::chrono::steady_clock::time_point{};
	assert(startup_grace_remaining_seconds(start,start,120)==120);
	assert(startup_grace_remaining_seconds(start,start+std::chrono::seconds(1),120)==119);
	assert(startup_grace_remaining_seconds(start,start+std::chrono::milliseconds(119500),120)==1);
	assert(startup_grace_remaining_seconds(start,start+std::chrono::seconds(120),120)==0);
	assert(startup_grace_remaining_seconds(start,start+std::chrono::hours(1),120)==0);
	assert(startup_grace_remaining_seconds(start,start,0)==0);
	assert(startup_grace_remaining_seconds(start,start,-1)==0);
}
