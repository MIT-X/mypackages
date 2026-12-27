#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Unit test for zmeshd.init generate_json_config() & client_pins serialization
set -e
FILES=$(cd "$(dirname "$0")/../files" && pwd)
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }

mkdir -p "$T/run"
sed \
	-e '1d' \
	-e "s|/var/run/zmesh|$T/run|g" \
	"$FILES/zmeshd.init" > "$T/zmeshd"

clients=""
config_load() { :; }
config_foreach() {
	[ "$2" = client ] || return 0
	for _c in $clients; do
		"$1" "$_c"
	done
}
config_list_foreach() { :; }
config_get_bool() {
	eval "$1=\${4:-0}"
}
config_get() {
	case "$2.$3" in
	c1.mac) eval "$1=02:00:00:00:00:01"; return ;;
	c1.pinned_node) eval "$1=02:00:00:00:00:A1"; return ;;
	c2.mac) eval "$1=02:00:00:00:00:02"; return ;;
	c2.pinned_band) eval "$1=5g"; return ;;
	c3.mac) eval "$1=02:00:00:00:00:03"; return ;;
	c4.mac) eval "$1=02:00:00:00:00:04"; return ;;
	c4.pinned_node) eval "$1=02:00:00:00:00:A1"; return ;;
	c4.pinned_band) eval "$1=5g"; return ;;
	c5.mac) eval "$1=02:00:00:00:00:05"; return ;;
	c5.pinned_band) eval "$1=6g"; return ;;
	c6.mac) eval "$1=02:00:00:00:00:06"; return ;;
	c6.pinned_band) eval "$1=auto"; return ;;
	c7.mac) eval "$1=02:00:00:00:00:07"; return ;;
	c7.pinned_node) eval "$1=bad-node"; return ;;
	c7.pinned_band) eval "$1=2g"; return ;;
	c8.mac) eval "$1=not-a-mac"; return ;;
	c8.pinned_node) eval "$1=02:00:00:00:00:A1"; return ;;
	c9.mac) eval "$1=02:00:00:00:00:09"; return ;;
	c9.pinned_band) eval "$1=5G"; return ;;
	esac
	eval "$1=\${4:-}"
}

. "$T/zmeshd"

pins() { grep -o '"client_pins": .*' "$T/run/zmeshd.json"; }

generate_json_config
[ "$(pins)" = '"client_pins": []' ] || fail "empty: $(pins)"

clients="c1 c2 c3 c4 c5 c6 c7 c8 c9"
generate_json_config
expected='"client_pins": [{"mac": "02:00:00:00:00:01", "node": "02:00:00:00:00:A1", "band": ""}, {"mac": "02:00:00:00:00:02", "node": "", "band": "5g"}, {"mac": "02:00:00:00:00:04", "node": "02:00:00:00:00:A1", "band": "5g"}, {"mac": "02:00:00:00:00:05", "node": "", "band": "6g"}, {"mac": "02:00:00:00:00:09", "node": "", "band": "5g"}]'
[ "$(pins)" = "$expected" ] || fail "clients: $(pins)"

echo "test_zmeshd_init: OK"
