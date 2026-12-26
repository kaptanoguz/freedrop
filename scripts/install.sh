#!/usr/bin/env bash
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
  echo "Please run as root: sudo ./scripts/install.sh"
  exit 1
fi

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DESKTOP_USER="${SUDO_USER:-$(logname 2>/dev/null || echo root)}"
DESKTOP_HOME="$(eval echo "~$DESKTOP_USER")"

if [ ! -f "$ROOT/dist/freedrop-radio" ] || [ ! -f "$ROOT/dist/freedrop-awdld" ] || [ ! -f "$ROOT/dist/freedrop-airdrop" ]; then
  echo "Built binaries missing in dist/; run ./scripts/build.sh first."
  exit 1
fi

echo "Installing FreeDrop for user '$DESKTOP_USER'..."

getent group freedrop >/dev/null || groupadd -r freedrop
if [ "$DESKTOP_USER" != "root" ]; then
  usermod -aG freedrop "$DESKTOP_USER" || true
fi

mkdir -p /usr/local/lib/freedrop/firmware /usr/local/share/freedrop /etc/freedrop /var/lib/freedrop/keys /run/freedrop
install -m 755 "$ROOT/dist/freedrop-radio" /usr/local/lib/freedrop/freedrop-radio
install -m 755 "$ROOT/dist/freedrop-awdld" /usr/local/lib/freedrop/freedrop-awdld
install -m 755 "$ROOT/dist/freedrop-airdrop" /usr/local/lib/freedrop/freedrop-airdrop
install -m 755 "$ROOT/airdrop/ble-wake.py" /usr/local/lib/freedrop/ble-wake.py
install -m 755 "$ROOT/daemon/freedropd.py" /usr/local/lib/freedrop/freedropd.py

if [ -d "$ROOT/firmware" ]; then
  cp -f "$ROOT/firmware/"*.ucode /usr/local/lib/freedrop/firmware/ 2>/dev/null || true
fi

install -m 755 "$ROOT/ui/freedrop_app.py" /usr/local/share/freedrop/freedrop_app.py
install -m 755 "$ROOT/ui/freedrop_tray.py" /usr/local/share/freedrop/freedrop_tray.py
install -m 644 "$ROOT/ui/style.css" /usr/local/share/freedrop/style.css
if [ -f "$ROOT/assets/freedrop-logo.png" ]; then
  install -m 644 "$ROOT/assets/freedrop-logo.png" /usr/local/share/freedrop/freedrop-logo.png
fi
if [ -f "$ROOT/assets/icons/freedrop-tray.png" ]; then
  install -m 644 "$ROOT/assets/icons/freedrop-tray.png" /usr/local/share/freedrop/freedrop-tray.png
  install -m 644 "$ROOT/assets/icons/freedrop-tray-active.png" /usr/local/share/freedrop/freedrop-tray-active.png
fi

# Launcher script
cat > /usr/local/bin/freedrop <<'EOF'
#!/usr/bin/env bash
exec python3 /usr/local/share/freedrop/freedrop_app.py "$@"
EOF
chmod 755 /usr/local/bin/freedrop

# Icons & desktop entry
for sz in 256 128 64 48 32; do
  if [ -f "$ROOT/assets/icons/$sz/freedrop.png" ]; then
    mkdir -p "/usr/share/icons/hicolor/${sz}x${sz}/apps"
    install -m 644 "$ROOT/assets/icons/$sz/freedrop.png" "/usr/share/icons/hicolor/${sz}x${sz}/apps/freedrop.png"
  fi
done
gtk-update-icon-cache -f /usr/share/icons/hicolor 2>/dev/null || true
install -m 644 "$ROOT/ui/freedrop.desktop" /usr/share/applications/freedrop.desktop

# NetworkManager unmanaged rule for freedrop0 & awdl0
install -m 644 "$ROOT/daemon/99-freedrop-nm.conf" /etc/NetworkManager/conf.d/99-freedrop.conf
nmcli general reload conf 2>/dev/null || true

# Default config (only if missing)
if [ ! -f /etc/freedrop/config.json ]; then
  HOST="$(hostname -s 2>/dev/null || echo linux)"
  mkdir -p "$DESKTOP_HOME/Downloads/FreeDrop"
  chown "$DESKTOP_USER:$DESKTOP_USER" "$DESKTOP_HOME/Downloads/FreeDrop" 2>/dev/null || true
  cat > /etc/freedrop/config.json <<EOF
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
EOF
  chmod 644 /etc/freedrop/config.json
fi

# Systemd service
install -m 644 "$ROOT/daemon/freedropd.service" /etc/systemd/system/freedropd.service
systemctl daemon-reload
systemctl enable --now freedropd.service

echo "FreeDrop installed! Launch it from the app menu or run: freedrop"
