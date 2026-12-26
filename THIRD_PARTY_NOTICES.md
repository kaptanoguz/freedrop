# Third-Party Notices

FreeDrop builds upon open-source protocol implementations and drivers from the following projects:

- **nekodrop** (GPL-2.0): https://github.com/zheznanohana/nekodrop
  - User-mode Intel Wi-Fi radio backend (`iwxradio`, `radiocommon`) and Rust AirDrop engine (`nekodrop-airdrop`, `nekodrop-transfer`).
- **winawdl** (GPL-3.0-or-later): https://github.com/raph559/winawdl
  - AWDL frame fixups and OWL integration patches.
- **OWL — Open Wireless Link** (GPL-3.0): https://github.com/seemoo-lab/owl
  - Open implementation of Apple Wireless Direct Link (AWDL) and `radiotap`.
- **ForbiddenItlwm** / **OpenBSD `iwx(4)`** (ISC / GPL-2.0):
  - Intel API-68 firmware blobs downloaded directly from upstream and SHA-256 verified at setup time.

FreeDrop's Linux platform layer (`radio/`, `awdl/`, `airdrop/`), daemon (`daemon/`), and GTK4/Libadwaita desktop app (`ui/`) are licensed under **GPL-2.0-only** (see `LICENSE`). Because `awdld` links against OWL (GPL-3.0), distributed binaries of `freedrop-awdld` are subject to GPL-3.0-or-later.
