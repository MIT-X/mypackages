# ZMesh — Cross-Vendor Wi-Fi Mesh Controller & 802.11k/v/r Seamless Roaming Engine

[简体中文](README.md) | **English**

[![License: GPL-2.0-only](https://img.shields.io/badge/License-GPL--2.0--only-blue.svg)](LICENSE)
[![OpenWrt](https://img.shields.io/badge/OpenWrt-23.05%20%7C%2024.10%20%7C%2025.12-00B5E2.svg)](https://openwrt.org/)
[![C11 POSIX](https://img.shields.io/badge/C-POSIX%20C11-555555.svg)](#architecture)
[![Protocols](https://img.shields.io/badge/Protocols-7%20Modular%20Backends-2EA44F.svg)](#supported-vendors--mesh-protocols)
[![Zero NPU](https://img.shields.io/badge/Hardware-Zero%20NPU%20Lock--in-F59E0B.svg)](#core-capability-matrix)

> **Break Vendor Lock-In: Turn Any Standard OpenWrt Router into a Single Unified Mesh Controller Across Brands.**  
> Zero proprietary NPU, zero closed-source kernel modules, and **no flashing required on supported OEM satellites** — natively orchestrate **TP-Link EasyMesh/TPDS**, **ASUS AiMesh**, **QWRT QMesh**, **ZTE OEM**, **Stock OpenWrt / ImmortalWrt**, and **WFA EasyMesh R1–R3+** alongside your main router's own Wi-Fi under one **802.11k/v/r seamless roaming** network and modern **LuCI dashboard**.

---

## Supported Vendors & Mesh Protocols

| Vendor / Firmware Ecosystem | Mesh Protocol Type | Onboarding Mode | Module | Key Capabilities |
| :--- | :--- | :---: | :---: | :--- |
| **TP-Link / Mercusys** | **TP-Link EasyMesh / TPDS**<br>(`OUI 00:0A:EB`) | **Stock Firmware · Native OEM** | `tplink_tpds` | Full 8-step WSC M1–M8 onboarding, 4-way pairwise handshake, AES-128-CCM encrypted CMDU channel, live topology/STA/RSSI polling, remote LED/channel/Tx-power/reboot, 802.11v steering (`0x4A`) & client kick/ACL (`0x49`) |
| **ASUS / QWRT (QMesh)** | **ASUS AiMesh / QWRT QMesh**<br>(`OUI F8:32:E4`) | **Zero-Injection · Agentless** | `aimesh` | `0x88CC` LLDP + `UDP 9999` discovery + `TCP/UDP 7788 cfg_mnt` RSA-2048/AES-256-ECB encrypted onboarding, Wi-Fi sync, client reporting, RAST roaming steering & remote maintenance |
| **Standard OpenWrt / ImmortalWrt / QWRT** | **Native OpenWrt RPC (LLDP + ubus)**<br>(`nl80211` / `qcawificfg80211` / `mtwifi`) | **Zero-Injection · Agentless** | `owrt_ubus` | Requires zero binaries on target routers: `0x88CC` LLDP discovery + `uhttpd-mod-ubus` management, `uci.apply` 2PC lockout-safe sync, multi-driver STA telemetry & `hostapd` 802.11v BTM steering |
| **ZTE** | **ZTE OEM EasyMesh Extension**<br>(`OUI 00:19:C6`) | **Stock Firmware · Native OEM** | `zte_oem` | Wire-level IEEE 1905.1 TLV `0x0B` translation (zero proprietary NPU dependency) for ZTE OEM EasyMesh satellite discovery, onboarding, and topology coordination |
| **Commercial EasyMesh Vendors**<br>*(H3C / Ruijie / Netgear / Tenda / ISP Routers / prplMesh, etc.)* | **WFA EasyMesh R1–R3+**<br>(IEEE 1905.1a + WSC 2.0) | **Standard Native** | `easymesh` | Standard 1905.1a CMDU discovery & topology queries, RFC 3526 DH-1536 + AES-128-CBC WSC M1–M2 auto-provisioning, and standard 802.11v Client Steering (`0x8014`) |
| **Heterogeneous Proprietary-Driver & OpenWrt Satellites**<br>*(Qualcomm QSDK 12.x / MediaTek `mtwifi`/`mt_dbdc` / Airoha `AN7581` / any OpenWrt)* | **EasyMesh R2 + `ZMesh-Ext v1`**<br>(`OUI 02:5A:4D` + `ZML2` + UDP `19051`) | **Micro-Agent Deep Sync**<br>([`zmesh-agent`](https://github.com/fxfall/zmesh-agent)) | `zmesh_ext` / `zml2` | **Recommended replacement for `prplMesh`**: ~130 KiB zero-dep static C11 binary, works with stock `wpad-basic-*`, Canonical IR multi-SSID/Guest/IoT/ACL delta sync, 802.11k `0x0A` neighbor injection, 802.11r `0x0B` deterministic FT-SAE keys, `0x09 ROAM_FLUSH` ghost-STA eviction & detached `setsid()` 2PC rollback |
| **Controller Local Wi-Fi (`slot=0`)** | **OpenWrt Local `mac80211` / `hostapd`**<br>(2.4G / 5G / 6G Tri-Band) | **Built-in Local Control** | `zmeshd_local_hapd` + `sync-local-wifi` | Automatically enables factory-disabled OpenWrt radios, syncs primary/Guest/IoT/ACL/per-node overrides, bridges `/var/run/hostapd` directly into the unified 11k neighbor pool & 11v/11r cross-vendor roaming |

### Why ZMesh?

- **True Multi-Vendor Mix & Match**: Run standard OpenWrt as your main router while reusing existing TP-Link EasyMesh, ASUS AiMesh, QWRT QMesh, ZTE, or ISP EasyMesh routers as satellites — one SSID, one LuCI dashboard, one roaming domain.
- **Zero Hardware Lock-In, Controller Self-Manages Its Own Wi-Fi**: Pure POSIX C11 with zero SoC or proprietary NPU coupling. Any x86/ARM/MIPS OpenWrt (23.05 / 24.10 / 25.12) router simultaneously manages its own local Wi-Fi and acts as a multi-protocol Mesh controller, with automatic mutual-exclusion yield against local `zmesh-agent`.
- **3-Layer Seamless Roaming Engine (L0 + L1 + L2)**: Pure Linux `NETLINK_ROUTE` + `<40 µs` `RTM_DELNEIGH` + anti-poisoning RARP eliminates post-roam packet blackholes; exact-SSID 802.11k neighbor aggregation, tri-state 802.11r auto-fallback with deterministic FT-SAE keys, two-stage 802.11v BTM steering, and anti-ping-pong hysteresis.
- **Prunable & Ultra-Lightweight**: All 7 protocol modules support both compile-time static pruning (`--gc-sections` physically strips unselected modules and crypto primitives) and runtime `.so` dynamic loading.

---

## ZMesh Open-Source Ecosystem

| Repository | Role & Responsibilities | Status |
| :--- | :--- | :--- |
| **[fxfall/zmesh](https://github.com/fxfall/zmesh)** (this repo) | **Controller + Seamless Roaming Engine + OpenWrt LuCI**: includes `zmeshd` (local Wi-Fi control & L0/L1/L2 roaming engine), `zmeshd-ir` (7 statically/dynamically prunable protocol modules), `zmesh-ctl`, `sync-local-wifi`, and `luci-app-zmesh`. | Feature Complete / v1.2.0 |
| **[fxfall/zmesh-agent](https://github.com/fxfall/zmesh-agent)** | **Next-Gen Lightweight Micro-Agent (replaces `zmesh-prplmesh`)**: zero-dep static C11 (~130 KiB), compatible with stock `wpad-basic-*`, native support for standard OpenWrt (`openwrt`/`mac80211`) and unified `qwrt` (QCOM/MTK/AN7581) with EasyMesh R2 + `ZMesh-Ext v1` (11k/v/r FT-SAE, `0x09 ROAM_FLUSH`, 2PC rollback). | Ready / v1.2.0 |
| **[fxfall/zmesh-prplmesh](https://github.com/fxfall/zmesh-prplmesh)** | **Legacy prplMesh 6.2.0 Compatibility Feed**: retained for strict upstream `prplMesh` compatibility; new deployments should prefer `zmesh-agent`. | Compatibility Only |

---

## Core Capability Matrix

| Domain | Status | Engineering Implementation & Key Mechanisms |
| :--- | :---: | :--- |
| **Standard OpenWrt Compatibility (Zero NPU Coupling)** | ✅ Ready | Pure POSIX C11 and standard Linux/OpenWrt interfaces with zero proprietary NPU ioctl or device-node coupling; compatible with OpenWrt 23.05 / 24.10 / 25.12 (`mac80211`, `nl80211`, `UCI`, `ubus`, `hostapd`) across x86/ARM/MIPS routers |
| **Controller Self-Managed Local Wi-Fi** | ✅ Ready | **Config Plane**: `/usr/libexec/zmesh/sync-local-wifi` idempotently syncs primary SSID, encryption, smart-connect, Guest/IoT SSIDs, MAC ACL, and per-node channel/Tx-power overrides; automatically enables factory-disabled OpenWrt radios, provisions missing default AP interfaces, and derives deterministic `HMAC-SHA256` FT-SAE `r0kh`/`r1kh` keys (or `ft_psk_generate_local`) matching OpenWrt's `hostapd.sh`/`ap.uc` contract.<br>**Control Plane**: `zmeshd_local_hapd` connects directly to `/var/run/hostapd` (auto-handling `network` group socket permissions), exposes local VAPs as `slot=0` in the unified topology, polls 1–2 s STA RSSI/rates, injects 802.11k neighbors, triggers 802.11v BTM steering, and evicts ghost STAs via `DEAUTHENTICATE`; automatically yields/excludes `zmesh-agent` when running as Controller |
| **L0 Sub-Millisecond Zero-Blackhole Datapath (`zmeshd_datapath`)** | ✅ Ready | Pure standard Linux kernel roaming datapath with zero vendor dependencies: non-blocking `NETLINK_ROUTE` (`RTNLGRP_NEIGH \| RTNLGRP_LINK`) bridge FDB port-migration & hotplug watcher, `<40 µs` native `AF_BRIDGE RTM_DELNEIGH (NTF_MASTER \| NTF_SELF)` eviction, zero-`fork` 16-byte `/sys/class/net/<br>/brforward` FDB lookup, anti-poisoning IEEE 802.3 RARP (`0x8035`, `op=3`) broadcast excluding target port and non-WDS local VAPs, 250 ms idempotent deduplication window, and non-blocking `/usr/libexec/zmesh/hooks.d/roam.d/*` (ships `10-bridge-fdb.sh`) |
| **L1/L2 802.11k/v/r Seamless Roaming Engine (`zmeshd_roam`)** | ✅ Ready | **L1 Neighbor Pool & Tri-State 11r Auto-Fallback**: aggregates local and remote BSSIDs per exact SSID and pushes 802.11k Neighbor Reports via `0x0A` / `rrm_nr_set`; supports `auto` / `1` / `0` 802.11r modes, automatically degrading to 802.11k/v with an explicit `ft_block_reason` when heterogeneous or non-FT-SAE drivers are detected.<br>**L2 Intelligent Steering**: asymmetric fast-drop EWMA RSSI filter, per-band 2.4G/5G thresholds with hysteresis, Soft→Hard two-stage BTM steering, `0x8015` reject exponential backoff (`45s / 120s / 30m`) with `-58 dBm` strong-signal unlock, 10 s accept lock, 600 s ping-pong suppression, and cross-node `0x09 ROAM_FLUSH` ghost-STA eviction |
| **`zmeshd` Control Plane Daemon** | ✅ Ready | Linux `AF_PACKET` with dynamic kernel BPF filtering (admitting only EtherTypes registered by loaded modules), RAM-only credential vault (never writes plaintext admin passwords to disk), 1-hour unbind tombstone, Unix-socket JSON-RPC 2.0 (including `zmesh.roam.status` observability), and optional UDP `19051` (`"ZM19"`) L3 traversal |
| **`zmeshd-ir` Hybrid Modular Translator** | ✅ Ready | Three-tier extensibility via **compile-time static pruning + runtime `dlopen` `.so` plugins + declarative JSON device profiles**, enforcing ABI v1 stability with zero vendor hardcoding in core |
| **WFA EasyMesh R1–R3+ & Multi-Vendor L2 Modules** | ✅ Ready | Full IEEE 1905.1a CMDU codec, RFC 3526 DH-1536 + AES-128-CBC WSC 2.0 M1–M2 auto-onboarding, 802.11v Client Steering (`0x8014`); `easymesh`, `tplink_tpds` (`00:0A:EB`), `zte_oem` (`00:19:C6`), `zml2`, and `zmesh_ext` (`02:5A:4D`) are independently prunable |
| **Zero-Injection QWRT / OpenWrt Module (`owrt_ubus`)** | ✅ Ready | Requires zero binary modification on target satellites: `0x88CC` LLDP discovery + `uhttpd-mod-ubus` (`POST /ubus`) supporting `nl80211` / QCA `qcawificfg80211` / MTK `mtwifi` radio & STA telemetry, `uci.apply(rollback=true, timeout=30)` + `uci.confirm` 2PC lockout-safe sync, and `hostapd` 802.11v BTM steering |
| **Zero-Injection QMesh / ASUS AiMesh Module (`aimesh`)** | ✅ Ready | Zero-modification onboarding for QWRT QMesh Nodes and stock ASUS AiMesh routers: zero-dependency `0x88CC` (`OUI F8:32:E4`) LLDP + `UDP 9999` `asusdiscovery` + `TCP/UDP 7788` `cfg_mnt` + RSA-2048/AES-256-ECB handshake, encrypted Wi-Fi sync, client reporting, RAST roaming steering, and remote maintenance |
| **`luci-app-zmesh` Web UI & `zmesh-ctl` CLI** | ✅ Ready | Modern responsive OpenWrt LuCI interface + `ucode` `rpcd` backend: unified live topology & local/remote client view, real-time seamless roaming KPI & event tracing panel, per-node radio/power/channel overrides, 7-module status & zero-injection adoption modal, XSS-safe DOM rendering, and full English / Chinese (`zh_Hans`) localization |

---

## Architecture

```text
  LuCI (luci-app-zmesh)     /     zmesh-ctl CLI     /     External Control
                         │ (Unix Domain Socket JSON-RPC 2.0)
                         ▼
  ┌───────────────────────────────────────────────────────────────────────────┐
  │ zmeshd Control Plane Daemon                                               │
  │  ├── zmeshd_local_hapd : Direct /var/run/hostapd bridge (slot=0 local AP) │
  │  ├── sync-local-wifi   : Idempotent UCI wireless / 11k/v/r / FT key sync  │
  │  ├── zmeshd_roam       : L1/L2 11k pool + tri-state 11r + 2-stage BTM     │
  │  ├── zmeshd_datapath   : L0 Netlink FDB + RTM_DELNEIGH + anti-poison RARP │
  │  └── hooks.d/roam.d/*  : Non-blocking roam hooks (default 10-bridge-fdb)  │
  └──────────────────────────────────┬────────────────────────────────────────┘
                                     │ ABI v1 Internal Interface (Zero Vendor Hardcoding)
  ┌──────────────────────────────────▼────────────────────────────────────────┐
  │ zmeshd-ir (Protocol Translator: Wire / L3 RPC <-> Canonical IR)           │
  │  ├── [L2 Standard & OEM]  easymesh / tplink_tpds / zte_oem / zml2         │
  │  ├── [Zero-Injection L3]  owrt_ubus (OpenWrt/QWRT) / aimesh (QMesh/ASUS)  │
  │  ├── [Micro-Agent Ext]    zmesh_ext (ZMesh-Ext v1, OUI 02:5A:4D)          │
  │  └── [Hot-Load Profiles]  /usr/share/zmesh/profiles/*.json                │
  └───────────────────────────────────────────────────────────────────────────┘
```

### Modular Pruning & Full Build Modes

All 7 protocol modules support both **compile-time static pruning** and **runtime `.so` plugin sub-packages**:

- **Full Mode (Default)**: `CONFIG_ZMESH_BUILD_FULL=y` statically embeds all 7 protocol modules into `zmeshd` for out-of-the-box deployment.
- **Granular Pruning Mode**: Disable `CONFIG_ZMESH_BUILD_FULL` (and optionally `CONFIG_ZMESH_ENABLE_DLOPEN` to compile with `-DZMESH_STATIC_ONLY -Wl,--gc-sections`, physically stripping unselected module symbols and RSA-2048/AES-256-ECB crypto primitives), or install standalone `.so` packages such as `zmesh-mod-owrt-ubus`, `zmesh-mod-aimesh`, or `zmesh-mod-tplink-tpds`.
- **Dual Zero-Injection Priority Arbitration**: When a peer advertises `OUI F8:32:E4` over LLDP (QWRT QMesh `role='node'` or ASUS AiMesh), `aimesh` claims priority `92` and `owrt_ubus` yields cleanly; for standard OpenWrt/ImmortalWrt or non-QMesh QWRT devices, `owrt_ubus` claims priority `75`.
- **Controller / Local Agent Coexistence Guard**: When `zmeshd` is enabled in `controller` mode (`role='controller'`) with configured Wi-Fi, the init scripts automatically stop/yield local `zmesh-agent` to eliminate control-plane contention; switching the router to `role='agent'` hands local control cleanly to `zmesh-agent`.

---

## Repository Layout

```text
.
├── docs/
│   ├── ZMESH-EXT-V1-SPEC.md                 # ZMesh-Ext v1 open extension specification (OUI 02:5A:4D)
│   ├── ZERO-INJECT-PROTOCOLS-DEDUCTION.md   # Zero-injection protocol deduction & verification ledger
│   └── CROSS-PLATFORM-ROAMING-DEDUCTION.md  # Cross-platform 11k/11v/11r roaming deduction & validation
├── zmesh/                                   # Core controller, roaming engine & translator package
│   ├── Makefile                             # OpenWrt package & 7-module Kconfig definitions
│   ├── Makefile.standalone                  # Standalone POSIX C11 build & full ASan/UBSan test matrix
│   ├── include/                             # Shared common / crypto / 1905.1+LLDP / IR / ABI v1 headers
│   ├── src/
│   │   ├── common/                          # Zero-dep utils, RSA-2048/AES-256/DH-1536 & 1905.1/LLDP codecs
│   │   ├── translator/                      # zmeshd-ir core & conditional built-in registry
│   │   ├── modules/                         # 7 dual-mode protocol modules (built-in & dynamic .so)
│   │   ├── profiles/                        # Declarative JSON device profiles
│   │   ├── daemon/                          # zmeshd controller, local hostapd bridge, L0 datapath & L1/L2 roam
│   │   └── cli/                             # zmesh-ctl JSON-RPC CLI & management tool
│   ├── files/                               # OpenWrt UCI config, procd init, sync-local-wifi & roam.d hooks
│   └── tests/                               # Pruned/full, owrt_ubus, aimesh, M1–M5 & 7-protocol roaming matrix
└── luci-app-zmesh/                          # OpenWrt LuCI web UI & ucode rpcd backend
```

---

## Quick Start

### 1. Standard OpenWrt Integration & Build

Place this repository (and optionally `zmesh-agent`) in your OpenWrt SDK or source tree under `package/` (or a custom Feed), then select in `make menuconfig`:

- `Network -> Wireless -> zmesh` (Controller & Seamless Roaming Engine, `CONFIG_ZMESH_BUILD_FULL=y` by default)
- `LuCI -> Applications -> luci-app-zmesh` (Web UI & `ucode` rpcd backend)

Once installed and configured on a standard OpenWrt main router:
1. `zmeshd` invokes `/usr/libexec/zmesh/sync-local-wifi` to bring up and synchronize all local 2.4G / 5G / 6G radios (including 802.11k/v/r and deterministic FT-SAE keys);
2. `zmeshd_local_hapd` attaches to `/var/run/hostapd` for live local AP/STA telemetry, 802.11k neighbor injection, and 802.11v BTM steering;
3. Satellites connected via wired or wireless backhaul on the LAN bridge (default `br-lan`) onboard automatically via EasyMesh, zero-injection protocols, or `zmesh-agent`.

### 2. Standalone POSIX Build & Digital-Twin Verification (Linux / macOS)

```sh
# Full build + complete ASan/UBSan test matrix (pruned/full, owrt_ubus, aimesh, M1–M5 & 7-protocol roaming matrix)
make -C zmesh -f Makefile.standalone clean all

# Pruned build example (EasyMesh + two zero-injection modules only, excluding zmesh_ext)
make -C zmesh -f Makefile.standalone \
  ZMESH_BUILTIN_MODS="easymesh owrt_ubus aimesh" \
  ZMESH_DYN_MODS="" bins
```

### 3. Common Operations & Roaming Diagnostics

```sh
# Inspect controller status and L0/L1/L2 roaming engine observability counters
zmesh-ctl status
zmesh-ctl roam-status

# List loaded protocol modules (built-in / dynamic status across all 7 modules)
zmesh-ctl modules

# Zero-injection adoption of a stock OpenWrt / QWRT satellite (password stays in RAM vault only)
zmesh-ctl adopt 192.168.1.2 --proto owrt_ubus --user root --pass 'YourAdminPassword'

# Zero-injection discovery & encrypted onboarding of a QWRT QMesh (role=node) or ASUS AiMesh satellite
zmesh-ctl adopt 192.168.1.3 --proto aimesh

# List adopted nodes and push unified Wi-Fi intent across local AP + all satellites
zmesh-ctl nodes
zmesh-ctl sync "MyHomeWiFi"

# Manually trigger cross-protocol 802.11v BTM steering (auto-routed to local hostapd / 1905 / ubus / AiMesh RAST)
zmesh-ctl roam AA:BB:CC:11:22:33 68:DB:54:AA:11:25
```

---

## License

This project is licensed under [GPL-2.0-only](LICENSE).
