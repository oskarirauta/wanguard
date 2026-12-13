# WanGuard operations and maintenance

## Versioning and releases

WanGuard remains in beta throughout the `0.9.x` series; the patch component may
increase beyond 9 (for example, `0.9.11` or `0.9.20`). Do not promote the
project to `1.0.0` unless the project owner explicitly approves that release.
Release archives must identify an exact source revision and exclude local
build outputs.

The approved interface and monitoring structure are entering long-term beta
monitoring. Prefer fixes for reproducible field issues over structural
redesign; this does not declare production readiness.

WanGuard is an OpenWrt WAN monitor. It gathers evidence from netifd, Linux
network interfaces, rtnetlink, native ICMP, and native UDP DNS probes. The
daemon owns the monitoring state; LuCI displays that state and edits UCI
configuration through OpenWrt's normal configuration system.

## Installation and first start

Install the `wanguard` package and, if desired, `luci-app-wanguard`. The service
is managed by procd:

```sh
/etc/init.d/wanguard enable
/etc/init.d/wanguard start
```

The shipped UCI configuration has monitoring disabled and recovery action set
to `none`. Review `/etc/config/wanguard` before enabling monitoring. If the
file is missing, the daemon writes a disabled example configuration and remains
idle. The daemon waits for the configured soft-start period (120 seconds by
default) before asking netifd for WAN state or sending probes.

## Configuration

The main settings are in `/etc/config/wanguard` and can be edited in LuCI or
with `uci`. Changes made through LuCI are applied by the normal procd service
reload path. A daemon started manually does not receive procd reload events;
use its ubus `reload` method or restart that process after editing UCI.

| Section and option | Purpose | Safe default |
| --- | --- | --- |
| `monitor.main.enabled` | Enables measurements | `0` in shipped sample |
| `monitor.main.interface` | Logical netifd interface | `wan` |
| `monitor.main.startup_grace` | Delay before first measurement, seconds | `120` |
| `monitor.main.interval` | Time between check rounds, seconds | `10` |
| `monitor.main.failure_threshold` | Consecutive failures needed to confirm an outage | `3` |
| `monitor.main.recovery_threshold` | Consecutive successes needed to confirm recovery | `2` |
| `monitor.main.timeout` | Per-probe timeout, seconds | `2` |
| `monitor.main.ping_targets` | IPv4 upstream ICMP targets | `1.1.1.1`, `8.8.8.8` |
| `monitor.main.dns_name` | Name requested by DNS probes | `example.com` |
| `monitor.main.local_dns_server` | Router-side resolver to check | `127.0.0.1` |
| `monitor.main.dns_servers` | External IPv4 DNS servers | `1.1.1.1`, `8.8.8.8` |
| `recovery.policy.action` | `none`, `ifdown_ifup`, or `reboot` | `none` |
| `recovery.policy.minimum_outage` | Confirmed outage age before recovery | `120` seconds |
| `recovery.policy.max_attempts` | Maximum recovery attempts per confirmed outage | `1` |
| `recovery.policy.cooldown` | Minimum time between attempts | `1800` seconds |
| `recovery.policy.verification_timeout` | Time allowed to verify recovery | `180` seconds |
| `recovery.policy.on_dns_failure` | Allows recovery for DNS-only failures | `0` |
| `recovery.policy.boot_bounce` | Bounces WAN after boot while unhealthy | `0` |
| `recovery.policy.boot_bounce_delay` | Delay before the first and between repeated boot bounces | `180` seconds |
| `recovery.policy.boot_bounce_max` | Maximum automatic boot bounces | `3` |
| `history.limits.max_events` | In-memory history capacity | `100` |
| `history.limits.persistent_path` | Optional persistent JSONL event file | empty (disabled) |
| `history.limits.persistent_max_events` | Maximum records retained in that file | `500` |
| `history.limits.persistent_max_bytes` | Maximum file size, bytes | `262144` |
| `alert.local.pcspeaker` | Optional local PC-speaker alarm | `0` |
| `arp_keepalive.keepalive.mode` | `disabled`, `automatic`, or `always` | `disabled` |
| `arp_keepalive.keepalive.interval` | Seconds between ARP cycles | `1` for new configurations; existing explicit values are preserved |
| `arp_keepalive.keepalive.requests_per_cycle` | Requests per cycle, 1–5 | `1`
| `arp_keepalive.keepalive.automatic_hold` | Probing hold after a confirmed gateway outage, seconds | `1800` |
| `arp_keepalive.keepalive.log_level` | `off`, `anomalies`, or `full` | `anomalies` |
| `arp_keepalive.keepalive.log_path` | ARP log file (only under `/tmp/` or `/var/log/`) | `/tmp/wanguard-arp.log` |
| `arp_keepalive.keepalive.log_max_bytes` | Maximum ARP log size, bytes | `131072` |
| `arp_keepalive.keepalive.slow_threshold_ms` | RTT reported as slow, milliseconds | `250` |

