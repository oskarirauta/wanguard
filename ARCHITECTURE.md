# WanGuard architecture

WanGuard is an OpenWrt WAN health monitor. It separates observations, diagnosis,
recovery policy, and presentation so that monitoring can run with every recovery
action disabled.

## Runtime

- `wanguard` is a C++20 procd service and the only owner of monitoring state.
- At process startup it records wall-clock start time and waits through the
  configured soft-start grace (120 seconds by default) before requesting WAN
  status or sending probes. This lets OpenWrt establish the link without
  WanGuard probe or recovery traffic competing during boot. Set the UCI value
  to zero to disable the delay.
- The soft-start timer and coverage accounting use `steady_clock`; wall-clock
  changes do not affect the grace period. Status and ubus remain available
  during soft start, and connectivity counters do not advance.
- UCI `monitor.enabled` controls whether the monitor is configured to run.
  The ubus `pause`/`resume` operations are a separate temporary operational
  state. Pause accepts an optional duration (zero means indefinite) and a
  reason; a timed pause resumes automatically. It invalidates in-flight probe
  generations, suspends connectivity streaks, and performs no measurements.
  A pause is neither uptime nor downtime.
- netifd/ubus supplies the configured logical WAN interface state. Probe targets
  are user-configurable; no gateway or interface address is compiled in.
- A diagnosis combines netifd link/protocol state, lease/address/default route, gateway reachability,
  independent upstream reachability, and DNS checks. Each check has its own
  result. Repeated failures confirm an outage; repeated successes confirm
  recovery. A single failed target is not enough to restart anything.
- Connectivity lifecycle is tracked separately from DNS degradation: the first
  sustained failure before any successful connection is
  `initial_connectivity_failure`; stable first reachability is
  `connectivity_established`; later loss and restoration are
  `connectivity_lost` and `connectivity_restored`. Inconclusive samples do not
  advance either threshold.
- Recovery is a bounded state machine: observe, confirm, wait/cooldown, perform
  at most the configured action, then verify. The default action is `none`.
  Network-interface restart and device reboot require explicit configuration.
  The attempt budget applies per outage and resets after confirmed recovery.
  Probe-only failures require two consecutive completed probe rounds before
  they count as an outage or feed automatic recovery. The first round is
  retained as unconfirmed evidence and requests a follow-up check. Direct
  link, interface, address and route failures remain independently conclusive.
  The optional boot-bounce delay starts with a completed, conclusive
  connectivity failure. Healthy or inconclusive evidence cancels the
  pending action. Only a new completed probe can trigger the bounce.
  Bounce decisions and netifd requests are recorded in syslog and history.
  The down/up and bounded link reacquisition interval is reported as planned
  WAN bounce time, outside diagnostic outage and availability measurements.
  WanGuard sends `up` even if `down` was not acknowledged, and retries an
  unacknowledged `up` once. Shutdown blocks new probes and recovery actions
  and lets an ongoing interface restart finish its bounded cleanup.
  Verification uses only fresh probes after `up` and waits for the success
  threshold or configured deadline. A conclusive failure at the deadline can
  permit a retry subject to cooldown and the outage budget. An inconclusive
  deadline suppresses retries until confirmed recovery. A separate marker in
  `/etc` blocks automatic reboot loops across process and device restarts.
- Optional pc-speaker alerting is only enabled when configured. It is a local
  alert channel, separate from diagnosis and recovery.
- ubus interface status and recovery calls use asynchronous requests. Native
  ICMP and DNS probes run in a worker thread; uloop remains available to serve
  LuCI and status requests while probes wait for network replies.
- ubus exposes status, history, ARP keepalive log, configuration reload, and
  monitoring pause and resume. LuCI consumes that API; it does not maintain a
  second state store.

## Persistence and events

UCI package `wanguard` owns policy and resource bounds. The active session has
aggregated outage counters and a ring of recent meaningful events. An optional
bounded JSON Lines file retains selected events; a separate atomic `.state`
snapshot retains aggregate outage totals, recent periodicity samples, a bounded
coverage transition ledger, and ARP activity periods. The snapshot is
checkpointed at most once per minute and immediately on significant transitions.
On restart, time since the last checkpoint is unknown, and a previously open
ARP period is marked interrupted rather than given a fabricated end time. The
JSONL event history and the aggregate snapshot have separate retention limits.
`logger_cpp` handles operational messages; syslog is reserved for severe
transitions and failed recovery.

