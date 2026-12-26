#!/usr/bin/env bash
# Download and SHA-256 verify Intel API-68 firmware blobs for FreeDrop.
# Usage: fetch-firmware.sh [target_dir] [--all]
set -euo pipefail

DEST="/usr/local/lib/freedrop/firmware"
ALL=0
for arg in "$@"; do
  if [ "$arg" = "--all" ]; then
    ALL=1
  else
    DEST="$arg"
  fi
done
mkdir -p "$DEST"

ITLWM_COMMIT="96ff71e0211789239f6fbf6b64ac8e7fd22b41aa"
BASE_URL="https://raw.githubusercontent.com/retropineaple/ForbiddenItlwm/${ITLWM_COMMIT}/itlwm/firmware"

fetch_blob() {
  local name="$1"
  local sha_upper="$2"
  local sha="$(echo "$sha_upper" | tr '[:upper:]' '[:lower:]')"
  local out="$DEST/$name"
  if [ -f "$out" ]; then
    if echo "$sha  $out" | sha256sum -c - >/dev/null 2>&1; then
      echo "OK (cached): $name"
      return 0
    fi
  fi
  echo "Downloading $name..."
  local tmp="${out}.tmp"
  curl -sSL --fail -o "$tmp" "$BASE_URL/$name"
  echo "$sha  $tmp" | sha256sum -c - >/dev/null
  mv -f "$tmp" "$out"
  chmod 644 "$out"
  echo "OK: $name"
}

if [ "$ALL" -eq 1 ]; then
  fetch_blob "iwlwifi-QuZ-a0-hr-b0-68.ucode" "B2ECFFD017E337712A37D7B54AB73C1296DD9752DF58ED3258AA9B4ED79CEC31"
  fetch_blob "iwlwifi-QuZ-a0-jf-b0-68.ucode" "76BCB0A3D5E744B75833C3B1D5512231C37F52F56AEE5D3F0830C554BFB3825B"
  fetch_blob "iwlwifi-Qu-b0-hr-b0-68.ucode"  "09CD336771BAD4FC41184131C805ABC3E136061F9E3FB5F92BCAC687A3F3976D"
  fetch_blob "iwlwifi-Qu-b0-jf-b0-68.ucode"  "15167F513E2596E82B34A99AA73783E5DFE5A713C289BAF3ADBE9809C90131F5"
  fetch_blob "iwlwifi-Qu-c0-hr-b0-68.ucode"  "80A25E1C86872F811A52FB6022F3F1182E2B4EC641954183AA20F492AB4055FB"
  fetch_blob "iwlwifi-Qu-c0-jf-b0-68.ucode"  "08ECD3782784DEB0C2D397D169B444ADC93257F984B4C0133A9058CDA53570BD"
  fetch_blob "iwlwifi-cc-a0-68.ucode"        "4847C55420863D20D111B6A72F1FE2CF9ECD143081C57353020099BE6E2AF40C"
  fetch_blob "iwlwifi-ty-a0-gf-a0-68.ucode"  "6CBC5C1D375E901C7CF57B2151CDB661B39157112884BB7D12DED69C210375EB"
  fetch_blob "iwlwifi-ty-a0-gf-a0.pnvm"      "D3CB727B4A912007E5E6D3E77827A029EF21BF3CB5010D2AAEF1220BFF4EF772"
  fetch_blob "iwlwifi-so-a0-gf-a0-68.ucode"  "08F78A57BD7052E07C2F597A0F22F5CD214EAF9F215912A467CDC2C1A1AE127D"
  fetch_blob "iwlwifi-so-a0-gf-a0.pnvm"      "AEDADB2C9E6EF9019902837D52C5CEB191603DB8EA0A34D522C164250D1E02E9"
  fetch_blob "iwlwifi-so-a0-gf4-a0-68.ucode" "665483F7F4D79235DC0C7CB281A32E49C7A7B8154B30E7891F45965698BA875C"
  fetch_blob "iwlwifi-so-a0-gf4-a0.pnvm"     "97C141B1201B538A30BB5E038FBD9AF6141118B3148D78DD6FEDF27287B0FD4E"
  fetch_blob "iwlwifi-so-a0-hr-b0-68.ucode"  "1550C08C54AE779AE3D3A6D5E99A4239AF2EF99C8404463A0869CD242A806BA0"
  fetch_blob "iwlwifi-so-a0-jf-b0-68.ucode"  "D152DDB16A12582216EFA70375764EABC506146422C27E08BF082F66A3E8CAB0"
  exit 0
