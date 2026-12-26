#!/usr/bin/env bash
set -euo pipefail

VER="${1:-0.1.0}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIST="$ROOT/dist"
APPDIR="$ROOT/build/AppDir"
TOOLS="$ROOT/build/tools"
TOOL="$TOOLS/appimagetool"
OUT="$DIST/FreeDrop-${VER}-x86_64.AppImage"

for bin in freedrop-radio freedrop-awdld freedrop-airdrop; do
  if [ ! -f "$DIST/$bin" ]; then
    echo "Missing $DIST/$bin; run ./scripts/build.sh first."
    exit 1
  fi
done

mkdir -p "$TOOLS"
if [ ! -x "$TOOL" ]; then
  echo "Downloading appimagetool..."
  curl -sSL -o "$TOOL" "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage"
  chmod +x "$TOOL"
fi

rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/share/freedrop" "$APPDIR/usr/lib/freedrop"

install -m 755 "$DIST/freedrop-radio" "$APPDIR/usr/lib/freedrop/freedrop-radio"
install -m 755 "$DIST/freedrop-awdld" "$APPDIR/usr/lib/freedrop/freedrop-awdld"
install -m 755 "$DIST/freedrop-airdrop" "$APPDIR/usr/lib/freedrop/freedrop-airdrop"
install -m 755 "$ROOT/airdrop/ble-wake.py" "$APPDIR/usr/lib/freedrop/ble-wake.py"
install -m 755 "$ROOT/daemon/freedropd.py" "$APPDIR/usr/lib/freedrop/freedropd.py"
install -m 755 "$ROOT/scripts/fetch-firmware.sh" "$APPDIR/usr/lib/freedrop/fetch-firmware.sh"
install -m 755 "$ROOT/scripts/check-card.sh" "$APPDIR/usr/lib/freedrop/check-card.sh"
install -m 644 "$ROOT/daemon/freedropd.service" "$APPDIR/usr/lib/freedrop/freedropd.service"
install -m 644 "$ROOT/daemon/99-freedrop-nm.conf" "$APPDIR/usr/lib/freedrop/99-freedrop-nm.conf"

cat > "$APPDIR/usr/lib/freedrop/install-service.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root: sudo $0 [desktop_user]"
  exit 1
fi
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DESKTOP_USER="${1:-${SUDO_USER:-$(logname 2>/dev/null || echo root)}}"
DESKTOP_HOME="$(eval echo "~$DESKTOP_USER")"

getent group freedrop >/dev/null || groupadd -r freedrop
if [ "$DESKTOP_USER" != "root" ]; then
  usermod -aG freedrop "$DESKTOP_USER" || true
fi

mkdir -p /usr/local/lib/freedrop/firmware /etc/freedrop /var/lib/freedrop/keys /run/freedrop
install -m 755 "$SRC/freedrop-radio" /usr/local/lib/freedrop/freedrop-radio
install -m 755 "$SRC/freedrop-awdld" /usr/local/lib/freedrop/freedrop-awdld
install -m 755 "$SRC/freedrop-airdrop" /usr/local/lib/freedrop/freedrop-airdrop
install -m 755 "$SRC/ble-wake.py" /usr/local/lib/freedrop/ble-wake.py
install -m 755 "$SRC/freedropd.py" /usr/local/lib/freedrop/freedropd.py
install -m 755 "$SRC/fetch-firmware.sh" /usr/local/lib/freedrop/fetch-firmware.sh
install -m 755 "$SRC/check-card.sh" /usr/local/lib/freedrop/check-card.sh
install -m 644 "$SRC/99-freedrop-nm.conf" /etc/NetworkManager/conf.d/99-freedrop.conf
install -m 644 "$SRC/freedropd.service" /etc/systemd/system/freedropd.service

if [ ! -f /etc/freedrop/config.json ]; then
  HOST="$(hostname -s 2>/dev/null || echo linux)"
  mkdir -p "$DESKTOP_HOME/Downloads/FreeDrop"
  chown "$DESKTOP_USER:$DESKTOP_USER" "$DESKTOP_HOME/Downloads/FreeDrop" 2>/dev/null || true
  cat > /etc/freedrop/config.json <<CFG
{
  "name": "$HOST",
  "folder": "$DESKTOP_HOME/Downloads/FreeDrop",
  "ask": true,
  "channel": 44,
  "width": 80,
  "user": "$DESKTOP_USER",
  "pci_bdf": "auto",
  "fixed_mac": "02:4e:44:aa:bb:01"
}
CFG
  chmod 644 /etc/freedrop/config.json
fi

/usr/local/lib/freedrop/fetch-firmware.sh /usr/local/lib/freedrop/firmware || true
nmcli general reload conf 2>/dev/null || true
systemctl daemon-reload
systemctl enable --now freedropd.service
EOF
chmod 755 "$APPDIR/usr/lib/freedrop/install-service.sh"

install -m 755 "$ROOT/ui/freedrop_app.py" "$APPDIR/usr/share/freedrop/freedrop_app.py"
install -m 755 "$ROOT/ui/freedrop_tray.py" "$APPDIR/usr/share/freedrop/freedrop_tray.py"
install -m 644 "$ROOT/ui/style.css" "$APPDIR/usr/share/freedrop/style.css"
install -m 644 "$ROOT/assets/freedrop-logo.png" "$APPDIR/usr/share/freedrop/freedrop-logo.png"
install -m 644 "$ROOT/assets/icons/freedrop-tray.png" "$APPDIR/usr/share/freedrop/freedrop-tray.png"
install -m 644 "$ROOT/assets/icons/freedrop-tray-active.png" "$APPDIR/usr/share/freedrop/freedrop-tray-active.png"

install -m 644 "$ROOT/assets/icons/256/freedrop.png" "$APPDIR/freedrop.png"
ln -sf freedrop.png "$APPDIR/.DirIcon"
cat > "$APPDIR/freedrop.desktop" <<'EOF'
[Desktop Entry]
Name=FreeDrop
Comment=Native AirDrop for Linux without dropping Wi-Fi
Exec=AppRun
Icon=freedrop
Terminal=false
Type=Application
Categories=Network;FileTransfer;Utility;
StartupWMClass=io.github.kaptanoguz.FreeDrop
EOF

cat > "$APPDIR/AppRun" <<'EOF'
#!/usr/bin/env bash
APPDIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export APPDIR
if [ "${1:-}" = "--install-service" ]; then
  exec pkexec "$APPDIR/usr/lib/freedrop/install-service.sh" "${USER:-}"
elif [ "${1:-}" = "--check-card" ]; then
  exec "$APPDIR/usr/lib/freedrop/check-card.sh"
fi
exec python3 "$APPDIR/usr/share/freedrop/freedrop_app.py" "$@"
EOF
chmod 755 "$APPDIR/AppRun"

rm -f "$OUT"
ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 "$TOOL" "$APPDIR" "$OUT"
echo "Built: $OUT"
ls -lh "$OUT"