On a successful reload, WanGuard applies the new configuration as a unit.
An invalid or unreadable configuration leaves the previous settings active
and the ubus `reload` reply includes `ok: false` and an error message.
Changing the logical WAN interface clears its previous diagnostic evidence.

The daemon validates and clamps numeric settings. Invalid recovery actions fall
back to `none`. Probe targets are IPv4-only. No ping, DNS, curl, or timeout
executable is needed.

### Automatic recovery

The attempt budget resets when healthy measurements reach the configured
success threshold. In ubus status, `recovery_attempts_current_outage` reports
the current budget usage and `recovery_attempts_total` reports the session
total. WAN restart verification allows time for DHCP and uses fresh
measurements after the interface comes back up.

With `action 'reboot'`, WanGuard creates `/etc/wanguard-reboot.pending` before
requesting a reboot. Any existing marker blocks another automatic reboot
until WanGuard confirms a healthy connection, even if the previous reboot
request was not acknowledged. If the daemon cannot safely create the marker,
it blocks the automatic reboot and logs a warning. The marker needs writable
storage under `/etc` that survives a reboot.

### Boot bounce and forced bounce

`boot_bounce` helps routers whose WAN join stalls after a reboot: once the
configured delay has passed since the daemon started, WanGuard takes the WAN
interface down and back up while conclusive measurements still report lost
connectivity. The same delay separates repeated attempts, the attempt counter
resets on a healthy measurement, and no further automatic bounces run after
`boot_bounce_max` is reached. Bounces never fire while monitoring is paused or
disabled, while another recovery action runs, or without a configured WAN
interface. Every bounce is recorded in the event history with its trigger
(`boot_bounce` or `manual_bounce`).

The Status page offers a one-shot `Bounce WAN now` action under Monitoring
controls whenever the diagnosis is unhealthy. It calls the ubus `bounce`
method, which takes the interface down and up once without waiting for the
automatic delay.

### ARP keepalive

Gateway ARP keepalive is off by default. In `automatic` mode, any conclusive
diagnostic connectivity-loss sample starts or renews ARP probing for the
configured hold period; this is independent of the longer lifecycle/recovery
threshold. `always` probes whenever the WAN link is an eligible Ethernet IPv4
gateway, and `disabled` never opens the raw socket. ARP replies are evidence of
local gateway reachability only: they do not establish Internet reachability
and do not trigger recovery. Only Ethernet WAN links qualify; PPP and similar
links report `not_applicable`.

The `status.arp_keepalive` object distinguishes `configured_mode`, runtime
`state`, and `active`. It exposes the socket/target error, activation reason,
interface and addresses, interval and remaining automatic hold, successful
send count, valid reply count, timeouts, send/receive errors, RTT summary and
the last send/reply timestamps. A send is counted only after `sendto()` accepts
the complete request. The bounded `activity_periods` records allow outage
timing to be compared with keepalive-active periods; timing correlation alone
does not prove that keepalive caused recovery. `arp_log` provides bounded
per-query records when configured.

Each activity period begins with a broadcast request. WanGuard learns the
gateway MAC only from a validated reply during that period, then sends unicast
requests with the learned MAC in both Ethernet and ARP target fields. A unicast
timeout clears the learned peer so discovery resumes with broadcast. The
default interval for a new configuration is one second; migration preserves an
explicit interval already present in an existing configuration.

