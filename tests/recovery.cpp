#include "recovery.hpp"
#include <cassert>

int main() {
	RecoveryGates g;
	g.enabled=true; g.outage=true; g.conclusive=true; g.connectivity_lost=true;
	g.action="ifdown_ifup"; g.maximum_attempts=2;
	g.minimum_outage_elapsed=true; g.cooldown_elapsed=true;
	assert(recovery_allowed(g));
	g.enabled=false; assert(!recovery_allowed(g)); g.enabled=true;
	g.outage=false; assert(!recovery_allowed(g)); g.outage=true;
	g.conclusive=false; assert(!recovery_allowed(g)); g.conclusive=true;
	g.connectivity_lost=false; g.dns_problem=true; assert(!recovery_allowed(g));
	g.allow_dns_recovery=true; assert(recovery_allowed(g));
	g.call_pending=true; assert(!recovery_allowed(g)); g.call_pending=false;
	g.phase=RecoveryPhase::verifying; assert(!recovery_allowed(g)); g.phase=RecoveryPhase::idle;
	g.minimum_outage_elapsed=false; assert(!recovery_allowed(g)); g.minimum_outage_elapsed=true;
	g.cooldown_elapsed=false; assert(!recovery_allowed(g)); g.cooldown_elapsed=true;
	g.attempts=2; assert(!recovery_allowed(g)); g.attempts=0;
	g.action="none"; assert(!recovery_allowed(g)); g.action="ifdown_ifup";

	RecoveryMachine machine;
	assert(machine.phase()==RecoveryPhase::idle && machine.attempts()==0);
	assert(machine.begin("ifdown_ifup"));
	assert(machine.phase()==RecoveryPhase::requesting_down && machine.attempts()==1);
	assert(machine.down_complete(true)==RecoveryResult::none);
	assert(machine.phase()==RecoveryPhase::waiting_up);
	assert(machine.begin_up());
	assert(machine.phase()==RecoveryPhase::requesting_up);
	assert(machine.up_complete(true)==RecoveryResult::none);
	assert(machine.phase()==RecoveryPhase::verifying);
	assert(machine.observe(false,false)==RecoveryResult::none);
	assert(machine.phase()==RecoveryPhase::verifying); // Unknown measurements do not finish verification.
	assert(machine.observe(true,false)==RecoveryResult::none);
	assert(machine.phase()==RecoveryPhase::verifying);
	assert(machine.verification_timeout()==RecoveryResult::failed);
	assert(machine.can_retry());
	assert(machine.phase()==RecoveryPhase::idle); // A conclusive failure permits a cooldown-governed retry.
	assert(machine.begin("ifdown_ifup") && machine.attempts()==2);
	assert(machine.down_complete(false)==RecoveryResult::failed);
	assert(machine.phase()==RecoveryPhase::waiting_up);
	assert(machine.begin_up());
	machine.retry_up();
	assert(machine.phase()==RecoveryPhase::waiting_up && machine.begin_up());
	assert(machine.up_complete(true)==RecoveryResult::none);
	assert(machine.observe(true,true)==RecoveryResult::verified);
	g.attempts=machine.outage_attempts(); assert(!recovery_allowed(g)); // The policy gate caps retries.
	machine.end_outage();
	assert(machine.outage_attempts()==0 && machine.attempts()==2);
	g.attempts=machine.outage_attempts(); assert(recovery_allowed(g));
	RecoveryMachine reboot;
	assert(reboot.begin("reboot"));
	assert(reboot.reboot_complete(true)==RecoveryResult::requested);
	assert(reboot.phase()==RecoveryPhase::idle);

	RecoveryMachine verified;
	assert(verified.begin("ifdown_ifup"));
	verified.down_complete(true);
	assert(verified.observe(true,true)==RecoveryResult::none);
	assert(verified.phase()==RecoveryPhase::waiting_up); // Spontaneous recovery must not skip interface-up.
	verified.begin_up(); verified.up_complete(true);
	assert(verified.observe(true,true)==RecoveryResult::verified);
	assert(verified.phase()==RecoveryPhase::idle);

	RecoveryMachine timeout;
	timeout.begin("ifdown_ifup"); timeout.down_complete(true); timeout.begin_up(); timeout.up_complete(true);
	timeout.observe(true,false);
	timeout.verification_unknown_sample();
	assert(timeout.verification_timeout()==RecoveryResult::inconclusive);
	assert(timeout.phase()==RecoveryPhase::idle && !timeout.can_retry());
	timeout.end_outage();
	assert(timeout.can_retry());

	RecoveryMachine paused;
	paused.begin("ifdown_ifup"); paused.down_complete(true); paused.begin_up(); paused.up_complete(true);
	assert(paused.phase()==RecoveryPhase::verifying);
	assert(paused.cancel_verification());
	assert(paused.phase()==RecoveryPhase::idle);
	assert(!paused.cancel_verification());

	BootBounceGate b;
	b.enabled=true; b.monitor_enabled=true; b.interface_configured=true; b.conclusive=true;
	b.connectivity_lost=true; b.maximum_attempts=3; b.delay_seconds=180; b.seconds_since_ready=180;
	assert(boot_bounce_allowed(b));
	b.seconds_since_ready=179; assert(!boot_bounce_allowed(b)); b.seconds_since_ready=180;
	b.attempts=3; assert(!boot_bounce_allowed(b)); b.attempts=2; assert(boot_bounce_allowed(b));
	b.connectivity_lost=false; assert(!boot_bounce_allowed(b)); b.connectivity_lost=true;
	b.conclusive=false; assert(!boot_bounce_allowed(b)); b.conclusive=true;
	b.paused=true; assert(!boot_bounce_allowed(b)); b.paused=false;
	b.monitor_enabled=false; assert(!boot_bounce_allowed(b)); b.monitor_enabled=true;
	b.interface_configured=false; assert(!boot_bounce_allowed(b)); b.interface_configured=true;
	b.busy=true; assert(!boot_bounce_allowed(b)); b.busy=false;
	b.enabled=false; assert(!boot_bounce_allowed(b)); b.enabled=true;
	assert(boot_bounce_allowed(b));
	BootBounceWindow window;
	using namespace std::chrono_literals;
	auto now=BootBounceWindow::Clock::time_point{}+6h;
	assert(!window.pending() && window.elapsed(now)==0); // Daemon uptime is not outage time.
	assert(window.arm(now) && window.elapsed(now)==0);
	assert(!window.arm(now+179s) && window.elapsed(now+179s)==179);
	assert(window.cancel()); // Healthy or inconclusive sample invalidates the first outage.
	assert(window.arm(now+1h) && window.elapsed(now+1h)==0);
	assert(window.elapsed(now+1h+180s)==180);

}
