#!/bin/sh
set -eu

if [ "$#" -ne 1 ] || [ "$(id -u)" -ne 0 ]; then
	echo "usage: sudo $0 path/to/arp-keepalive-test" >&2
	exit 2
fi
command -v ip >/dev/null 2>&1 || { echo "iproute2 is required" >&2; exit 2; }

suffix=$$
host_if="wga${suffix}"
peer_if="wgb${suffix}"
log_path="/tmp/wanguard-arp-test-${suffix}.log"
cleanup() {
	ip link del "$host_if" >/dev/null 2>&1 || true
	rm -f "$log_path" "$log_path.1" "$log_path.rotation" "$log_path.rotation.1"
	rm -f "$log_path.off" "$log_path.off.1" "$log_path.multi" "$log_path.multi.1" "$log_path.anomalies" "$log_path.anomalies.1" "$log_path.interrupted" "$log_path.interrupted.1" "$log_path.late-reply" "$log_path.late-reply.1" "$log_path.all-timeout" "$log_path.all-timeout.1" "$log_path.reconfigured" "$log_path.reconfigured.1" "$log_path.reset-cycle" "$log_path.reset-cycle.1" "$log_path.bounded" "$log_path.bounded.1"
	for count in 2 4 5; do rm -f "$log_path.cycle-$count" "$log_path.cycle-$count.1"; done
}
trap cleanup EXIT HUP INT TERM

ip link add "$host_if" type veth peer name "$peer_if"
ip address add 10.250.137.1/24 dev "$host_if"
ip link set "$host_if" up
ip link set "$peer_if" up
peer_mac=$(cat "/sys/class/net/$peer_if/address")
WANGUARD_ARP_PEER="$peer_if" WANGUARD_ARP_LOG_PATH="$log_path" "$1" "$host_if" "$peer_mac"
echo "ARP keepalive isolated veth test passed (reply, timeout, gateway change, link loss, mode transitions)."