### Persistent event history

Persistent history is opt-in. Leave `persistent_path` empty for memory-only
history. To retain events across reboots, select a path on persistent storage;
for example:

```text
config history 'limits'
	option max_events '100'
	option persistent_path '/overlay/wanguard/events.jsonl'
	option persistent_max_events '500'
	option persistent_max_bytes '262144'
```

The directory must already exist and be writable by the daemon. A path under
`/tmp` uses RAM and is lost at reboot; a path under persistent storage survives
reboot and causes flash writes. The daemon writes only selected lifecycle,
connectivity, pause, configuration reload, and recovery events. It does not
write routine successful probes. Each retained record is one compact JSON
object per line. Updates rewrite the bounded ring through a temporary file and
atomic rename; the file is limited by both record count and byte size. The
daemon creates files with owner-only permissions. If the path is invalid or
unwritable, in-memory monitoring continues and a warning is logged. Use a
dedicated file in a directory controlled by the administrator. Slow storage
can temporarily delay ubus responses when history is read or updated.

The ubus `history` method returns the persistent records plus current-session
events, deduplicated. It remains bounded by the persistent file limit and the
in-memory session limit. Diagnostic outage start and recovery records are
persisted alongside the existing significant events. The periodicity sample
window is bounded to 32 outage starts; with three events WanGuard can report a
preliminary pattern, while five events are still required for a confirmed
regular/irregular assessment. Set the path back to an empty string and reload to
disable persistence; the existing file is left in place for the administrator
to archive or remove.

## Status and control

The daemon exposes these methods:

```sh
ubus call wanguard status
ubus call wanguard history
ubus call wanguard arp_log
ubus call wanguard start_session
ubus call wanguard reset_history
ubus call wanguard reload
ubus call wanguard pause '{"duration":300,"reason":"WAN maintenance"}'
ubus call wanguard resume '{"reason":"maintenance complete"}'
```

Pause duration `0` means no automatic resume. Pausing suspends measurements
and is accounted as planned monitoring pause, not uptime or downtime. Resume
starts a fresh measurement sequence. The reason and pause start/end are kept in
history.

`status` includes the current diagnosis, confidence, conclusive flag, evidence
from the latest check, check age, connectivity lifecycle, coverage, diagnostic
outage statistics, time-window summaries, periodicity and recovery state.
`diagnostic_outages` counts each contiguous conclusive diagnostic loss episode;
short incidents are included. `connectivity_losses` and related lifecycle
counters are separate threshold-driven transitions and must not be read as the
total outage count. Outage durations use the monotonic clock and are observed
between measurement samples, so they are estimates at the probe cadence. An
inconclusive measurement creates unknown time rather than declaring recovery.

The 1h, 12h, 24h, 7d and `all` coverage windows report their actual measured
coverage and flag when the bounded transition ledger has truncated older
detail. When `persistent_path` is set, a separate atomically replaced `.state`
snapshot retains aggregate outage totals, recent periodicity samples, coverage
segments and ARP activity periods. A restart gap is recorded as unknown through
the next observation; it is never counted as availability or downtime. The
detailed JSONL event file remains independently bounded. Without persistent
history, aggregates cover only the current daemon session. With persistence,
aggregate totals survive bounded event-log rotation; recent incident details
and interval samples remain bounded and report their retention limits.
`start_session` begins a new separately counted monitoring period without
deleting older evidence. Up to 32 completed session summaries, including
coverage, outage, periodicity and ARP totals, are retained in the persistent
snapshot when persistence is enabled. `reset_history` clears known WanGuard
events and statistics and begins a new session while preserving UCI settings
and actual keepalive activity. Both actions reject an in-progress measurement;
Reset all also drains the bounded ARP log writer before deleting its configured
history files.
During pause, the operational state is `paused`; diagnosis and connectivity
state describe the last known measurement. Check age and staleness fields show
that those observations are not current.

`history` is the event timeline. It records state transitions and selected
configuration, pause, and recovery events rather than every probe. The memory
history resets when the daemon restarts; opt-in persistent history bridges
sessions.

