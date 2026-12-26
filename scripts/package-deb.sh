#!/usr/bin/env bash
set -euo pipefail

VER="${1:-0.1.0}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIST="$ROOT/dist"
PKG="$ROOT/build/deb"
OUT="$DIST/freedrop_${VER}_amd64.deb"

for bin in freedrop-radio freedrop-awdld freedrop-airdrop; do
  if [ ! -f "$DIST/$bin" ]; then
    echo "Missing $DIST/$bin; run ./scripts/build.sh first."
    exit 1
  fi
done

rm -rf "$PKG"
mkdir -p \
  "$PKG/DEBIAN" \
  "$PKG/usr/local/lib/freedrop/firmware" \
  "$PKG/usr/local/share/freedrop" \
  "$PKG/usr/local/bin" \
  "$PKG/usr/share/applications" \
  "$PKG/etc/NetworkManager/conf.d" \
  "$PKG/etc/systemd/system"

install -m 755 "$DIST/freedrop-radio" "$PKG/usr/local/lib/freedrop/freedrop-radio"
install -m 755 "$DIST/freedrop-awdld" "$PKG/usr/local/lib/freedrop/freedrop-awdld"
install -m 755 "$DIST/freedrop-airdrop" "$PKG/usr/local/lib/freedrop/freedrop-airdrop"
install -m 755 "$ROOT/airdrop/ble-wake.py" "$PKG/usr/local/lib/freedrop/ble-wake.py"
install -m 755 "$ROOT/daemon/freedropd.py" "$PKG/usr/local/lib/freedrop/freedropd.py"
install -m 755 "$ROOT/scripts/fetch-firmware.sh" "$PKG/usr/local/lib/freedrop/fetch-firmware.sh"
install -m 755 "$ROOT/scripts/check-card.sh" "$PKG/usr/local/lib/freedrop/check-card.sh"

install -m 755 "$ROOT/ui/freedrop_app.py" "$PKG/usr/local/share/freedrop/freedrop_app.py"
install -m 755 "$ROOT/ui/freedrop_tray.py" "$PKG/usr/local/share/freedrop/freedrop_tray.py"
install -m 644 "$ROOT/ui/style.css" "$PKG/usr/local/share/freedrop/style.css"
install -m 644 "$ROOT/assets/freedrop-logo.png" "$PKG/usr/local/share/freedrop/freedrop-logo.png"
install -m 644 "$ROOT/assets/icons/freedrop-tray.png" "$PKG/usr/local/share/freedrop/freedrop-tray.png"
install -m 644 "$ROOT/assets/icons/freedrop-tray-active.png" "$PKG/usr/local/share/freedrop/freedrop-tray-active.png"

cat > "$PKG/usr/local/bin/freedrop" <<'EOF'
#!/usr/bin/env bash
exec python3 /usr/local/share/freedrop/freedrop_app.py "$@"
EOF
chmod 755 "$PKG/usr/local/bin/freedrop"

install -m 644 "$ROOT/ui/freedrop.desktop" "$PKG/usr/share/applications/freedrop.desktop"
for sz in 256 128 64 48 32; do
  mkdir -p "$PKG/usr/share/icons/hicolor/${sz}x${sz}/apps"
  install -m 644 "$ROOT/assets/icons/$sz/freedrop.png" "$PKG/usr/share/icons/hicolor/${sz}x${sz}/apps/freedrop.png"
done

install -m 644 "$ROOT/daemon/99-freedrop-nm.conf" "$PKG/etc/NetworkManager/conf.d/99-freedrop.conf"
install -m 644 "$ROOT/daemon/freedropd.service" "$PKG/etc/systemd/system/freedropd.service"

cat > "$PKG/DEBIAN/control" <<EOF
Package: freedrop
Version: ${VER}
Section: net
Priority: optional
Architecture: amd64
Maintainer: Oguz <kaptanoguz@gmail.com>
Homepage: https://github.com/kaptanoguz/freedrop
Depends: python3, python3-gi, python3-dbus, gir1.2-gtk-4.0, gir1.2-adw-1, gir1.2-ayatanaappindicator3-0.1, gir1.2-notify-0.7, libev4t64 | libev4, libssl3t64 | libssl3, dhcpcd-base | dhcpcd5, network-manager, bluez, curl
Description: Native Apple AirDrop for Linux without dropping Wi-Fi
 FreeDrop runs native two-way AirDrop on built-in Intel Wi-Fi cards via
 vfio-pci while keeping your regular Wi-Fi connection online.
EOF

cat > "$PKG/DEBIAN/postinst" <<'EOF'
#!/usr/bin/env bash
set -e
DESKTOP_USER="${SUDO_USER:-$(logname 2>/dev/null || echo root)}"
DESKTOP_HOME="$(eval echo "~$DESKTOP_USER")"

getent group freedrop >/dev/null || groupadd -r freedrop
if [ "$DESKTOP_USER" != "root" ]; then
  usermod -aG freedrop "$DESKTOP_USER" || true
fi

mkdir -p /etc/freedrop /var/lib/freedrop/keys /usr/local/lib/freedrop/firmware /run/freedrop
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
gtk-update-icon-cache -f /usr/share/icons/hicolor 2>/dev/null || true
nmcli general reload conf 2>/dev/null || true
systemctl daemon-reload 2>/dev/null || true
systemctl enable --now freedropd.service 2>/dev/null || true
EOF
chmod 755 "$PKG/DEBIAN/postinst"

cat > "$PKG/DEBIAN/prerm" <<'EOF'
#!/usr/bin/env bash
set -e
if [ "$1" = "remove" ] || [ "$1" = "purge" ]; then
  systemctl disable --now freedropd.service 2>/dev/null || true
fi
EOF
chmod 755 "$PKG/DEBIAN/prerm"

cat > "$PKG/DEBIAN/postrm" <<'EOF'
#!/usr/bin/env bash
set -e
if [ "$1" = "remove" ] || [ "$1" = "purge" ]; then
  systemctl daemon-reload 2>/dev/null || true
  nmcli general reload conf 2>/dev/null || true
  gtk-update-icon-cache -f /usr/share/icons/hicolor 2>/dev/null || true
fi
EOF
chmod 755 "$PKG/DEBIAN/postrm"

dpkg-deb --build --root-owner-group "$PKG" "$OUT"
echo "Built: $OUT"
ls -lh "$OUT"
