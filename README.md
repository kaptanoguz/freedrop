<p align="center">
  <img src="assets/freedrop-logo.png" width="112" alt="FreeDrop logo" />
</p>

<h1 align="center">FreeDrop</h1>

<p align="center">
  Native Apple AirDrop for Linux on your built-in Intel Wi-Fi card — without dropping your internet connection.
</p>

<p align="center">
  <img alt="Platform" src="https://img.shields.io/badge/platform-Linux%20x86__64-1f2937?style=flat-square" />
  <img alt="Hardware" src="https://img.shields.io/badge/Wi--Fi-Intel%20AX201%20(vfio--pci)-2563eb?style=flat-square" />
  <img alt="UI" src="https://img.shields.io/badge/UI-GTK4%20%2B%20Libadwaita-4b5563?style=flat-square" />
  <img alt="License" src="https://img.shields.io/badge/license-GPL--2.0%20%2F%20GPL--3.0-0d9488?style=flat-square" />
</p>

---

## Overview

FreeDrop brings native two-way **AirDrop** (iPhone, iPad, Mac ⇄ Linux) to Linux desktops using the built-in Intel Wi-Fi adapter via `vfio-pci` — no USB Wi-Fi dongle, no custom kernel module, no disabling Secure Boot, and no offline AirDrop mode.

When FreeDrop is turned on:
- **`freedrop-radio`** takes the Intel Wi-Fi card in user mode via `vfio-pci` + IOMMU DMA and runs two virtual interfaces concurrently:
  - **AWDL** (channel 44 @ 80 MHz, or 2.4 GHz channel 6 @ 20 MHz)
  - **Wi-Fi station** bridged to `freedrop0` so your internet stays online
- **`freedrop-awdld`** speaks Apple's AWDL protocol (patched OWL) over `awdl0` IPv6.
- **`freedrop-airdrop`** handles mDNS discovery, BlueZ BLE Wake beacons, TLS 1.3, and streaming file transfers.
- **`freedropd`** manages safe handoff as a `systemd` service and unconditionally restores `iwlwifi` and your Wi-Fi connection when turned off.
- **FreeDrop Desktop** (`GTK4 + Libadwaita` + system tray) runs completely unprivileged — no `sudo` prompts during daily use.

## Features

- One-click **On / Off** toggle from the app header or system tray
- **Concurrent Wi-Fi**: stays connected to your active NetworkManager Wi-Fi network while AirDrop is on
- **BlueZ BLE Wake**: automatically wakes nearby iPhones/iPads so they appear without juggling settings
- **Two-way native AirDrop**: receive photos, videos, and files into `~/Downloads/FreeDrop`, or drag-and-drop / pick files to send
- **Desktop notifications** with **Accept / Decline** actions
- **5 GHz (80 MHz)** fast mode and **2.4 GHz (20 MHz)** compatibility mode
- **Automatic restore**: returns the card to `iwlwifi` cleanly on stop, logout, or shutdown

## Download

Prebuilt Linux releases are available on the **[Releases page](https://github.com/kaptanoguz/freedrop/releases/latest)**:

- **Debian / Ubuntu / Linux Mint:** Download `freedrop_0.1.0_amd64.deb` and run:
  ```bash
  sudo apt install ./freedrop_0.1.0_amd64.deb
  ```
- **Universal Linux (AppImage):** Download `FreeDrop-0.1.0-x86_64.AppImage`, make it executable, and run:
  ```bash
  chmod +x FreeDrop-0.1.0-x86_64.AppImage
  ./FreeDrop-0.1.0-x86_64.AppImage
  ```
  On first launch, click **Install Service** (or run `--install-service`) to set up `freedropd.service`.

> **Windows:** FreeDrop targets Linux. For native AirDrop on Windows using your built-in Wi-Fi card (Intel, MediaTek, and Realtek), use **[nekodrop](https://github.com/zheznanohana/nekodrop)**.

## Tested Hardware & Compatibility

Check whether your Wi-Fi card and IOMMU group are supported before installing:

```bash
./scripts/check-card.sh
```

See **[COMPATIBILITY.md](COMPATIBILITY.md)** for the full Intel matrix and a side-by-side comparison with **[Owly](https://github.com/t4t5/owly)** (for MediaTek/Realtek/Atheros cards using native Linux kernel drivers).

- **Intel Wi-Fi 6 AX201** (`8086:a0f0`, `QuZ-a0-hr-b0`) on Linux Mint 27 / Ubuntu base (kernel 7.0, isolated IOMMU group, `vfio-pci`)
- **BlueZ** Bluetooth controller with `LEAdvertisingManager1` support (e.g., AX201 Bluetooth)
- Verified live two-way transfers with **iPhone** over 5 GHz channel 44 @ 80 MHz while staying connected to a 5 GHz WPA2 router

> **Requirement:** Your Wi-Fi card must be in its own IOMMU group (check `/sys/bus/pci/devices/<BDF>/iommu_group/devices/`).

## Build & Install

### Dependencies (Debian / Ubuntu / Linux Mint)

```bash
sudo apt install git cmake build-essential libssl-dev libev-dev rustc cargo \
  python3 python3-gi python3-dbus gir1.2-gtk-4.0 gir1.2-adw-1 \
  gir1.2-ayatanaappindicator3-0.1 gir1.2-notify-0.7 dhcpcd-base
```

### Build

```bash
git clone https://github.com/kaptanoguz/freedrop.git
cd freedrop
./scripts/fetch-upstream.sh
./scripts/build.sh
```

### Install

```bash
sudo ./scripts/install.sh
```

Launch **FreeDrop** from your application menu or run:

```bash
freedrop
```

### Uninstall

```bash
sudo ./scripts/uninstall.sh
```

## Architecture

```
FreeDrop GUI (GTK4 + Libadwaita, unprivileged)
  └── /run/freedrop/control.sock (JSON-Lines)
        └── freedropd (systemd root daemon)
              ├── freedrop-radio (vfio-pci + iwx user-mode driver)
              │     ├── freedrop0 (Linux TAP → internet via DHCP)
              │     └── /run/freedrop/radio.sock
              ├── freedrop-awdld (patched OWL → awdl0 IPv6)
              └── freedrop-airdrop (Rust mDNS + TLS 1.3 + HTTPS :8771)
                    └── ble-wake.py (BlueZ LEAdvertisement1)
```

## Repository Layout

| Path | Description |
| --- | --- |
| `radio/` | Linux `vfio-pci`, IOMMU DMA, OpenSSL CCMP/crypto, TAP, and `AF_UNIX` radio server |
| `awdl/` | Linux `libev` + `AF_NETLINK` + `/dev/net/tun` I/O layer for patched OWL |
| `airdrop/` | BlueZ BLE Wake helper (`ble-wake.py`) |
| `daemon/` | `freedropd.py` system daemon, `systemd` unit, and NetworkManager rule |
| `ui/` | GTK4 + Libadwaita desktop app, Cinnamon/Ayatana tray indicator, CSS, `.desktop` file |
| `scripts/` | Upstream fetcher, patcher, build, install, and uninstall scripts |
| `assets/` | FreeDrop app logo and icon set |

## Credits & License

FreeDrop is built on top of open-source work from **nekodrop** (GPL-2.0), **winawdl** (GPL-3.0-or-later), **seemoo-lab/owl** (GPL-3.0), and **ForbiddenItlwm** / OpenBSD `iwx(4)`. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [LICENSE](LICENSE).