fi

# Auto-detect local Intel Wi-Fi PCI ID
MATCHED=0
for dev in /sys/bus/pci/devices/*; do
  [ -r "$dev/vendor" ] && [ -r "$dev/device" ] || continue
  ven="$(cat "$dev/vendor" | sed 's/^0x//' | tr '[:lower:]' '[:upper:]')"
  did="$(cat "$dev/device" | sed 's/^0x//' | tr '[:lower:]' '[:upper:]')"
  [ "$ven" = "8086" ] || continue
  case "$did" in
    A0F0|43F0)
      fetch_blob "iwlwifi-QuZ-a0-hr-b0-68.ucode" "B2ECFFD017E337712A37D7B54AB73C1296DD9752DF58ED3258AA9B4ED79CEC31"
      fetch_blob "iwlwifi-QuZ-a0-jf-b0-68.ucode" "76BCB0A3D5E744B75833C3B1D5512231C37F52F56AEE5D3F0830C554BFB3825B"
      MATCHED=1
      ;;
    02F0|06F0|34F0|3DF0|4DF0)
      fetch_blob "iwlwifi-Qu-b0-hr-b0-68.ucode"  "09CD336771BAD4FC41184131C805ABC3E136061F9E3FB5F92BCAC687A3F3976D"
      fetch_blob "iwlwifi-Qu-c0-hr-b0-68.ucode"  "80A25E1C86872F811A52FB6022F3F1182E2B4EC641954183AA20F492AB4055FB"
      fetch_blob "iwlwifi-Qu-b0-jf-b0-68.ucode"  "15167F513E2596E82B34A99AA73783E5DFE5A713C289BAF3ADBE9809C90131F5"
      fetch_blob "iwlwifi-Qu-c0-jf-b0-68.ucode"  "08ECD3782784DEB0C2D397D169B444ADC93257F984B4C0133A9058CDA53570BD"
      MATCHED=1
      ;;
    2723)
      fetch_blob "iwlwifi-cc-a0-68.ucode"        "4847C55420863D20D111B6A72F1FE2CF9ECD143081C57353020099BE6E2AF40C"
      MATCHED=1
      ;;
    2725)
      fetch_blob "iwlwifi-ty-a0-gf-a0-68.ucode"  "6CBC5C1D375E901C7CF57B2151CDB661B39157112884BB7D12DED69C210375EB"
      fetch_blob "iwlwifi-ty-a0-gf-a0.pnvm"      "D3CB727B4A912007E5E6D3E77827A029EF21BF3CB5010D2AAEF1220BFF4EF772"
      MATCHED=1
      ;;
    7AF0|7A70|51F0|51F1|54F0|7F70)
      fetch_blob "iwlwifi-so-a0-gf-a0-68.ucode"  "08F78A57BD7052E07C2F597A0F22F5CD214EAF9F215912A467CDC2C1A1AE127D"
      fetch_blob "iwlwifi-so-a0-gf-a0.pnvm"      "AEDADB2C9E6EF9019902837D52C5CEB191603DB8EA0A34D522C164250D1E02E9"
      fetch_blob "iwlwifi-so-a0-gf4-a0-68.ucode" "665483F7F4D79235DC0C7CB281A32E49C7A7B8154B30E7891F45965698BA875C"
      fetch_blob "iwlwifi-so-a0-gf4-a0.pnvm"     "97C141B1201B538A30BB5E038FBD9AF6141118B3148D78DD6FEDF27287B0FD4E"
      fetch_blob "iwlwifi-so-a0-hr-b0-68.ucode"  "1550C08C54AE779AE3D3A6D5E99A4239AF2EF99C8404463A0869CD242A806BA0"
      fetch_blob "iwlwifi-so-a0-jf-b0-68.ucode"  "D152DDB16A12582216EFA70375764EABC506146422C27E08BF082F66A3E8CAB0"
      MATCHED=1
      ;;
  esac
done

if [ "$MATCHED" -eq 0 ]; then
  echo "No known Intel API-68 Wi-Fi ID detected locally. Downloading AX201 default..."
  fetch_blob "iwlwifi-QuZ-a0-hr-b0-68.ucode" "B2ECFFD017E337712A37D7B54AB73C1296DD9752DF58ED3258AA9B4ED79CEC31"
fi
