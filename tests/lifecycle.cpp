#include "lifecycle.hpp"
#include <cassert>

int main() {
	ConnectionLifecycle intermittent;
	assert(intermittent.observe(true,true,2,2).empty());
	assert(intermittent.observe(true,false,2,2).empty());
	assert(intermittent.observe(true,true,2,2).empty()); // Healthy evidence resets a partial failure streak.
	assert(intermittent.observe(true,true,2,2)=="initial_connectivity_failure");

	ConnectionLifecycle lifecycle;
	assert(lifecycle.state()==std::string("acquiring"));
	assert(lifecycle.observe(false,true,2,2).empty());
	assert(lifecycle.observe(true,true,2,2).empty());
	assert(lifecycle.observe(true,true,2,2)=="initial_connectivity_failure");
	assert(lifecycle.state()==std::string("initial_failure"));
	assert(lifecycle.initial_failures_count()==1 && lifecycle.losses_count()==0);
	assert(lifecycle.observe(false,false,2,2).empty());
	assert(lifecycle.failure_active()); // An inconclusive cycle changes no lifecycle state.
	assert(lifecycle.observe(true,false,2,2).empty());
	assert(lifecycle.observe(true,false,2,2)=="connectivity_established");
	assert(lifecycle.state()==std::string("online"));
	assert(lifecycle.established() && !lifecycle.failure_active());
	assert(lifecycle.establishments_count()==1 && lifecycle.restorations_count()==0);
	assert(lifecycle.observe(true,true,2,2).empty());
	assert(lifecycle.observe(true,true,2,2)=="connectivity_lost");
	assert(lifecycle.state()==std::string("offline"));
	assert(lifecycle.losses_count()==1);
	assert(lifecycle.observe(true,false,2,2).empty());
	assert(lifecycle.observe(true,false,2,2)=="connectivity_restored");
	assert(lifecycle.state()==std::string("online"));
	assert(lifecycle.restorations_count()==1);
	assert(lifecycle.observe(true,false,2,2).empty());
	assert(lifecycle.establishments_count()==1 && lifecycle.losses_count()==1 && lifecycle.restorations_count()==1);
	assert(lifecycle.observe(true,true,2,2).empty());
	assert(lifecycle.observe(true,true,2,2)=="connectivity_lost");
	lifecycle.suspend();
	assert(lifecycle.state()==std::string("offline")); // Pause preserves the last known state.
	assert(lifecycle.observe(true,false,2,2).empty());
	assert(lifecycle.state()==std::string("offline")); // One resumed success is not yet a restoration.
	assert(lifecycle.observe(true,false,2,2)=="connectivity_restored");
	assert(lifecycle.state()==std::string("online"));
}
