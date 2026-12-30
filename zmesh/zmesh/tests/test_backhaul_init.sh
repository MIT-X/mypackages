#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# The init scripts with and without the optional package zmesh-backhaul, and
# the clients bound to a node or band
set -e
FILES=$(cd "$(dirname "$0")/../files" && pwd)
T=$(mktemp -d)
clean() {
	rm -f "${T:?}/phys/radio0/index" "${T:?}/hotplug" "${T:?}/event"
	rmdir "${T:?}/phys/radio0" "${T:?}/phys" 2>/dev/null || true
	rm -f "${T:?}/helper" "${T:?}/log" "${T:?}/procd" "${T:?}/mark" "${T:?}/zmeshd" "${T:?}/backhaul" \
		"${T:?}/run/zmeshd.json"
	rmdir "${T:?}/run" "${T:?}" 2>/dev/null || true
}
trap clean EXIT
fail() { echo "FAIL: $*"; cat "$T/log"; exit 1; }

for i in zmeshd zmesh-backhaul; do
	sed "s#/sys/class/ieee80211/#$T/phys/#g;
	     s#/usr/libexec/zmesh-backhaul#$T/helper#; s#/var/run/zmesh-backhaul.controller#$T/mark#;
	     s#=/var/run/zmesh#=$T/run#; s#/tmp/sysinfo/model#/dev/null#g; s#sleep 1#:#" "$FILES/$i.init" > "$T/${i#zmesh-}"
done

sed "s#/var/run/zmesh/local_wifi_wait#$T/wait#g; s#/usr/libexec/zmesh/sync-local-wifi#/bin/false#g" \
	"$FILES/20-zmesh-local-wifi" > "$T/hotplug"

_bh_policy=wired
_wifi_device=0
mkdir -p "$T/phys/radio0"
echo 0 > "$T/phys/radio0/index"
clients=
config_load() { :; }
config_foreach() { [ "$2" != client ] || for i in $clients; do "$1" "$i"; done; }
config_list_foreach() { :; }
config_get() {
	case "$2.$3" in
	c?.mac) eval "$1=02:00:00:00:00:0${2#c}"; return ;;
	c1.pinned_node|c4.pinned_node) eval "$1=02:00:00:00:00:A1"; return ;;
	c2.pinned_band|c4.pinned_band) eval "$1=5g"; return ;;
	esac
	case "$3" in
	backhaul_policy) eval "$1=\$_bh_policy" ;;
	mesh_key) eval "$1=0123456789" ;;
	*) eval "$1=\${4:-}" ;;
	esac
}
config_get_bool() { config_get "$@"; }
uci() {
	[ "$*" = '-q get wireless.@wifi-device[0]' ] && [ "$_wifi_device" = 1 ] || return 1
	echo wifi-device
}
procd_add_reload_trigger() { echo "$*"; }
procd_add_raw_trigger() { echo "$*"; }
ubus() {
	[ "$1 $2" = "call service" ] && [ "$3" = event ] || return 1
	echo "$4" > "$T/event"
}
logger() { echo "$*" >> "$T/log"; }
procd_open_instance() { echo start >> "$T/procd"; }
procd_set_param() { :; }
procd_close_instance() { :; }

given() { # policy: what zmeshd gets
	_bh_policy=$1
	: > "$T/log"
	(. "$T/zmeshd"; generate_json_config)
	grep -o '"backhaul_policy": "[a-z]*"' "$T/run/zmeshd.json" | cut -d'"' -f4
}
watcher() {
	_bh_policy=$1
	: > "$T/log"; : > "$T/procd"
	(. "$T/backhaul"; start_service; service_started)
	grep -c start "$T/procd" || true
}

# Not installed: keep policy for EasyMesh WDS, clear 802.11s mesh_id/mesh_key, and log why
[ "$(given wired)" = wired ] && [ ! -s "$T/log" ] || fail "wired"
[ "$(given auto)" = auto ] || fail "auto without the package"
grep -q '"mesh_id": ""' "$T/run/zmeshd.json" && grep -q '"mesh_key": ""' "$T/run/zmeshd.json" || fail "802.11s creds not cleared"
grep -q 'using EasyMesh WDS only' "$T/log" || fail "no message of zmeshd"
[ "$(watcher auto)" = 0 ] && grep -q 'zmesh-backhaul is not installed' "$T/log" || fail "watcher without the package"
[ ! -e "$T/mark" ] || fail "mark"
[ "$(watcher wired)" = 0 ] && [ ! -s "$T/log" ] || fail "message for wired"
# Removed while it was in use
: > "$T/mark"
watcher wired > /dev/null && [ ! -e "$T/mark" ] || fail "stop without the package"

printf '#!/bin/sh\n' > "$T/helper"
chmod +x "$T/helper"
[ "$(given auto)" = auto ] && [ "$(given wireless)" = wireless ] && [ ! -s "$T/log" ] || fail "with the package"
[ "$(watcher auto)" = 1 ] && [ -e "$T/mark" ] && [ ! -s "$T/log" ] || fail "watcher"

# No PHY or wireless configuration on a wired controller. Keep the
# policy for the children, but stop any old local watcher.
rm "$T/phys/radio0/index"
[ "$(watcher auto)" = 0 ] && [ ! -e "$T/mark" ] || fail "empty PHY class"
rmdir "$T/phys/radio0" "$T/phys"
[ "$(watcher wireless)" = 0 ] && [ ! -e "$T/mark" ] || fail "no PHY class"
[ "$(given auto)" = auto ] || fail "no local radio changed the policy"
[ "$(. "$T/backhaul"; service_triggers)" = 'zmesh wireless
zmesh.phy.add 1000 /etc/init.d/zmesh-backhaul reload' ] || fail "reload triggers"
# A hotplug add after service startup may be the first sign of a radio:
# wifi config alone does not emit a config.change event.
(ACTION=remove; . "$T/hotplug")
[ ! -e "$T/event" ] || fail "hotplug remove"
mkdir -p "$T/phys/radio0"
echo 0 > "$T/phys/radio0/index"
(ACTION=add; . "$T/hotplug")
[ "$(cat "$T/event")" = '{"type":"zmesh.phy.add","data":{}}' ] || fail "PHY add trigger"
[ "$(watcher auto)" = 1 ] && [ -e "$T/mark" ] || fail "first PHY added"
rm "$T/phys/radio0/index"
_wifi_device=1
[ "$(watcher auto)" = 1 ] && [ -e "$T/mark" ] || fail "radio probing late"
[ "$(watcher wired)" = 0 ] && [ ! -e "$T/mark" ] || fail "wired override"
[ "$(watcher wireless)" = 1 ] && [ -e "$T/mark" ] || fail "configured radio"
_wifi_device=0
[ "$(watcher auto)" = 0 ] && [ ! -e "$T/mark" ] || fail "last radio removed"

# Clients: bound to a node, to a band, not bound, to both
pins() { grep -o '"client_pins": .*' "$T/run/zmeshd.json"; }
given wired > /dev/null
[ "$(pins)" = '"client_pins": []' ] || fail "no clients: $(pins)"
clients="c1 c2 c3 c4"
given wired > /dev/null
[ "$(pins)" = '"client_pins": [{"mac": "02:00:00:00:00:01", "node": "02:00:00:00:00:A1", "band": ""}, {"mac": "02:00:00:00:00:02", "node": "", "band": "5g"}, {"mac": "02:00:00:00:00:04", "node": "02:00:00:00:00:A1", "band": "5g"}]' ] ||
	fail "clients: $(pins)"
echo "test_backhaul_init: OK"
