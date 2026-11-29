# Wanguard

Wanguard is an OpenWrt C++ WAN monitor with a ubus API and LuCI application.
It distinguishes WAN interface state, IPv4 assignment, upstream reachability,
and DNS resolution. It keeps a bounded in-memory event history and logs state
changes instead of every probe.

Recovery defaults to **monitor only** (`action 'none'`). Users can explicitly
choose a WAN restart or router reboot and configure outage thresholds, attempt
limits, and cooldowns. The optional PC speaker alert is disabled by default.

## Status

This is an early implementation. It currently provides the daemon skeleton,
UCI defaults, a read-only status/history ubus API, a LuCI settings/status view,
and basic bounded recovery policy. Validate the target-specific ubus methods,
speaker behavior, and LuCI presentation on the intended OpenWrt release before
enabling automatic recovery on a live router.

## Build

The standalone Makefile uses the repository's C++ submodules. Initialize nested
submodules as well:

```sh
git clone --recurse-submodules <repository>
git -C common submodule update --init --recursive
make
```

The build needs OpenWrt development headers/libraries for `libubus`, `libubox`,
and `blobmsg_json`. For an OpenWrt SDK, place `package/` in a feed (or use it as
a package directory) and build `wanguard`; the LuCI package is in `luci/`.

## Configuration and API

Settings are in `/etc/config/wanguard`. Start with `action 'none'`; available
actions are `none`, `ifdown_ifup`, and `reboot`. The daemon exposes:

```sh
ubus call wanguard status
ubus call wanguard history
ubus call wanguard reload
```

See [ARCHITECTURE.md](ARCHITECTURE.md) for the component and diagnosis model.