Status and the final session summary report monotonic coverage separately for
soft start, configuration-disabled time, planned pause, available connectivity,
DNS degradation, confirmed downtime, and unknown/inconclusive time. Unmeasured
intervals are excluded from both availability and downtime totals. Pause start
and end events include timestamps, reason, duration, and whether the end was
manual or automatic. Events remain bounded in memory.

`status` includes the latest completed check time and age, its diagnosis and
confidence, and stale flags for evidence, lifecycle state, and traffic rates.
During a pause the operational state is `paused`; the last measured diagnosis
and `connectivity_state` remain available as time-stamped last-known values.
Current confidence is inconclusive until measurements resume.

## Diagnosis evidence and decisions

Each cycle records the source and result of each measurement in `status.checks`;
state-change events copy that check snapshot into history. Current checks are:

| Evidence | Source / probe | Interpretation |
| --- | --- | --- |
| Carrier | `/sys/class/net/<l3_device>/carrier`, when available | Known carrier-down means link failure. Missing carrier data is unknown. |
| Interface/address | `network.interface.<name> status` via ubus | Down interface or missing IPv4 address is a connectivity failure. |
| Default route | IPv4 default route in that netifd status | A `0.0.0.0` target with mask `0` or `0.0.0.0` is the default route. An available route list with no default is a connectivity failure; a missing/unusable route list is inconclusive. |
| Gateway | Native ICMP echo to the netifd-reported next hop | A non-response is recorded without attributing its cause. |
| Gateway neighbor | Kernel rtnetlink snapshots and notifications for the current or last-known IPv4 gateway and L3 device | `missing` means the table has no matching entry, `FAILED` means validation failed, and `STALE` is a cached entry. Neighbor observations never independently trigger recovery. |
| Upstream | Native ICMP echoes to configured IPv4 targets, bound to the reported layer-3 device | One reachable target is sufficient for ICMP reachability. Individual timeouts are retained as diagnostics, including when another target answers. |
| Router DNS | Native UDP DNS query through the configured local resolver | Diagnoses the router's local DNS path. |
| External DNS | Native UDP DNS query to configured IPv4 servers, bound to the WAN device | Tests DNS without depending on the local resolver cache. |

The outage timeline in LuCI and the operator report relates observed neighbor
loss and reappearance to the first successful external ICMP and DNS tests.
Neighbor notifications are read independently of the probe schedule. ICMP and
DNS timestamps describe the first observed successes at the configured probe
cadence, with additional delays possible from probe timeouts.

Link/interface/address/route failure or simultaneous failure of upstream ICMP
and all external DNS probes is a connectivity outage. If DNS succeeds while
available upstream ICMP probes receive no replies, the monitor reports
`upstream_icmp_unresponsive` and does not trigger WAN recovery. A failed
gateway ping does not imply an outage when upstream probes work; it is reported
as `gateway_icmp_unresponsive`. When external ICMP and DNS still work, individual ICMP timeouts are
reported as probe loss. Consecutive affected checks are identified separately.
Both count as available time and cancel any pending automatic WAN bounce.
These labels report the measurement without presuming ICMP filtering as the cause. DNS-only failures are recorded and can
alarm, but recovery for them is separately opt-in
(`recovery.policy.on_dns_failure`, off by default).

### Classification table

The classifier uses probe availability separately from probe success. A timeout
is a failed measurement; a socket/setup error means that measurement could not
be used. `confirmed` means the stated condition follows from available evidence,
`partial` means WAN reachability is established but a diagnostic path is
missing, and `inconclusive` means the monitor will not count the sample as an
outage or recovery.

