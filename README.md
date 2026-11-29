[![License:MIT](https://img.shields.io/badge/License-MIT-blue?style=plastic)](LICENSE) [![CI build](https://img.shields.io/github/actions/workflow/status/oskarirauta/wanguard/build.yml?style=plastic&label=build)](https://github.com/oskarirauta/wanguard/actions/workflows/build.yml)

# Wanguard

Wanguard is an OpenWrt C++ WAN monitor with a ubus API and LuCI application.
It distinguishes WAN interface state, IPv4 assignment, upstream reachability,
and DNS resolution. It keeps a bounded in-memory event history and logs state
changes instead of every probe.

Recovery defaults to **monitor only** (`action 'none'`). Users can explicitly
choose a WAN restart or router reboot and configure outage thresholds, attempt
limits, and cooldowns. The optional PC speaker alert is disabled by default.

## Status

This is an early implementation. It currently provides the daemon, UCI
defaults, a read-only status/history ubus API, a LuCI settings/status view,
bounded in-memory event history, transition logging, link traffic rates, and
bounded recovery policy. Validate the target-specific ubus methods,
speaker behavior, and LuCI presentation on the intended OpenWrt release before
enabling automatic recovery on a live router.

## Build

The standalone Makefile uses the repository's C++ submodules. Clone recursively
to initialize nested dependencies as well:

```sh
git clone --recurse-submodules <repository>
git submodule update --init --recursive
make
```

The standalone build needs OpenWrt development headers/libraries for `libubus`,
`libubox`, and `blobmsg_json`. The files under `package/` and `luci/` are OpenWrt
package recipes; register those recipe directories in an OpenWrt build tree and
build `wanguard` and `luci-app-wanguard` through its package menu.

Run the standalone diagnosis tests with `make test`; `make` builds the daemon.

## Configuration and API

Settings are in `/etc/config/wanguard`. Start with `action 'none'`; available
actions are `none`, `ifdown_ifup`, and `reboot`. The daemon exposes:

```sh
ubus call wanguard status
ubus call wanguard history
ubus call wanguard reload
```

See [ARCHITECTURE.md](ARCHITECTURE.md) for the component and diagnosis model.
