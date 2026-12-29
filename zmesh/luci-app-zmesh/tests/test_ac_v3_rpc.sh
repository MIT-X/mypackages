#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
RPC="${RPC:-$HERE/../root/usr/share/rpcd/ucode/luci.zmesh}"
UCODE="${UCODE:-ucode}"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/etc" "$T/save"
: > "$T/sock"
: > "$T/etc/wireless"
cat > "$T/zmesh-ctl" <<EOS
#!/bin/sh
shift 2
echo "\$*" >> "$T/ctl.args"
if [ "\$1" = "ac-overview" ] && [ -f "$T/ac_overview.json" ]; then
  exec cat "$T/ac_overview.json"
fi
echo '{"jsonrpc":"2.0","result":{"ok":true,"updated_radios":2}}'
EOS
chmod +x "$T/zmesh-ctl"
sed -e "s|^import { connect } from 'ubus';|const connect = () => null;|" \
    -e "s|^const CTL_BIN = .*|const CTL_BIN = '$T/zmesh-ctl';|" \
    -e "s|^const SOCK_PATH = .*|const SOCK_PATH = '$T/sock';|" \
    -e "s|\([^_a-z]\)cursor()|\1cursor('$T/etc')|g" \
    "$RPC" > "$T/luci.zmesh"
ZMESH_DRY_RUN=1 "$UCODE" "$HERE/test_ac_v3_rpc.uc" "$T/luci.zmesh" "$T"