| Observation | Diagnosis | Connectivity outage? | Confidence |
| --- | --- | --- | --- |
| Carrier down, interface down, no IPv4, or no default route | Specific structural failure (`physical_link_down`, `interface_down`, `no_ipv4`, `no_default_route`) | Yes | Confirmed |
| netifd route list missing or unusable | `route_information_unavailable` | No | Inconclusive |
| All upstream ICMP and external DNS probes unavailable | `probe_unavailable` (or gateway-only result if gateway ICMP ran) | No | Inconclusive |
| Upstream ICMP and every external DNS server were available and failed | `gateway_unreachable` only when gateway ICMP also ran and failed; otherwise `upstream_unreachable` | Yes | Confirmed |
| Upstream ICMP unavailable or fails while external DNS works | `icmp_probe_unavailable`, `icmp_unconfirmed`, or `upstream_icmp_unresponsive` according to availability | No | Partial or inconclusive |
| Upstream ICMP works while all external DNS servers fail | `external_dns_failure` | No; DNS degradation | Confirmed |
| A configured probe fails while another is unavailable, with no independent path succeeding | `connectivity_unconfirmed` | No | Inconclusive |
| External DNS works while local DNS fails | `local_dns_failure` | No; local DNS degradation | Confirmed |
| External DNS works while local DNS probe cannot run | `local_dns_probe_unavailable` | No | Partial |
| Gateway ICMP fails while upstream ICMP and DNS work | `gateway_icmp_unresponsive` | No | Confirmed |

The `status` ubus response exposes `confidence`, `conclusive`, and the raw
`checks` evidence used for the current diagnosis. LuCI presents the diagnosis
and confidence separately from its evidence so an unavailable probe cannot be
mistaken for a failed probe. It also exposes the session connectivity lifecycle
state and transition counters.

Operational control methods are `ubus call wanguard pause
'{"duration":300,"reason":"WAN maintenance"}'` and
`ubus call wanguard resume '{"reason":"maintenance complete"}'`. Set duration
to zero for manual resume. Signal handlers only set a flag; the event loop
finishes an in-progress interface down/up sequence before recording shutdown.

### Outage spacing summary

Only confirmed `connectivity_lost` transitions after a prior
`connectivity_established` count as spacing samples; initial acquisition
failures and DNS-only degradation are excluded. The daemon retains the latest
32 monotonic timestamps in memory. It reports mean, median, population standard
deviation, and coefficient of variation for consecutive intervals. A pattern
is marked regular only after five loss events (four intervals) when the
coefficient of variation is at most 10%. The check interval is included because
it limits timing precision. This is a timing observation, not a root-cause
claim, and the summary resets with the daemon session.

WanGuard intentionally diagnoses the IPv4 WAN path only. Probe target lists
are capped, IPv4 addresses and DNS names are validated in-process, and each
result records its target, method, success, and elapsed milliseconds. IPv6 state
does not affect the outage classification.

No probe executable is required. The native socket probes run on a worker
thread, while WAN status and recovery methods use ubus asynchronous calls; this
keeps the uloop responsive during probe timeouts.

## Initial UCI policy

`monitor`: enabled (the shipped sample is disabled), WAN logical interface
(`wan` default), soft-start grace, interval, failure and recovery thresholds,
probe timeout, list-valued ping targets, DNS name, local DNS server, and
list-valued external DNS targets. If `/etc/config/wanguard` is missing, the
daemon writes a disabled sample and does not start probes.
`recovery`: action (`none` default, `ifdown_ifup`, `reboot`), minimum outage,
maximum attempts, cooldown, verification timeout, and whether DNS-only failures
may trigger recovery.
`history`: bounded in-memory event count and optional persistent JSONL path,
maximum event count, and maximum file size. The parent directory must already
exist and be writable by the daemon. `alert`: optional pc-speaker enable.

## Follow-up diagnostic work

The first implementation stays focused on reliable IPv4 diagnosis. Optional
bounded persistence is implemented; broader user and maintainer documentation
is maintained in `docs/OPERATIONS.md`.

Every setting is validated and clamped to safe limits. Unknown or invalid
recovery actions resolve to `none`; there is no implicit escalation to reboot.

## Packaging

The repository builds an OpenWrt package with a procd init script, UCI defaults,
ubus ACL policy, and a LuCI application. The Makefile.inc files are used for the
standalone C++ build. `common_cpp` includes rva/tsl paths for its optional
headers, but the common sources used here do not require either library.


## Passive WAN load

WanGuard samples WAN interface byte counters every five seconds and classifies
roughly 30 seconds of traffic. It uses two sustained intervals to learn an
observed peak in each direction without running a speed test. Idle learning
uses only successful measurements below 128 kbit/s in both directions. The
lower quartile of recent quiet windows lets a lower baseline replace an
overestimate. Estimates belong to the daemon session and the observed device.
The first failed probe and the confirming probe retain their own load context
in the outage event. Load is diagnostic context and never a recovery gate.
