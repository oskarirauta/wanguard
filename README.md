[![License:MIT](https://img.shields.io/badge/License-MIT-blue?style=plastic)](LICENSE) [![CI build](https://img.shields.io/github/actions/workflow/status/oskarirauta/wanguard/build.yml?style=plastic&label=build)](https://github.com/oskarirauta/wanguard/actions/workflows/build.yml)

# WanGuard

WanGuard is an OpenWrt C++ WAN monitor with a ubus API and LuCI application.
It distinguishes WAN interface state, IPv4 assignment, upstream reachability,
DNS resolution, and the kernel's IPv4 neighbor state for the configured gateway.
Neighbor information is diagnostic evidence only and never triggers recovery
on its own. It keeps a bounded in-memory event history, with optional bounded
persistent JSONL storage for significant events, and logs state changes
instead of every probe. The session tracks initial connectivity acquisition
separately from later connection losses and restorations.
At normal `info` verbosity, the daemon logs only connectivity lifecycle changes
and pause start/end events. Other event details remain available through ubus
history and at `verbose` verbosity; warnings and errors are still reported.
The daemon records its start time and uses a configurable 120-second soft-start
period by default; it makes no WAN status requests or probes during that period.
It also summarizes the timing of repeated confirmed connectivity losses without
inferring their cause.
An operational pause is separate from the UCI enabled setting; it can be
indefinite or time limited and records its reason and end mode. Coverage totals
separate measured connectivity, confirmed downtime, DNS degradation, unknown
time, soft start, configured disablement, and planned pauses. Diagnostic outage
totals count each contiguous conclusive loss episode independently of the
longer connectivity-lifecycle thresholds; inconclusive probe gaps remain
unknown. Optional bounded snapshots retain aggregate outage totals and coverage
across daemon restarts, while time between checkpoints is explicitly unknown.
Periodicity reports preliminary patterns separately from confirmed results and
excludes intervals across changed or unknown conditions. ARP keepalive status
distinguishes configured mode from actual socket activity, records RTT samples
using kernel receive timestamps when available, and compares measured coverage
during active and passive periods without inferring causation.

The shipped monitor configuration is disabled until reviewed and enabled.
If `/etc/config/wanguard` is missing, the daemon creates a disabled example
configuration and remains idle. Recovery defaults to **monitor only**
(`action 'none'`). Users can explicitly
choose a WAN restart or router reboot and configure outage thresholds, attempt
limits, and cooldowns. The optional PC speaker alert is disabled by default.

## Status

The project provides the daemon, UCI defaults, status/history and operational
control through ubus, a LuCI settings and diagnostic view, bounded event
history, outage statistics, optional persistent aggregate history, link traffic
rates, ARP keepalive, and bounded recovery policy. Validate target-specific
ubus behavior, speaker support, and LuCI presentation before enabling automatic
recovery on a live router.

## Local incident diagnostics

Run `ubus call wanguard snapshots` locally during an incident or after recovery.
The most recent episode stays in memory until the next failure, a WAN interface
change, a history reset or daemon exit. An empty object means no sample yet.
The first conclusive WAN or DNS failure is saved as `failure` before automatic
ARP or recovery actions. A switch between WAN loss and DNS degradation updates
`change`. The first conclusive sample clear of both conditions adds `recovery`.
These samples are independent of alert thresholds. Inconclusive probes leave
the pair untouched. Timestamps are Unix milliseconds.

Compare gateway neighbor state, netifd routes, probe results, resolver nameservers,
kernel IPv4 rules and default routes, and conntrack count versus maximum. Compare
cumulative error and drop counters only for the same device and ifindex.
Missing counters are unavailable. A routing dump with `complete=false` may be
partial. Rule entries show selected fields only. Resolver addresses describe
system configuration, while DNS probes target the configured test servers.
The method is for local operators. Redact network details before sharing output.

## Build

The standalone Makefile uses the repository's C++ submodules. Clone recursively
to initialize nested dependencies as well:

```sh
git clone --recurse-submodules <repository>
git submodule update --init --recursive
make
```

The standalone build needs OpenWrt development headers/libraries for `libubus`,
`libubox`, and `blobmsg_json`. It does not shell out to `curl`, `ping`,
`nslookup`, or `timeout`: ICMP, DNS, and gateway-neighbor queries use native
Linux sockets and rtnetlink inside WanGuard.
The files under `package/` and `luci/` are OpenWrt
package recipes; register those recipe directories in an OpenWrt build tree and
build `wanguard` and `luci-app-wanguard` through its package menu.

The OpenWrt package depends on `libubus`, `libubox`, and `libblobmsg-json`.
The UCI parser is included from `uci_cpp`; there is no runtime `libuci`
dependency. The current `netlink_cpp` submodule provides rtnetlink operations
but no ICMP API, so WanGuard implements ICMP and UDP DNS probes itself using
Linux/POSIX sockets. The optional speaker alarm uses the kernel console ioctl
and requires PC speaker support in the router kernel.

`wanguard --help` lists the command-line options. `-v` / `--verbose` enables
verbose event logging and `-d` / `--debug` enables debug logging; `-h` / `--help`
and `-V` / `--version` print information and exit. The service defaults to the
normal `info` logging level.

Run the standalone diagnosis tests with `make test`; `make` builds the daemon.

See [docs/OPERATIONS.md](docs/OPERATIONS.md) for configuration, ubus usage,
event retention, troubleshooting, and maintainer guidance.

## Configuration and API

Settings are in `/etc/config/wanguard`. Start with `action 'none'`; available
actions are `none`, `ifdown_ifup`, and `reboot`. The daemon exposes:

```sh
ubus call wanguard status
ubus call wanguard history
ubus call wanguard snapshots
ubus call wanguard arp_log
ubus call wanguard reload
ubus call wanguard pause '{"duration":300,"reason":"WAN maintenance"}'
ubus call wanguard resume '{"reason":"maintenance complete"}'
```

Use a duration of `0` for a pause that continues until `resume` is called.

See [ARCHITECTURE.md](ARCHITECTURE.md) for the component and diagnosis model.
For the first monitor-only on-router validation, follow
[ROUTER_TEST.md](ROUTER_TEST.md). Build the `.ipk` using the OpenWrt SDK that
matches the router's release and target; do not reuse a package built for a
different OpenWrt release.
