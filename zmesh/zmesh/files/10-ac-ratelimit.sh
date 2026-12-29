#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# 10-ac-ratelimit.sh — L2 VAP / VLAN Interface QoS Rate-Limit Hook (FG-AC-08, FG-AC-14)
#
# Strictly operates on L2 VAP or bridge-VLAN interfaces via standard Linux `tc`
# (cake with tbf fallback + ingress policer). Zero touch on kernel nf_flow_table
# or vendor hardware offload paths.

ACT="${1:-apply}"
IFNAME="${2:-}"
UL_KBPS="${3:-0}"
DL_KBPS="${4:-0}"

case "$IFNAME" in
	""|*[!A-Za-z0-9._-]*)
		exit 1
		;;
esac

case "$UL_KBPS" in
	""|*[!0-9]*) UL_KBPS=0 ;;
esac

case "$DL_KBPS" in
	""|*[!0-9]*) DL_KBPS=0 ;;
esac

run_tc() {
	if [ "${ZMESH_DRY_RUN:-0}" = "1" ]; then
		if [ -n "${ZMESH_DRY_LOG:-}" ]; then
			printf 'tc %s\n' "$*" >> "$ZMESH_DRY_LOG"
		fi
		return 0
	fi
	command -v tc >/dev/null 2>&1 || return 0
	tc "$@" 2>/dev/null
}

clear_if() {
	run_tc qdisc del dev "$IFNAME" root || true
	run_tc qdisc del dev "$IFNAME" ingress || true
}

if [ "$ACT" = "clear" ]; then
	clear_if
	exit 0
fi

if [ "${ZMESH_DRY_RUN:-0}" != "1" ] && [ ! -d "/sys/class/net/$IFNAME" ]; then
	exit 0
fi

if [ "$DL_KBPS" -gt 0 ]; then
	if ! run_tc qdisc replace dev "$IFNAME" root cake bandwidth "${DL_KBPS}kbit" besteffort; then
		run_tc qdisc replace dev "$IFNAME" root tbf rate "${DL_KBPS}kbit" burst 64kb latency 50ms || true
	fi
else
	run_tc qdisc del dev "$IFNAME" root || true
fi

if [ "$UL_KBPS" -gt 0 ]; then
	run_tc qdisc replace dev "$IFNAME" handle ffff: ingress || true
	run_tc filter replace dev "$IFNAME" parent ffff: protocol all prio 10 u32 \
		match u32 0 0 police rate "${UL_KBPS}kbit" burst 64kb drop flowid :1 || true
else
	run_tc qdisc del dev "$IFNAME" ingress || true
fi

exit 0
