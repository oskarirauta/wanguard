# OpenWrt router test

This first on-device test verifies the daemon, ubus API, procd lifecycle, pause
controls, and LuCI view. It does not test recovery actions. Keep
`recovery.policy.action` set to `none` throughout this procedure.

## Before installation

Record the router's exact release and target so the package is built with its
matching OpenWrt SDK:

```sh
ubus call system board
cat /etc/openwrt_release
opkg print-architecture
```

Confirm that the package dependencies are available:

```sh
opkg list-installed | grep -E '^(libubus|libubox|libblobmsg-json) '
```

Back up the current UCI file if replacing an existing installation:

```sh
cp /etc/config/wanguard /root/wanguard.config.backup
```

## Install and start

Install the daemon package and, if desired, the LuCI package built from the
same source revision. Then start the service:

```sh
opkg install /tmp/wanguard_*.ipk
/etc/init.d/wanguard enable
/etc/init.d/wanguard start
```

The shipped sample is disabled. Immediately query status and confirm
`monitor_enabled: false`, `paused: false`, and coverage state
`configuration_disabled`; no probes or outage counters should advance:

```sh
ubus call wanguard status
ubus call wanguard history
```

After reviewing the generated configuration, enable monitoring explicitly and
reload the daemon's UCI settings:

```sh
uci set wanguard.main.enabled='1'
uci commit wanguard
ubus call wanguard reload '{}'
```

Wait through the configured 120-second soft start. During that interval,
expect `startup_grace_active: true`, a positive
`startup_grace_remaining_seconds`, and `check_in_progress: false`.

After soft start, inspect the diagnosis and individual `checks`. Compare
`network.interface.wan status` and route information with the monitor's
reported interface, gateway, carrier, and DNS evidence:

```sh
ubus call network.interface.wan status
ubus call wanguard status
```

In `checks.netifd_routes`, the default route should be visible with target
`0.0.0.0`, mask `0` (or `0.0.0.0`), and its WAN gateway. A valid route must not
be diagnosed as `no_default_route`.

## Pause and resume

Start a short planned pause:

```sh
ubus call wanguard pause '{"duration":60,"reason":"router test"}'
ubus call wanguard status
```

Expect `paused: true`, a pause reason and remaining time, and coverage state
`planned_pause`. `check_in_progress` should be false. Confirm that the pause
ends automatically after about one minute and that the next fresh check runs.

Test an indefinite pause and manual resume:

```sh
ubus call wanguard pause '{"reason":"manual pause test"}'
ubus call wanguard status
ubus call wanguard resume '{"reason":"manual resume test"}'
ubus call wanguard status
ubus call wanguard history
```

Expect the pause start and end events to include the reason, duration, and
whether it ended manually or automatically. A pause must not count as available
connectivity or confirmed downtime.

## Incident snapshots

Use a local console during a naturally occurring incident or an isolated test
network with recovery disabled. Run `ubus call wanguard snapshots` during the
failure and again after connectivity returns. Check that the original
`failure.at_ms` stays fixed and that `recovery` appears after a conclusive
healthy sample. Compare resolver addresses against `/etc/resolv.conf`,
rule priorities against `ip -4 rule show` and gateway tables against
`ip -4 route show table all`. Check any reported drops against the WAN
device counters. A missing resolver or conntrack entry must not stop monitoring.
Do not reset existing history to run this test.

## LuCI and service lifecycle

Open **Network → WAN connection monitor** in LuCI. Confirm that the diagnosis,
confidence, evidence, coverage totals, and pause controls match the ubus status.
Exercise the same timed pause and resume from the page.

Finally, stop and restart the daemon:

```sh
/etc/init.d/wanguard stop
logread -e wanguard
/etc/init.d/wanguard start
```

Confirm a controlled stop is logged, the process returns after start, and the
soft-start period begins again. The in-memory event ring resets when the daemon
restarts; use `logread` for the stop event.

## Report back

Record the OpenWrt release, target/architecture, package install output, any
ubus or procd errors, and representative `status` and `history` output. Do not
enable `ifdown_ifup` or `reboot` until the monitor-only run and its diagnosis
have been reviewed.
