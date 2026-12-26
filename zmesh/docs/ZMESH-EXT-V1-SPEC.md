# ZMesh-Ext v1 Wire Protocol Specification

> **Status**: Draft v1.0 (Wire Engine Ready; Controller `zmesh-mod-zmesh-ext` & `zmesh-agent` End-to-End Integration Under Active Development)  
> **License**: GPL-2.0-only  
> **Repositories**:
> - Controller & LuCI: [`fxfall/zmesh`](https://github.com/fxfall/zmesh)
> - Controlled Micro-Agent: [`fxfall/zmesh-agent`](https://github.com/fxfall/zmesh-agent)
> - Upstream EasyMesh Reference: [`fxfall/zmesh-prplmesh`](https://github.com/fxfall/zmesh-prplmesh)

---

## 1. Design Goals

`ZMesh-Ext v1` is an open, lightweight extension layered directly onto **IEEE 1905.1a / WFA EasyMesh R2** rather than replacing it:

1. **Universal Commercial EasyMesh Interoperability (Zero-Lock-In)**:
   - Any router running [`zmesh-agent`](https://github.com/fxfall/zmesh-agent) (for example deployed over SSH onto a third-party or locked router) speaks standard IEEE 1905.1a + EasyMesh R2 + WSC M1–M2 by default.
   - Standard third-party EasyMesh Controllers (ISP ONTs, commercial EasyMesh routers, prplMesh, etc.) silently ignore unknown IEEE 1905.1 Vendor Specific TLVs (`Type = 0x0B`) per IEEE 1905.1 §6.4.2, allowing them to discover, authenticate, and manage `zmesh-agent` out of the box.
2. **Automatic Capability Upgrade with `zmeshd`**:
   - When `zmesh-agent` talks to a `zmeshd` controller loaded with the optional `zmesh-mod-zmesh-ext` module, both sides detect `ZMesh-Ext v1` (`OUI 02:5A:4D`) during Discovery / AP-Autoconfiguration and seamlessly upgrade to **ZMesh Enhanced Mode** (Canonical IR delta sync, 2PC dead-man's-switch rollback, fine-grained 802.11k/v/r steering, HMAC-SHA256 anti-replay).
3. **Optional Ultra-Small Flash Pruning (`-DZMESH_NO_WSC`)**:
   - Standard builds keep minimal WSC M1–M2 enabled by default. Ultra-constrained flash targets may compile `zmesh-agent` with `-DZMESH_NO_WSC` to strip WSC DH-1536/AES-CBC while retaining `ZMesh-Ext v1` HMAC pairing with `zmeshd`.
4. **Transport Decoupling (L2 `0x893A` + Optional UDP Fallback)**:
   - The exact same 1905.1 + `ZMesh-Ext v1` CMDU bytes run over standard Ethernet L2 (`EtherType 0x893A`, Dst `01:80:C2:00:00:13` or unicast AL-MAC) by default, and may optionally be wrapped in UDP port `19051` (`"ZM19"` header) when traversing L3 boundaries or unmanaged switches that drop IEEE 802.1D multicast.

---

## 2. OUI & Vendor TLV Framing

All `ZMesh-Ext v1` payloads are carried inside standard **IEEE 1905.1 Vendor Specific TLVs (`Type = 0x0B`)**:

```text
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|  Type = 0x0B  |          Length (Big-Endian, >= 7)            |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
| OUI[0] = 0x02 | OUI[1] = 0x5A | OUI[2] = 0x4D | Magic = 0x5A  |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|  Version = 1  |    SubType    |     Flags     |  Payload ...  |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

- **OUI**: `02:5A:4D` — IEEE 802 Locally Administered Address (LAA) OUI (`bit 1 = 1`, `bit 0 = 0`, ASCII `"ZM"`). Guaranteed never to collide with IEEE-assigned commercial vendor OUIs (`00:0A:EB`, `00:19:C6`, etc.).
- **Magic**: `0x5A` (`'Z'`).
- **Version**: `0x01` (v1).
- **Flags**:
  - `bit 0 (0x01)`: `ZMESH_EXT_FLAG_ACK_REQ` — sender requests explicit acknowledgement.
  - `bit 1 (0x02)`: `ZMESH_EXT_FLAG_SIGNED` — CMDU includes a trailing `EXT_AUTH_MAC` (`0x06`) TLV.
  - `bit 2 (0x04)`: `ZMESH_EXT_FLAG_UDP_ENCAP` — frame originated from UDP fallback transport.
  - `bits 3..7`: Reserved (must be `0`).

---

## 3. SubType Registry

| SubType | Name | Carrier CMDU (`msg_type`) | Direction | Payload Layout |
| :--- | :--- | :--- | :--- | :--- |
| `0x01` | `EXT_CAPS` | `0x0000` (Discovery), `0x0003` (Topo Resp), `0x0007`/`0x0008` (Autocfg) | Both | `BE32 caps_bitmap` + `U8 role` + `U8 proto_mode` + `U8 backend_len` + `backend_id[...]` |
| `0x02` | `EXT_INTENT_DELTA` | `0x0004` (Vendor Specific) / `0x000A` (Renew) | Controller -> Agent | `BE32 tx_id` + `U8 akm_mask` + `U8 ch_2g` + `U8 ch_5g` + `U8 roam_flags` + `U8 ssid_len` + `ssid` + `U8 psk_len` + `psk` [+ optional per-band section, see §3.1] |
| `0x03` | `EXT_2PC_CTRL` | `0x0004` (Vendor Specific) | Both | `BE32 tx_id` + `U8 phase` (`1=PREPARE, 2=ACK, 3=COMMIT, 4=ROLLBACK, 5=NACK`) + `U8 err_code` + `BE16 deadline_sec` |
| `0x04` | `EXT_ROAM_STEER` | `0x8014` (Client Steer) / `0x0004` | Controller -> Agent | `U8 sta_mac[6]` + `U8 dst_bssid[6]` + `U8 dst_ch` + `U8 flags` + `BE16 disassoc_timer` |
| `0x05` | `EXT_TELEMETRY` | `0x0003` (Topo Resp) / `0x0004` | Agent -> Controller | `U8 radio_count` + `U8 sta_count` + `BE16 chan_util` + `S8 min_rcpi` + `U8 link_tier` + `BE32 uptime_s` |
| `0x06` | `EXT_AUTH_MAC` | Any signed CMDU | Both | `BE32 seq` + `U8 nonce[8]` + `U8 hmac_sha256_128[16]` |
| `0x0C` | `EXT_RADIO_CFG` | `0x0004` (Vendor Specific) | Controller -> Agent | `U8 band_bit` + `U8 mask` + `U8 channel` + `U8 htmode_len` + `htmode[htmode_len]` [+ `U8 power_dbm` if mask bit2] [+ `U8 disabled` if mask bit4] (see §3.2) |

### Capability Bitmap (`caps_bitmap` in `EXT_CAPS`)

| Bit | Mask | Meaning |
| :--- | :--- | :--- |
| 0 | `0x00000001` | Standard EasyMesh R2 Core (`0x0000/0x0002/0x0003/0x0007/0x0008/0x8014`) |
| 1 | `0x00000002` | WSC M1–M2 Enrollee / Registrar Enabled (clear when built with `-DZMESH_NO_WSC`) |
| 2 | `0x00000004` | `ZMesh-Ext v1` Canonical IR Delta (`EXT_INTENT_DELTA`) |
| 3 | `0x00000008` | 2PC Dead-Man's-Switch Rollback (`EXT_2PC_CTRL`) |
| 4 | `0x00000010` | 802.11k/v/r Fine Roaming & BTM Steering (`EXT_ROAM_STEER`) |
| 5 | `0x00000020` | Multi-SSID / VLAN / WPA3-SAE / MLO Intent Support |
| 6 | `0x00000040` | UDP Fallback Transport (`19051`) Enabled |
| 7 | `0x00000080` | Controller `zmeshd-ir` Enhanced Translator Ready |

### 3.1 `EXT_INTENT_DELTA` Optional Per-Band Section (split-band)

When the controller operates in split-band mode (`smart_connect = 0`, i.e. the
2.4 GHz and 5 GHz radios carry **different** SSID / passphrase / AKM), the
fixed-prefix credentials alone are not enough: a legacy agent would smear the
primary (2.4 GHz) SSID and passphrase over *every* radio and clobber the 5 GHz
configuration. To convey the per-band credentials without breaking older
peers, the controller **appends** an optional section after the PSK:

```text
  U8  n_bands                       number of per-band blocks (1..3)
  repeat n_bands times:
      U8  band_bit                  0 = 2.4 GHz, 1 = 5 GHz, 2 = 6 GHz
      U8  ssid_len
      ssid[ssid_len]
      U8  psk_len
      psk[psk_len]
      U8  akm_mask                  0 = inherit the intent-wide akm_mask
```

Compatibility rules:

- **New controller -> old agent:** the section is trailing data. The legacy
  parser consumes exactly the fixed prefix (it validates minimum length only)
  and ignores the remainder, so behaviour is identical to before (single
  credential applied to all bands). No regression.
- **Old controller -> new agent:** no trailing bytes are present, so the new
  agent sees `n_bands = 0` and takes the legacy single-credential path.
- **New controller -> new agent:** the agent applies each block only to the
  radio matching `band_bit` (via `band_mask = 1 << band_bit`), leaving the
  other band untouched.
- The section is emitted **only** when `split_band` is set; single-SSID
  (smart-connect) intents keep the exact historical byte layout.
- A malformed or truncated section degrades gracefully: the agent stops
  parsing, keeps the blocks decoded so far (possibly none) and falls back to
  the legacy single-credential behaviour.

### 3.2 `EXT_RADIO_CFG` Per-Band Channel / htmode / txpower / disabled Configuration

The controller uses this subtype to push a single per-band radio setting
(channel and/or htmode and/or txpower and/or disabled flag) to an agent
without touching the credential intent.
It is emitted in reaction to a `radio_cfg` or `txpower` node action
(LuCI / RPC) and is carried inside a `0x0004` (Vendor Specific) CMDU:

```text
  U8  band_bit                  0 = 2.4 GHz, 1 = 5 GHz, 2 = 6 GHz
  U8  mask                      bit0 = channel present, bit1 = htmode present,
                                bit2 = power_dbm present, bit4 = disabled present,
                                bits 3, 5..7 reserved (must be 0)
  U8  channel                   0 = auto (agent removes the channel option)
  U8  htmode_len                0..15
  htmode[htmode_len]            e.g. "HE40"; absent when htmode_len = 0
  [U8  power_dbm]               appended after htmode when mask bit2 set;
                                1..30 dBm, 0 = remove the txpower option (auto)
  [U8  disabled]                appended last when mask bit4 set;
                                1 = radio off, 0 = radio on
```

Semantics:

- `channel = 0` means *auto*: the agent removes the `channel` UCI option so
  the driver picks the channel.
- `htmode_len = 0` with `mask` bit1 set, or `htmode = "auto"`, means *remove*
  the `htmode` option (driver default bandwidth).
- `power_dbm = 0` means *remove* the `txpower` option (driver default power).
  The controller maps a `txpower` action's `power_level`
  (`high`/`middle`/`low`) to 30/20/10 dBm when no explicit dBm is given.
- `disabled` toggles the radio-level UCI `disabled` option; the controller
  only sets mask bit4 when the RPC carried an explicit `disabled` field, so
  an absent field never silently re-enables a radio.
- Minimum body is 4 bytes; optional bytes are appended in fixed order
  (power, then disabled). `htmode` is validated agent-side to `[A-Za-z0-9-]`.
- Applying is idempotent: an agent whose current configuration already matches
  the request performs no UCI write and no Wi-Fi reload.

Compatibility rules:

- **New controller -> old agent:** subtype byte `0x0C` is unknown, so the
  legacy agent's subtype dispatch ignores the TLV and the CMDU stays valid
  framing. No regression.
- **New controller (power/disabled) -> old agent (0x0C aware, pre-bit2/4):**
  the legacy agent parses the fixed 4-byte prefix plus `htmode` and ignores
  the appended bytes; channel/htmode changes still apply, power/disabled do
  not. No framing regression.
- **Old controller -> new agent:** the subtype is never emitted, so the new
  agent's handler simply never fires. No behaviour change.
- Radio configuration is applied independently of the last applied intent: it
  does not arm the 2PC dead-man switch and does not modify `EXT_INTENT_DELTA`.

### 3.3 Client Assoc Control (kick / block / unblock)

Client kick / block / unblock for ZMesh-Ext agents do **not** use an EXT
subtype. The controller emits the standard EasyMesh `CLIENT_ASSOC_CTRL`
CMDU (`0x8016`) carrying TLV `0x9D`:

```text
  U8  bssid[6]                  target radio BSSID (zero = any radio)
  U8  ctrl                      0 = block/kick, 1 = unblock
  U16 valid_sec (BE)            0 = agent default (30 s)
  U8  nsta                      number of STA MACs that follow (currently 1)
  U8  sta_mac[nsta][6]
```

The agent matches `bssid` against its radio BSSIDs (falling back to the
first radio when zero) and applies the ACL entry through the backend.

---

## 4. Dual-Mode Auto-Negotiation State Machine

```text
  [zmesh-agent Boot]
         │
         ├── Broadcasts 1905.1 Topology Discovery (0x0000)
         │   + AP-Autoconfig Search (0x0007)
         │   (includes standard 1905.1 TLVs + Vendor TLV 0x0B OUI 02:5A:4D EXT_CAPS)
         │
         ▼
  Receives AP-Autoconfig Response (0x0008) / Topology Query (0x0002)
         │
         ├── No 02:5A:4D EXT_CAPS TLV present?
         │     └─► Mode = EASYMESH_STD
         │         • Runs standard EasyMesh R2 + WSC M1-M2 (unless -DZMESH_NO_WSC)
         │         • Fully manageable by any third-party commercial EasyMesh Controller
         │
         └── Valid 02:5A:4D EXT_CAPS TLV present?
               └─► Mode = ZMESH_EXT
                   • Retains 1905.1 framing
                   • Upgrades to EXT_INTENT_DELTA + 2PC + EXT_ROAM_STEER + HMAC-SHA256
```

---

## 5. Security & Replay Protection (`EXT_AUTH_MAC`)

- **WSC M1–M2 Path (Standard EasyMesh)**: Uses RFC 3526 Group 5 (1536-bit DH), SHA-256 KDF (`AuthKey` + `KeyWrapKey`), AES-128-CBC PKCS#7 encrypted credentials, and HMAC-SHA256-64 authenticator per WFA WSC 2.0.
- **`ZMesh-Ext v1` Enhanced Path**: When a pairing pre-shared key (PSK) is configured, control frames (`EXT_INTENT_DELTA`, `EXT_2PC_CTRL`, `EXT_ROAM_STEER`) append an `EXT_AUTH_MAC` (`0x06`) TLV containing a strictly monotonic `BE32 seq`, 64-bit random `nonce`, and the first 16 bytes of `HMAC-SHA256(PSK, cmdu_header || preceding_tlvs || seq || nonce)`. Receivers reject non-monotonic `seq` values and verify the MAC in constant time.

---

## 6. Optional UDP Fallback Encapsulation

When L2 `0x893A` multicast is blocked by switches or VLANs, both endpoints may encapsulate the raw IEEE 1905.1 CMDU inside UDP datagrams (default port `19051`):

```text
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|   'Z' (0x5A)  |   'M' (0x4D)  |   '1' (0x31)  |   '9' (0x39)  |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|  EncapVer=1   |     Flags     |      CMDU Length (BE16)       |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|               Sender AL-MAC (6 bytes)                         |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
| Sender AL-MAC |    Raw IEEE 1905.1 CMDU Bytes (v0 + TLVs)...  |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```
