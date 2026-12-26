# Wi-Fi Card Compatibility

FreeDrop drives supported Wi-Fi cards in user mode through Linux `vfio-pci` and IOMMU DMA, so both AirDrop (AWDL) and your normal Wi-Fi connection stay active at the same time on a single card.

Run the standalone diagnostic script before installing to check your card and IOMMU group:

```bash
./scripts/check-card.sh
```

## Status Legend

- **✅ Verified** — Tested end-to-end on Linux hardware (two-way AirDrop + concurrent Wi-Fi).
- **🧪 Built-in (Untested on Linux)** — Supported by the Intel `iwx` backend compiled into `freedrop-radio` and verified upstream on Windows, awaiting Linux community reports.
- **🚧 Planned** — Supported upstream in `nekodrop` (`mtradio`, `mtkradio`, `devourer`, `rtw89radio`), not yet wired to the Linux VFIO layer.
- **❌ Unsupported** — Cannot currently run user-mode AWDL.

## Intel (`8086`) — Built-in `freedrop-radio` (`iwx` backend)

| Card / Family | PCI Device IDs | Firmware | Mode | Status |
| --- | --- | --- | --- | --- |
| **Intel Wi-Fi 6 AX201** (`QuZ-hr-b0`) | `A0F0` `43F0` | `iwlwifi-QuZ-a0-hr-b0-68.ucode` | Concurrent & Standalone | ✅ **Verified** (`8086:a0f0`, subsys `0074`, kernel 7.0) |
| **Intel Wi-Fi 6 AX201** (`Qu-hr-b0`) | `02F0` `06F0` `34F0` `3DF0` `4DF0` | `iwlwifi-Qu-b0/c0-hr-b0-68.ucode` | Concurrent & Standalone | 🧪 Built-in (Untested on Linux) |
| **Intel Wi-Fi 6 AX200** | `2723` | `iwlwifi-cc-a0-68.ucode` | Concurrent & Standalone | 🧪 Built-in (Untested on Linux) |
| **Intel Wi-Fi 6E AX210** | `2725` | `iwlwifi-ty-a0-gf-a0-68.ucode` + PNVM | Concurrent & Standalone | 🧪 Built-in (Untested on Linux) |
| **Intel Wi-Fi 6E AX211** (`So` CNVi) | `7AF0` `7A70` `51F0` `51F1` `54F0` `7F70` | `iwlwifi-so-a0-gf-a0-68.ucode` + PNVM | Concurrent & Standalone | 🧪 Built-in (Untested on Linux) |
| **Intel Wi-Fi 6E AX411 / AX1690** | Same as AX211 | `iwlwifi-so-a0-gf4-a0-68.ucode` + PNVM | Concurrent & Standalone | 🧪 Built-in (Untested on Linux) |
| **Intel Wireless-AC 9560 / 9462 / 9461** | Same as AX201 | `iwlwifi-Qu/QuZ-jf-b0-68.ucode` | Concurrent & Standalone | 🧪 Built-in (Untested on Linux) |
| **Intel Wi-Fi 6 AX203** (`Bz` CNVi) | `7740` | `iwlwifi-bz-b0-hr-b0-100.ucode` + PNVM | Concurrent & Standalone | 🧪 Built-in (Experimental) |
| **Intel Wi-Fi 6E AX211** (`Ma` CNVi) | `7E40` | `iwlwifi-ma-b0-gf-a0-89.ucode` + PNVM | Concurrent & Standalone | 🧪 Built-in (Experimental) |
| **Intel Wi-Fi 7 BE200 / BE201** | `272B` `A840` | API 100 / c107 (MLD) | Concurrent (Experimental) | 🧪 Built-in (Experimental) |
| **Intel Wireless-AC 9560 (8th/9th gen)** | `9DF0` | `iwm` legacy DMA | — | ❌ Unsupported |

> **Requirement:** Your Wi-Fi PCI device must sit alone in its own IOMMU group (no other active devices sharing the group). Intel laptops with VT-d enabled generally isolate the Wi-Fi controller automatically.

## Other Vendors — FreeDrop vs. Owly

If you have a **MediaTek**, **Realtek**, or **Qualcomm Atheros** card on Linux today, **[Owly](https://github.com/t4t5/owly)** takes a different approach: it uses the native Linux kernel drivers (`mac80211`) instead of `vfio-pci`. Here is how the two compare:

| Card Family | FreeDrop (`vfio-pci` user-mode) | Owly (Linux kernel driver) |
| --- | --- | --- |
| **Intel AX200 / AX201 / AX210 / AX211** | ✅ Concurrent Wi-Fi + AirDrop (AX201 verified) | ⚠️ Exclusive only / limited (no concurrent Wi-Fi) |
| **MediaTek MT7925** | 🚧 Planned (`mtradio` VFIO port) | ✅ Shared (Wi-Fi stays on) |
| **MediaTek MT7921 / MT7922** | 🚧 Planned (`mtkradio` VFIO port) | ⚠️ Exclusive only (shared fails) |
| **Realtek RTL8851BE / 8852AE / 8852BE / 8852CE** | 🚧 Planned (`devourer` / `rtw89radio`) | ✅ Shared |
| **Realtek RTL8922AE** | 🚧 Planned (`rtw89radio`) | ✅ Exclusive |
| **Qualcomm Atheros AR9271 / AR9287** | ❌ Not planned | ✅ Shared |
| **Qualcomm WCN6855 / WCN7850 (`ath11k/12k`)** | ❌ Not feasible in user-mode | ❌ Monitor limitations |
| **Broadcom BCM43xx** | ❌ Closed firmware | ❌ Closed firmware |

### Windows Users

FreeDrop targets Linux. For native AirDrop on **Windows** with the same built-in Wi-Fi card support (including MediaTek and Realtek), use **[nekodrop](https://github.com/zheznanohana/nekodrop)**.
