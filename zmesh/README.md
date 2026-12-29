# ZMesh — 打破品牌围墙的跨厂商 Wi-Fi Mesh 控制端与 802.11k/v/r 无缝漫游引擎

**简体中文** | [English](README_EN.md)

[![License: GPL-2.0-only](https://img.shields.io/badge/License-GPL--2.0--only-blue.svg)](LICENSE)
[![OpenWrt](https://img.shields.io/badge/OpenWrt-23.05%20%7C%2024.10%20%7C%2025.12-00B5E2.svg)](https://openwrt.org/)
[![C11 POSIX](https://img.shields.io/badge/C-POSIX%20C11-555555.svg)](#架构设计)
[![Protocols](https://img.shields.io/badge/Protocols-7%20Modular%20Backends-2EA44F.svg)](#支持的厂商与-mesh-协议类型)
[![Zero NPU](https://img.shields.io/badge/Hardware-Zero%20NPU%20Lock--in-F59E0B.svg)](#核心功能矩阵)

> **用一台普通 OpenWrt 路由器，把家里不同品牌的路由器组进同一张无缝漫游 Mesh 网。**  
> 无需专有 NPU、无需厂商闭源内核、甚至**无需给旧路由刷机或装插件**——原生直连 **TP-Link 易展 (TPDS)**、**华硕 AiMesh**、**QWRT QMesh**、**中兴 OEM**、**原版 OpenWrt / ImmortalWrt** 与 **WFA EasyMesh R1–R3+**，同时直接接管主路由自身 Wi-Fi，提供全网统一的 **802.11k/v/r 无缝漫游** 与现代 **LuCI 可视化管理界面**。

---

## 支持的厂商与 Mesh 协议类型

| 厂商 / 固件生态 | Mesh 协议类型 | 接入方式 | 协议模块 | 核心支持能力 |
| :--- | :--- | :---: | :---: | :--- |
| **TP-Link / 水星 (Mercusys)** | **TP-Link 易展 / EasyMesh (TPDS)**<br>(`OUI 00:0A:EB`) | **免刷机·原厂协议直连** | `tplink_tpds` | 完整 8 步 WSC M1–M8 配网、4-Way 密钥握手、AES-128-CCM 加密隧道、拓扑/终端/信号采集、远程 LED/信道/功率/重启、802.11v 漫游引导 (`0x4A`) 与终端踢除 (`0x49`) |
| **华硕 ASUS / QWRT (QMesh)** | **ASUS AiMesh / QWRT QMesh**<br>(`OUI F8:32:E4`) | **零注入·免改固件** | `aimesh` | `0x88CC` LLDP + `UDP 9999` 自动发现 + `TCP/UDP 7788 cfg_mnt` RSA-2048/AES-256-ECB 加密配网、无线同步、终端上报、RAST 漫游引导与远程运维 |
| **标准 OpenWrt / ImmortalWrt / QWRT** | **OpenWrt 原生远控 (LLDP + ubus)**<br>(`nl80211` / `qcawificfg80211` / `mtwifi`) | **零注入·免装插件** | `owrt_ubus` | 无需在子节点安装任何二进制：`0x88CC` LLDP 发现 + `uhttpd-mod-ubus` 纳管、`uci.apply` 2PC 防失联同步、多驱动终端遥测与 `hostapd` 802.11v BTM 引导 |
| **中兴 ZTE** | **ZTE OEM EasyMesh 扩展**<br>(`OUI 00:19:C6`) | **免刷机·原厂协议直连** | `zte_oem` | IEEE 1905.1 TLV `0x0B` 线缆级扩展翻译（纯协议实现，零专有 NPU 耦合），支持中兴系 EasyMesh 路由纳管与拓扑协同 |
| **主流商用 EasyMesh 品牌**<br>*(H3C / 锐捷 / 网件 / 腾达 / 运营商定制 / prplMesh 等)* | **WFA EasyMesh R1–R3+**<br>(IEEE 1905.1a + WSC 2.0) | **标准协议原生直连** | `easymesh` | 标准 1905.1a CMDU 发现与拓扑查询、RFC 3526 DH-1536 + AES-128-CBC WSC M1–M2 自动配网、标准 802.11v Client Steering (`0x8014`) |
| **异构闭源驱动 / 标准 OpenWrt 子节点**<br>*(高通 QSDK 12.x / 联发科 `mtwifi`/`mt_dbdc` / Airoha `AN7581` / 任意 OpenWrt)* | **EasyMesh R2 + `ZMesh-Ext v1`**<br>(`OUI 02:5A:4D` + `ZML2` + UDP `19051`) | **微代理深度协同**<br>([`zmesh-agent`](https://github.com/fxfall/zmesh-agent)) | `zmesh_ext` / `zml2` | **推荐取代 `prplMesh`**：~130 KiB 零依赖静态 C11 单文件、兼容默认 `wpad-basic-*`、Canonical IR 多网/Guest/IoT/ACL 增量同步、802.11k `0x0A` 邻区注入、802.11r `0x0B` 确定性 FT-SAE 密钥、`0x09 ROAM_FLUSH` 幽灵终端秒清与 `setsid()` 2PC 死人开关回滚 |
| **主控路由器本机 Wi-Fi (`slot=0`)** | **OpenWrt 本地 `mac80211` / `hostapd`**<br>(2.4G / 5G / 6G 三频) | **主控原生自管** | `zmeshd_local_hapd` + `sync-local-wifi` | 标准 OpenWrt 开箱自动拉起出厂禁用射频并同步主网/访客/IoT/ACL/单机信道功率，直连 `/var/run/hostapd` 与全网异构子节点共享 11k 邻区池与 11v/11r 互漫游 |

### 四大核心亮点

- **真正跨品牌混组**：客厅用标准 OpenWrt 做主控，卧室接 TP-Link 易展、书房接华硕 AiMesh、阳台接旧 QWRT 或运营商 EasyMesh 路由——统一 SSID、统一管理界面、统一跨节点漫游，告别“换路由必须全家桶”的厂商绑定。
- **主控一台搞定（零 NPU 依赖）**：纯 POSIX C11 编写，彻底剥离特定 SoC 与专有 NPU 依赖；任意 x86/ARM/MIPS 标准 OpenWrt（23.05 / 24.10 / 25.12）均可同时充当 **本机 Wi-Fi 主控 + 多协议 Mesh 控制器**，并与本机 `zmesh-agent` 自动互斥防冲突。
- **三层无缝漫游引擎（L0 + L1 + L2）**：纯 Linux 内核 `NETLINK_ROUTE` + `<40μs` `RTM_DELNEIGH` + 防反向投毒 RARP 实现亚毫秒零黑洞切换；按 exact-SSID 聚合 802.11k 邻区、三态 802.11r 自动避让与确定性 FT-SAE 密钥同步、两阶段 802.11v BTM 引导与零乒乓防抖。
- **极致轻量化与可裁剪架构**：7 个协议模块全部支持编译期静态裁剪（`--gc-sections` 物理剥离未选协议与密码学代码）与运行时独立 `.so` 动态加载，同时提供零注入与微代理双路线覆盖存量与异构设备。

---

## ZMesh 开源生态仓库

| 仓库 | 定位与职责 | 状态 |
| :--- | :--- | :--- |
| **[fxfall/zmesh](https://github.com/fxfall/zmesh)**（本仓库） | **主控端 + 无缝漫游引擎 + OpenWrt LuCI**：包含 `zmeshd`（含本机 Wi-Fi 纳管与 L0/L1/L2 漫游引擎）、`zmeshd-ir`（7 个可裁剪静态/动态协议模块）、`zmesh-ctl`、`sync-local-wifi` 与 `luci-app-zmesh`。 | 核心功能完备 / v1.2.0 |
| **[fxfall/zmesh-agent](https://github.com/fxfall/zmesh-agent)** | **下一代轻量化受控微代理（取代 `zmesh-prplmesh`）**：零依赖静态 C11（~130 KiB），兼容标准 `wpad-basic-*`，原生支持标准 OpenWrt (`openwrt`/`mac80211`) 与统一 `qwrt` (QCOM/MTK/AN7581) 后端，输出 EasyMesh R2 + `ZMesh-Ext v1`（11k/v/r FT-SAE、`0x09 ROAM_FLUSH`、2PC 回滚）。 | 已就绪 / v1.2.0 |
| **[fxfall/zmesh-prplmesh](https://github.com/fxfall/zmesh-prplmesh)** | **传统 prplMesh 6.2.0 兼容基线**：面向仅需严格复用上游 `prplMesh` 的场景；新部署推荐直接采用 `zmesh-agent`。 | 维护兼容 |

---

## 核心功能矩阵

| 能力域 | 状态 | 工程实现与关键机制 |
| :--- | :---: | :--- |
| **标准 OpenWrt 通用兼容（零 NPU 耦合）** | ✅ 可用 | 纯 POSIX C11 与标准 Linux/OpenWrt 接口，彻底移除专有 NPU ioctl/设备节点耦合；兼容 OpenWrt 23.05 / 24.10 / 25.12（`mac80211`、`nl80211`、`UCI`、`ubus`、`hostapd`），任意 x86/ARM/MIPS OpenWrt 路由均可直接编译部署 |
| **主控本机 Wi-Fi 全生命周期自控** | ✅ 可用 | **配置侧**：`/usr/libexec/zmesh/sync-local-wifi` 幂等同步主网 SSID/加密/双频合一/访客网/IoT/MAC ACL/单节点信道与功率覆写，自动拉起标准 OpenWrt 出厂禁用射频并补齐缺失默认 AP；自动按 `hostapd.sh`/`ap.uc` 契约派生确定性 `HMAC-SHA256` FT-SAE `r0kh`/`r1kh` 或 `ft_psk_generate_local`。<br>**控制面**：`zmeshd_local_hapd` 直连本机 `/var/run/hostapd` 控制套接字（自动兼容 `network` 组权限），将本机 VAP 作为 `slot=0` 纳入统一拓扑、1–2s 终端信号/速率采集、802.11k 邻区下发、802.11v BTM 引导及漫游后 `DEAUTHENTICATE` 幽灵终端踢除；与 `zmesh-agent` 自动互斥防冲突 |
| **L0 亚毫秒零黑洞数据面引擎 (`zmeshd_datapath`)** | ✅ 可用 | 纯标准 Linux 内核机制实现零厂商依赖的漫游切换零断流：非阻塞 `NETLINK_ROUTE` (`RTNLGRP_NEIGH \| RTNLGRP_LINK`) 实时感知网桥 FDB 端口迁移与热插拔、`<40μs` 原生 `AF_BRIDGE RTM_DELNEIGH (NTF_MASTER \| NTF_SELF)` 精准清表、零 `fork` `/sys/class/net/<br>/brforward` 16B 二进制 FDB 解析、按端口精准排除目标端口与纯本地非 WDS VAP 的 IEEE 802.3 RARP (`0x8035`, `op=3`) 防反向投毒广播、250ms 幂等防抖窗口与非阻塞 `/usr/libexec/zmesh/hooks.d/roam.d/*`（默认 `10-bridge-fdb.sh`） |
| **L1/L2 802.11k/v/r 无缝漫游引擎 (`zmeshd_roam`)** | ✅ 可用 | **L1 邻区与 11r 三态自适配**：按 exact-SSID 聚合全网本机及异构节点 BSSID，通过 `0x0A` / `rrm_nr_set` 实时同步 802.11k Neighbor Report；支持 802.11k Beacon Request/Report (`0x12`/`0x13`) 辅助选路与客户端按节点/频段 (`2g`/`5g`/`6g`) 绑定；802.11r 支持 `auto` / `1` / `0` 三态，检测到异构节点或不支持 FT-SAE 的驱动时自动避让降级为 802.11k/v 无缝漫游并输出 `ft_block_reason`。<br>**L2 智能漫游引导**：弱信号即时追踪 EWMA RSSI 滤波、2.4G/5G 独立阈值与滞回保护、可配置宽限期/接受锁/冷却/防乒乓保护（短期回切抑制 + 20 分钟高频弹跳锁）与可配置 `0x8015` 拒签指数退避、Soft→Hard 两阶段 BTM 引导、跨节点 `0x09 ROAM_FLUSH` 广播与幽灵终端立即清理 |
| **`zmeshd` 控制平面守护进程** | ✅ 可用 | Linux `AF_PACKET` + 内核动态 BPF 过滤（仅放行已加载模块注册的 EtherType）、内存凭据保险箱（不落盘明文管理密码）、1 小时解绑墓碑防复活、Unix Socket JSON-RPC 2.0（含 `zmesh.roam.status` 实时可观测接口）与可选 UDP `19051` (`"ZM19"`) 穿透 |
| **`zmeshd-ir` 混合模块化翻译器** | ✅ 可用 | 支持 **编译期静态裁剪 + 运行时 `dlopen` `.so` + 声明式 JSON 机型 Profile** 三级扩展；严格保持 ABI v1 二进制稳定与零厂商硬编码渗透 |
| **WFA EasyMesh R1–R3+ & 多厂商 L2 模块** | ✅ 可用 | 完整 IEEE 1905.1a CMDU 编解码、RFC 3526 DH-1536 + AES-128-CBC WSC 2.0 M1–M2 自动配网、802.11v Client Steering (`0x8014`)；内置 `easymesh`、`tplink_tpds` (`00:0A:EB`)、`zte_oem` (`00:19:C6`)、`zml2`、`zmesh_ext` (`02:5A:4D`) 均可独立裁剪 |
| **零注入 QWRT / OpenWrt 模块 (`owrt_ubus`)** | ✅ 可用 | 无需向对端固件植入任何二进制：基于 `0x88CC` LLDP 发现 + `uhttpd-mod-ubus` (`POST /ubus`)，支持 `nl80211` / QCA `qcawificfg80211` / MTK `mtwifi` 射频与终端遥测、`uci.apply(rollback=true, timeout=30)` + `uci.confirm` 2PC 防失联同步及 `hostapd` 802.11v BTM 漫游引导 |
| **零注入 QMesh / 华硕 AiMesh 模块 (`aimesh`)** | ✅ 可用 | 无需修改对端固件：零外部依赖实现 `0x88CC` (`OUI F8:32:E4`) LLDP + `UDP 9999` `asusdiscovery` + `TCP/UDP 7788` `cfg_mnt` + RSA-2048/AES-256-ECB 握手，支持 QWRT QMesh Node 与原厂华硕 AiMesh 子节点加密配网、无线同步、终端上报、RAST 漫游引导与远程运维 |
| **`luci-app-zmesh` 管理界面与 `zmesh-ctl` CLI** | ✅ 可用 | 现代响应式 OpenWrt LuCI 界面 + `ucode` `rpcd` 后端：实时拓扑与本机/远程无线终端统一展示（修复 `ubus.list()` 枚举与 `10 bps` 速率换算）、无缝漫游引擎 KPI 与事件追踪面板、单节点射频/功率/信道覆写、7 模块状态与零注入纳管弹窗、全量 DOM 安全渲染防 XSS 与完整中英双语 (`zh_Hans`) |

---

## 架构设计

```text
  LuCI (luci-app-zmesh)     /     zmesh-ctl CLI     /     外部管理面
                         │ (Unix Domain Socket JSON-RPC 2.0)
                         ▼
  ┌───────────────────────────────────────────────────────────────────────────┐
  │ zmeshd 控制平面守护进程                                                    │
  │  ├── zmeshd_local_hapd : 直连本机 /var/run/hostapd (slot=0 自控本机 Wi-Fi) │
  │  ├── sync-local-wifi   : 幂等同步 UCI wireless / 11k/v/r / 确定性 FT 密钥  │
  │  ├── zmeshd_roam       : L1/L2 11k 邻区池 + 11r 三态避让 + 两阶段 BTM 引导 │
  │  ├── zmeshd_datapath   : L0 Netlink FDB 迁移 + RTM_DELNEIGH + RARP 防黑洞  │
  │  └── hooks.d/roam.d/*  : 非阻塞漫游钩子 (默认 10-bridge-fdb.sh，零 NPU 依赖)│
  └──────────────────────────────────┬────────────────────────────────────────┘
                                     │ ABI v1 内部接口 (零厂商硬编码渗透)
  ┌──────────────────────────────────▼────────────────────────────────────────┐
  │ zmeshd-ir (协议翻译引擎：Wire / L3 RPC <-> Canonical IR)                    │
  │  ├── [L2 原厂与标准模块]  easymesh / tplink_tpds / zte_oem / zml2          │
  │  ├── [零注入远控模块]     owrt_ubus (OpenWrt/QWRT) / aimesh (QMesh/ASUS)   │
  │  ├── [受控代理扩展模块]   zmesh_ext (ZMesh-Ext v1, OUI 02:5A:4D)           │
  │  └── [热加载声明库]       /usr/share/zmesh/profiles/*.json                 │
  └───────────────────────────────────────────────────────────────────────────┘
```

### 协议模块按需裁剪与全量构建

所有 7 个协议模块均支持 **编译期静态裁剪** 与 **运行时独立 `.so` 子包安装**：

- **全量模式（默认）**：`CONFIG_ZMESH_BUILD_FULL=y` 将全部 7 个协议模块静态编入 `zmeshd`，开箱即用。
- **精细裁剪模式**：关闭 `CONFIG_ZMESH_BUILD_FULL`（若同时关闭 `CONFIG_ZMESH_ENABLE_DLOPEN` 则启用 `-DZMESH_STATIC_ONLY -Wl,--gc-sections`，未选模块的符号及 RSA-2048/AES-256-ECB 密码学原语将被链接器 100% 物理剥离），或按需仅安装 `zmesh-mod-owrt-ubus`、`zmesh-mod-aimesh`、`zmesh-mod-tplink-tpds` 等独立 `.so` 插件包。
- **双零注入共存优先级**：当对端广播含 `OUI F8:32:E4` 的 LLDP 帧（如 QWRT QMesh `role='node'` 或华硕 AiMesh）时，`aimesh` 模块以优先级 `92` 接管，`owrt_ubus` 自动退让；对于标准 OpenWrt / ImmortalWrt 或未启用 QMesh 的 QWRT 设备，`owrt_ubus` 以优先级 `75` 接管。
- **主控与本机 Agent 互斥保护**：当本机路由器运行 `zmeshd`（`role='controller'`）并完成主控 Wi-Fi 配置后，启动脚本自动停用并避让本机 `zmesh-agent`，避免本机控制面竞争；当路由器切换为受控子节点（`role='agent'`）时则由 `zmesh-agent` 接管。

---

## 仓库目录结构

```text
.
├── docs/
│   ├── ZMESH-EXT-V1-SPEC.md                 # ZMesh-Ext v1 开放扩展协议规范 (OUI 02:5A:4D)
│   ├── ZERO-INJECT-PROTOCOLS-DEDUCTION.md   # 双零注入组件逆向推演与反证台账
│   └── CROSS-PLATFORM-ROAMING-DEDUCTION.md  # 跨平台 11k/11v/11r 无缝漫游推演与验证记录
├── zmesh/                                   # 核心控制端、漫游引擎与翻译器软件包
│   ├── Makefile                             # OpenWrt 软件包与 7 模块 Kconfig 裁剪定义
│   ├── Makefile.standalone                  # 脱离 OpenWrt 的独立 POSIX C11 构建与完整 ASan/UBSan 测试矩阵
│   ├── include/                             # 共享 common / crypto / 1905.1+LLDP / IR / ABI v1 头文件
│   ├── src/
│   │   ├── common/                          # 零依赖基础库、RSA-2048/AES-256/DH-1536 与 1905.1/LLDP 编解码
│   │   ├── translator/                      # zmeshd-ir 翻译器核心与条件编译内置注册表
│   │   ├── modules/                         # 7 个双模协议模块（内置 & 动态 .so 同源编译）
│   │   ├── profiles/                        # 声明式 JSON 机型 Profile
│   │   ├── daemon/                          # zmeshd 主控、本地 hostapd 桥、L0 数据面与 L1/L2 漫游引擎
│   │   └── cli/                             # zmesh-ctl 跨平台 JSON-RPC CLI 与升级工具
│   ├── files/                               # OpenWrt UCI 配置、procd 服务、sync-local-wifi 与通用 roam.d 钩子
│   └── tests/                               # 裁剪/全量、owrt_ubus、aimesh 及 M1–M5 / 7 协议漫游矩阵测试套件
└── luci-app-zmesh/                          # OpenWrt LuCI 管理界面与 ucode rpcd 后端
```

---

## 快速开始

### 1. 标准 OpenWrt 集成与编译

将本仓库（以及可选的 `zmesh-agent`）放入 OpenWrt SDK 或源码树的 `package/`（或自定义 Feed）目录，在 `make menuconfig` 中选中：

- `Network -> Wireless -> zmesh`（主控端与无缝漫游引擎，默认勾选 `CONFIG_ZMESH_BUILD_FULL`）
- `LuCI -> Applications -> luci-app-zmesh`（Web 管理界面与 `ucode` 后端）

在标准 OpenWrt 主路由上安装并完成首次 Wi-Fi 配置后：
1. `zmeshd` 通过 `/usr/libexec/zmesh/sync-local-wifi` 自动拉起并同步本机所有 2.4G / 5G / 6G 射频（含 802.11k/v/r 与 FT-SAE 确定性密钥）；
2. `zmeshd_local_hapd` 自动接入 `/var/run/hostapd` 对本机 AP 与终端进行实时遥测、邻区注入与 BTM 引导；
3. 子节点通过有线或无线接入同一网桥（默认 `br-lan`）即可经 EasyMesh / 零注入协议 / `zmesh-agent` 自动入网并协同漫游。

### 2. 脱离 OpenWrt 的独立 POSIX 构建与数字孪生验证（Linux / macOS）

```sh
# 全量构建并运行全部 ASan+UBSan 测试套件（裁剪/全量、owrt_ubus、aimesh、M1-M5 及 7 协议漫游矩阵）
make -C zmesh -f Makefile.standalone clean all

# 按需裁剪构建（示例：仅编入 EasyMesh + 两个零注入模块，不含 zmesh_ext）
make -C zmesh -f Makefile.standalone \
  ZMESH_BUILTIN_MODS="easymesh owrt_ubus aimesh" \
  ZMESH_DYN_MODS="" bins
```

### 3. 常用运维与漫游诊断命令

```sh
# 查看主控运行状态与 L0/L1/L2 无缝漫游引擎可观测指标
zmesh-ctl status
zmesh-ctl roam-status

# 查看已加载的协议模块（7 模块内置/动态状态）
zmesh-ctl modules

# 零注入纳管原版 OpenWrt / QWRT 子节点（密码仅驻留 zmeshd 内存保险箱，不落盘）
zmesh-ctl adopt 192.168.1.2 --proto owrt_ubus --user root --pass 'YourAdminPassword'

# 零注入触发 QWRT QMesh (role=node) 或华硕 AiMesh 子节点发现与加密配网
zmesh-ctl adopt 192.168.1.3 --proto aimesh

# 查看已纳管节点并下发全网（含本机与各子节点）Wi-Fi 意图同步
zmesh-ctl nodes
zmesh-ctl sync "MyHomeWiFi"

# 手动触发跨协议 802.11v BTM 漫游引导（自动路由至本机 hostapd / 1905 BTM / ubus / AiMesh RAST）
zmesh-ctl roam AA:BB:CC:11:22:33 68:DB:54:AA:11:25
```

自动漫游引导说明：

- 引导本机弱信号终端前，先通过 802.11k 信标测量（`REQ_BEACON`）询问终端实测能收到哪些 AP，按其报告的信号决策；终端不支持或拒绝测量时，仅发送可拒绝的 Soft BTM，不强制断开。连在子节点上的终端无实测报告时同样仅发 Soft BTM。
- 启用防乒乓保护时，除单次折返窗口屏蔽外，同一终端在 60 秒内被引导 3 次后将进入 1200 秒（20 分钟）乒乓锁定（内存态，`zmeshd` 重启后清零）。
- 终端绑定节点/频段（`config client` 的 `pinned_node` / `pinned_band`）：未在目标节点/频段时通过温和 BTM 引导过去，已在绑定节点上时不再引导离开；绑定节点离线时自动回退为普通漫游。

---

## 开源协议

本项目基于 [GPL-2.0-only](LICENSE) 许可协议开源。