## How diagnoses work

WanGuard keeps measurement availability separate from measurement success. A
probe that cannot run is inconclusive evidence, not a failed network path.
Carrier, interface state, IPv4 address, and default route are obtained from
sysfs/netifd. Gateway neighbor state comes from rtnetlink. ICMP and DNS checks
are independent observations.

The monitor reports what it observed without guessing why. For example,
`gateway_icmp_unresponsive` means that the gateway did not answer ICMP; it does
not claim that the gateway is filtering ICMP. Upstream ICMP and external DNS
working can establish WAN reachability even when gateway ICMP fails. DNS-only
degradation is separate from a connectivity outage, and recovery for DNS-only
failures is separately opt-in.

See [ARCHITECTURE.md](../ARCHITECTURE.md) for the full evidence table,
classification rules, asynchronous design, and state-machine behavior.

## Logging and command line

At normal info verbosity, the daemon logs connectivity lifecycle changes and
pause start/end. Detailed state and configuration events are available through
ubus history and `-v` / `--verbose`; `-d` / `--debug` enables debug logging.
Warnings and errors remain visible. `--help` lists all options. Severe
connectivity transitions and failed recovery also use syslog.

```sh
/usr/sbin/wanguardd --help
logread -e wanguard
```

## Troubleshooting

### LuCI reports that the ubus object is missing

Check that the daemon is running and that the package init script started it:

```sh
/etc/init.d/wanguard status
ubus -v list wanguard
logread -e wanguard
```

If the daemon is stopped, start it with `/etc/init.d/wanguard start`. LuCI
remains usable for configuration while the service is unavailable, but live
status requires the `wanguard` ubus object.

### Diagnosis reports no route or inconclusive probes

Compare the configured logical interface with `ubus call network.interface.wan
status` (substitute the configured interface name). Check the reported
`l3_device`, IPv4 address, and default route. Then inspect `ubus call wanguard
status` and distinguish `available:false` from `success:false` in each probe.
The route must be reported by netifd for the selected logical interface; a
route that exists elsewhere in the kernel table is not necessarily the WAN
route that WanGuard should use.

### Configuration changes do not appear

When procd manages the service, use LuCI Save & Apply or:

```sh
/etc/init.d/wanguard reload
```

A manually launched foreground daemon is not controlled by the init script.
Call `ubus call wanguard reload` for that process or stop and restart it.

### Shutdown or memory diagnostics

Build with the target OpenWrt toolchain and use the resulting target-compatible
binary. The standalone Makefile tracks generated header dependencies; after
changing toolchains, use `make clean && make`. A host binary linked against
different ubus/ubox libraries is not a valid substitute for testing on the
router.

## Build and dependencies

Initialize nested repositories with `git submodule update --init --recursive`.
The standalone build needs C++20 and OpenWrt development headers/libraries for
`libubus`, `libubox`, and `blobmsg_json`. The OpenWrt package recipe declares
the runtime package dependencies, including `libstdcpp`, and preserves
`/etc/config/wanguard` on package upgrades. OpenWrt supplies `libgcc` through
its default `libc` dependency. WanGuard uses the repository's C++ libraries
through their `Makefile.inc` files.

```sh
make
```

The build creates `wanguardd`. `make test` runs the focused pure C++ diagnosis,
probe, recovery, neighbor, lifecycle, startup, periodicity, coverage, and
configuration-bootstrap checks. Live WAN recovery and reboot actions are not
appropriate as routine tests; recovery defaults to `none`.

## Maintainer checklist

- Keep the daemon as the sole owner of monitoring state; LuCI consumes ubus.
- Keep probes native and off the uloop thread.
- Keep event, target, and persistent-file resource limits bounded.
- Do not treat unavailable evidence as a failed probe.
- Keep recovery opt-in and bounded, with `none` as the default.
- Update `ARCHITECTURE.md`, this guide, UCI examples, and LuCI controls when
  changing user-visible settings or state semantics.
- Run only the build and focused checks needed for the change, then validate
  target-specific service behavior on the intended OpenWrt release.
