#!/usr/bin/env python3
"""Build opkg packages without an SDK (3 arch-independent *_all.ipk + optional aarch64 maofan-screen)."""
from pathlib import Path
import io
import os
import shutil
import subprocess
import tarfile
import hashlib
import time

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'dist'
OUT.mkdir(exist_ok=True)
VERSION = '1.3.6-r1'
BUILD_MTIME = int(time.time())

DEPS = {
	'maofan-data': 'ucode, ucode-mod-fs, ucode-mod-ubus, ucode-mod-uci, rpcd',
	'luci-app-maofan': 'luci-base, maofan-data',
	'luci-theme-maofan': 'luci-base',
}

DESCRIPTIONS = {
	'maofan-data': 'MaoFan OpenWrt telemetry collector, STUN NAT probe and static IP backend',
	'luci-app-maofan': 'MaoFan OpenWrt modern home network dashboard for LuCI',
	'luci-theme-maofan': 'MaoFan modern minimalist LuCI theme for OpenWrt 23.05 / 24.10 / 25.12+',
	'maofan-screen': 'MaoFan native ultra-lightweight 1.47-inch framebuffer display daemon for GL.iNet GL-VB7200BE (aarch64)',
}


def archive(items):
	b = io.BytesIO()
	with tarfile.open(fileobj=b, mode='w:gz', format=tarfile.USTAR_FORMAT) as t:
		directories = set()
		for name, _, _ in items:
			parent = Path(name).parent
			while str(parent) not in ('.', '/'):
				directories.add(str(parent))
				parent = parent.parent
		for directory in sorted(directories, key=lambda p: (len(Path(p).parts), p)):
			info = tarfile.TarInfo('./' + directory)
			info.type = tarfile.DIRTYPE
			info.mode = 0o755
			info.uid = info.gid = 0
			info.mtime = BUILD_MTIME
			t.addfile(info)
		for name, data, mode in items:
			info = tarfile.TarInfo(name)
			info.size = len(data)
			info.mode = mode
			info.uid = info.gid = 0
			info.mtime = BUILD_MTIME
			t.addfile(info, io.BytesIO(data))
	return b.getvalue()


def is_executable(path):
	return (
		'/rpcd/maofan' in path
		or '/libexec/maofan-run' in path
		or '/libexec/maofan-upgrade.sh' in path
		or '/libexec/maofan-screen' in path
		or 'uci-defaults/' in path
		or 'etc/init.d/' in path
	)


def resolve_screen_binary():
	env_bin = os.environ.get('MAOFAN_SCREEN_BIN', '').strip()
	if env_bin:
		p = Path(env_bin)
		if p.is_file():
			return p
		raise FileNotFoundError(f'MAOFAN_SCREEN_BIN not found: {p}')
	prebuilt = OUT / 'maofan-screen-linux-arm64'
	src_dir = ROOT / 'packages' / 'maofan-screen' / 'src'
	src_c = src_dir / 'maofan-screen.c'
	assets_h = src_dir / 'assets.h'
	qr_h = src_dir / 'qr_mini.h'
	latest_src = max(
		(p.stat().st_mtime for p in (src_c, assets_h, qr_h) if p.is_file()),
		default=0,
	)
	zig = shutil.which('zig') or ('/opt/homebrew/bin/zig' if Path('/opt/homebrew/bin/zig').is_file() else None)
	if prebuilt.is_file() and (not zig or prebuilt.stat().st_mtime >= latest_src):
		return prebuilt
	if zig and src_c.is_file():
		cmd = [
			zig, 'cc', '-target', 'aarch64-linux-musl',
			'-Os', '-s', '-static', '-Wall', '-Wextra',
			str(src_c), '-lm', '-o', str(prebuilt)
		]
		subprocess.run(cmd, check=True)
		return prebuilt
	return None


# Remove stale versioned ipks before writing current version
for old_ipk in OUT.glob('*.ipk'):
	old_ipk.unlink()

