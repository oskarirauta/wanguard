#pragma once

#include <algorithm>
#include <chrono>

inline int startup_grace_remaining_seconds(std::chrono::steady_clock::time_point started,
		std::chrono::steady_clock::time_point now,int grace_seconds) {
	if(grace_seconds<=0 || now>=started+std::chrono::seconds(grace_seconds)) return 0;
	auto remaining=started+std::chrono::seconds(grace_seconds)-now;
	auto milliseconds=std::chrono::duration_cast<std::chrono::milliseconds>(remaining).count();
	return static_cast<int>(std::max<long long>(1,(milliseconds+999)/1000));
}
