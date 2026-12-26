#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TP="$ROOT/third_party"
FW="$ROOT/firmware"
mkdir -p "$TP" "$FW"

WINAWDL_COMMIT="0db7031589dc2bca03c0893db341176376962047"
ITLWM_COMMIT="96ff71e0211789239f6fbf6b64ac8e7fd22b41aa"

if [ ! -d "$TP/nekodrop" ]; then
  echo "Cloning nekodrop..."
  git clone --depth 1 https://github.com/zheznanohana/nekodrop.git "$TP/nekodrop"
fi

if [ ! -d "$TP/winawdl" ]; then
  echo "Cloning winawdl + OWL..."
  git clone https://github.com/raph559/winawdl.git "$TP/winawdl"
  git -C "$TP/winawdl" checkout "$WINAWDL_COMMIT"
  git -C "$TP/winawdl" submodule update --init upstream/owl
  git -C "$TP/winawdl/upstream/owl" submodule update --init radiotap
  python3 "$TP/nekodrop/scripts/patch-awdl.py" "$TP/winawdl"
fi

if [ ! -f "$FW/iwlwifi-QuZ-a0-hr-b0-68.ucode" ]; then
  echo "Downloading SHA-256 verified AX201 firmware..."
  curl -sSL -o "$FW/iwlwifi-QuZ-a0-hr-b0-68.ucode" \
    "https://raw.githubusercontent.com/retropineaple/ForbiddenItlwm/${ITLWM_COMMIT}/itlwm/firmware/iwlwifi-QuZ-a0-hr-b0-68.ucode"
  echo "b2ecffd017e337712a37d7b54ab73c1296dd9752df58ed3258aa9b4ed79cec31  $FW/iwlwifi-QuZ-a0-hr-b0-68.ucode" | sha256sum -c -
fi

echo "Upstream sources and firmware ready."