for pkg, deps in DEPS.items():
	src = ROOT / 'packages' / pkg
	files = []
	for folder, prefix in [('root', ''), ('htdocs', 'www/'), ('ucode/template', 'usr/share/ucode/luci/template/')]:
		base = src / folder
		if not base.exists():
			continue
		for f in sorted(base.rglob('*')):
			if not f.is_file():
				continue
			rel = f.relative_to(base)
			if any(part.startswith('.') for part in rel.parts):
				continue
			path = prefix + str(rel)
			mode = 0o755 if is_executable(path) else 0o644
			files.append(('./' + path, f.read_bytes(), mode))

	control = (
		f'Package: {pkg}\n'
		f'Version: {VERSION}\n'
		f'Architecture: all\n'
		f'Depends: {deps}\n'
		f'Section: luci\n'
		f'License: Apache-2.0\n'
		f'Description: {DESCRIPTIONS.get(pkg, "MaoFan OpenWrt package")}\n'
		f'Installed-Size: {sum(len(x[1]) for x in files)}\n'
	)

	post = '#!/bin/sh\n[ -n "${IPKG_INSTROOT:-}" ] && exit 0\n'
	if pkg == 'luci-theme-maofan':
		post += '/etc/uci-defaults/30-luci-theme-maofan\n'
	post += 'rm -rf /tmp/luci-indexcache* /tmp/luci-modulecache\n'
	post += '[ -f /usr/lib/opkg/status ] && touch /usr/lib/opkg/status 2>/dev/null || true\n'
	post += '[ -f /lib/apk/db/installed ] && touch /lib/apk/db/installed 2>/dev/null || true\n'
	post += '/etc/init.d/rpcd reload >/dev/null 2>&1 || true\n'
	if pkg == 'maofan-data':
		post += '/etc/init.d/maofan-collector enable >/dev/null 2>&1 || true\n'
		post += '/etc/init.d/maofan-collector restart >/dev/null 2>&1 || true\n'
	post += 'exit 0\n'

	controls = [
		('./control', control.encode(), 0o644),
		('./postinst', post.encode(), 0o755),
	]

	if pkg == 'maofan-data':
		controls.append(('./conffiles', b'/etc/config/maofan\n', 0o644))
		prerm = (
			'#!/bin/sh\n'
			'[ -n "${IPKG_INSTROOT:-}" ] && exit 0\n'
			'/etc/init.d/maofan-collector stop >/dev/null 2>&1 || true\n'
			'[ "$1" = upgrade ] || /etc/init.d/maofan-collector disable >/dev/null 2>&1 || true\n'
			'[ "$1" = upgrade ] || rm -f /tmp/maofan-history.json /tmp/maofan-history.json.new\n'
			'exit 0\n'
		)
		controls.append(('./prerm', prerm.encode(), 0o755))

	if pkg == 'luci-theme-maofan':
		rm = (
			'#!/bin/sh\n'
			'[ -n "${IPKG_INSTROOT:-}" ] && exit 0\n'
			'[ "$1" = upgrade ] && exit 0\n'
			'uci -q delete luci.themes.Maofan\n'
			'if [ "$(uci -q get luci.main.mediaurlbase)" = /luci-static/maofan ]; then\n'
			'  if [ -d /www/luci-static/bootstrap ]; then uci set luci.main.mediaurlbase=/luci-static/bootstrap\n'
			'  elif [ -d /www/luci-static/argon ]; then uci set luci.main.mediaurlbase=/luci-static/argon; fi\n'
			'fi\n'
			'uci commit luci\n'
			'exit 0\n'
		)
		controls.append(('./postrm', rm.encode(), 0o755))

	result = archive([
		('./debian-binary', b'2.0\n', 0o644),
		('./control.tar.gz', archive(controls), 0o644),
		('./data.tar.gz', archive(files), 0o644),
	])
	path = OUT / f'{pkg}_{VERSION}_all.ipk'
	path.write_bytes(result)
	print(path.name, len(result))

# Build optional aarch64 companion package for GL.iNet GL-VB7200BE (Architecture: all in control
# so opkg accepts it across aarch64_cortex-a53 / aarch64_cortex-a73 / aarch64_generic, with runtime arm64 guard)
screen_bin = resolve_screen_binary()
if screen_bin is not None:
	src = ROOT / 'packages' / 'maofan-screen'
	files = [('./usr/libexec/maofan-screen', screen_bin.read_bytes(), 0o755)]
	base = src / 'root'
	if base.exists():
		for f in sorted(base.rglob('*')):
			if not f.is_file():
				continue
			rel = f.relative_to(base)
			if any(part.startswith('.') for part in rel.parts):
				continue
			path = str(rel)
			mode = 0o755 if is_executable(path) else 0o644
			files.append(('./' + path, f.read_bytes(), mode))

	control = (
		f'Package: maofan-screen\n'
		f'Version: {VERSION}\n'
		f'Architecture: all\n'
		f'Depends: maofan-data\n'
		f'Section: luci\n'
		f'License: Apache-2.0\n'
		f'Description: {DESCRIPTIONS["maofan-screen"]}\n'
		f'Installed-Size: {sum(len(x[1]) for x in files)}\n'
	)
	post = (
		'#!/bin/sh\n'
		'[ -n "${IPKG_INSTROOT:-}" ] && exit 0\n'
		'case "$(uname -m 2>/dev/null || true)" in\n'
		'  aarch64|arm64) ;;\n'
		'  *) exit 0 ;;\n'
		'esac\n'
		'[ -f /usr/lib/opkg/status ] && touch /usr/lib/opkg/status 2>/dev/null || true\n'
		'[ -f /lib/apk/db/installed ] && touch /lib/apk/db/installed 2>/dev/null || true\n'
		'/etc/init.d/maofan-screen enable >/dev/null 2>&1 || true\n'
		'/etc/init.d/maofan-screen restart >/dev/null 2>&1 || true\n'
		'exit 0\n'
	)
	prerm = (
		'#!/bin/sh\n'
		'[ -n "${IPKG_INSTROOT:-}" ] && exit 0\n'
		'if [ "$1" = upgrade ]; then\n'
		'  MAOFAN_SCREEN_RESTARTING=1 /etc/init.d/maofan-screen stop >/dev/null 2>&1 || true\n'
		'else\n'
		'  /etc/init.d/maofan-screen stop >/dev/null 2>&1 || true\n'
		'  /etc/init.d/maofan-screen disable >/dev/null 2>&1 || true\n'
		'fi\n'
		'exit 0\n'
	)
	controls = [
		('./control', control.encode(), 0o644),
		('./conffiles', b'/etc/config/maofan_screen\n', 0o644),
		('./postinst', post.encode(), 0o755),
		('./prerm', prerm.encode(), 0o755),
	]
	result = archive([
		('./debian-binary', b'2.0\n', 0o644),
		('./control.tar.gz', archive(controls), 0o644),
		('./data.tar.gz', archive(files), 0o644),
	])
	path = OUT / f'maofan-screen_{VERSION}_aarch64.ipk'
	path.write_bytes(result)
	print(path.name, len(result))
else:
	print('SKIP maofan-screen (no prebuilt binary or zig compiler found)')

(OUT / 'SHA256SUMS').write_text(
	''.join(
		hashlib.sha256(f.read_bytes()).hexdigest() + '  ' + f.name + '\n'
		for f in sorted(OUT.glob('*.ipk'))
	)
)
