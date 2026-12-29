#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# poe-ctl.sh — Pluggable ZWRT PoE PSE Port Controller Hook (v3.1 M4, FG-AC-12)
# Usage: poe-ctl <status|on|off|cycle> <port_idx> [pse_target]

set -eu

ACTION="${1:-}"
PORT="${2:-}"
TARGET="${3:-local}"

case "$ACTION" in
	status|on|off|cycle) ;;
	*) echo "poe-ctl: invalid action '$ACTION'" >&2; exit 2 ;;
esac

case "$PORT" in
	''|*[!0-9]*) echo "poe-ctl: invalid port '$PORT'" >&2; exit 2 ;;
esac

if [ "$PORT" -lt 1 ] || [ "$PORT" -gt 48 ]; then
	echo "poe-ctl: port out of range '$PORT'" >&2
	exit 2
fi

# Digital-twin / dry-run hook log support for deterministic CI & ASan testing
if [ -n "${ZMESH_POE_MOCK_LOG:-}" ]; then
	printf '%s port=%s target=%s\n' "$ACTION" "$PORT" "$TARGET" >> "$ZMESH_POE_MOCK_LOG"
	exit 0
fi

if [ "${ZMESH_DRY_RUN:-0}" = "1" ]; then
	exit 0
fi

# 1. Local OpenWrt realtek-poe / ubus poe daemon backend
if [ "$TARGET" = "local" ] && command -v ubus >/dev/null 2>&1; then
	if ubus list poe >/dev/null 2>&1; then
		case "$ACTION" in
			status)
				ubus call poe info
				exit 0
				;;
			on)
				ubus call poe manage "{\"port\":\"lan${PORT}\",\"enable\":true}" >/dev/null
				exit 0
				;;
			off)
				ubus call poe manage "{\"port\":\"lan${PORT}\",\"enable\":false}" >/dev/null
				exit 0
				;;
			cycle)
				ubus call poe manage "{\"port\":\"lan${PORT}\",\"enable\":false}" >/dev/null
				sleep 2
				ubus call poe manage "{\"port\":\"lan${PORT}\",\"enable\":true}" >/dev/null
				exit 0
				;;
		esac
	fi
fi

# 2. Generic Linux /sys/class/poe/port<N>/enable sysfs PSE backend
SYSFS_POE="/sys/class/poe/port${PORT}/enable"
if [ "$TARGET" = "local" ] && [ -w "$SYSFS_POE" ]; then
	case "$ACTION" in
		status) cat "$SYSFS_POE"; exit 0 ;;
		on)     printf '1\n' > "$SYSFS_POE"; exit 0 ;;
		off)    printf '0\n' > "$SYSFS_POE"; exit 0 ;;
		cycle)  printf '0\n' > "$SYSFS_POE"; sleep 2; printf '1\n' > "$SYSFS_POE"; exit 0 ;;
	esac
fi

echo "poe-ctl: no active PSE backend for target=$TARGET port=$PORT" >&2
exit 1
