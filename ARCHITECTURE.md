# Wanguard architecture

Wanguard is an OpenWrt WAN health monitor. It separates observations, diagnosis,
recovery policy, and presentation so that monitoring can run with every recovery
action disabled.

## Runtime

- `wanguardd` is a C++17 procd service and the only owner of monitoring state.
- netifd/ubus supplies the configured logical WAN interface state. Probe targets
  are user-configurable; no gateway or interface address is compiled in.
- A diagnosis combines netifd link/protocol state, lease/address/default route, gateway reachability,
  independent upstream reachability, and DNS checks. Each check has its own
  result. Repeated failures confirm an outage; repeated successes confirm
  recovery. A single failed target is not enough to restart anything.
- Recovery is a bounded state machine: observe, confirm, wait/cooldown, perform
  at most the configured action, then verify. The default action is `none`.
  Network-interface restart and device reboot require explicit configuration.
- Optional pc-speaker alerting is only enabled when configured. It is a local
  alert channel, separate from diagnosis and recovery.
- ubus exposes read-only status/history and controlled configuration/recovery
  methods. LuCI consumes that API; it does not maintain a second state store.

## Persistence and events

UCI package `wanguard` owns policy and resource bounds. The active session has
aggregated uptime/outage/recovery counters and a ring of the most recent N
meaningful events. Routine successful probes are not persisted. `logger_cpp`
handles operational messages; syslog is reserved for severe transitions and
failed recovery. Diagnostic snapshots are opt-in and only taken on confirmed
outage/recovery transitions.

## Initial UCI policy

`monitor`: enabled, WAN logical interface (`wan` default), interval, failure and
recovery thresholds, probe timeout, ping targets, DNS name and DNS targets.
`recovery`: action (`none` default, `ifdown_ifup`, `reboot`), minimum outage,
maximum attempts, rolling window, and cooldown. `history`: bounded event count,
optional JSONL path and maximum bytes. `alert`: pc-speaker enabled, duration,
repeat interval, and device path.

Every setting is validated and clamped to safe limits. Unknown or invalid
recovery actions resolve to `none`; there is no implicit escalation to reboot.

## Packaging

The repository builds an OpenWrt package with a procd init script, UCI defaults,
ubus ACL policy, and a LuCI application. The Makefile.inc files are used for the
standalone C++ build. `common_cpp` includes rva/tsl paths for its optional
headers, but the common sources used here do not require either library.
