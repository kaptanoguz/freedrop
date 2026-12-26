#!/usr/bin/env bash
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
  echo "Please run as root: sudo ./scripts/uninstall.sh"
  exit 1
fi

systemctl disable --now freedropd.service 2>/dev/null || true
rm -f /etc/systemd/system/freedropd.service
systemctl daemon-reload
rm -f /etc/NetworkManager/conf.d/99-freedrop.conf
nmcli general reload conf 2>/dev/null || true
rm -f /usr/local/bin/freedrop /usr/share/applications/freedrop.desktop
rm -rf /usr/local/lib/freedrop /usr/local/share/freedrop /run/freedrop
for sz in 256 128 64 48 32; do
  rm -f "/usr/share/icons/hicolor/${sz}x${sz}/apps/freedrop.png"
done
gtk-update-icon-cache -f /usr/share/icons/hicolor 2>/dev/null || true
echo "FreeDrop removed. Config kept at /etc/freedrop/config.json."
