#!/usr/bin/env bash
# Standalone hardware compatibility checker for FreeDrop (safe, read-only).
set -euo pipefail

echo "=== FreeDrop Hardware Compatibility Check ==="
echo "Kernel: $(uname -r)"

if modinfo vfio-pci >/dev/null 2>&1; then
  echo "vfio-pci module: available"
else
  echo "vfio-pci module: MISSING (required)"
fi

if python3 -c "import dbus; b=dbus.SystemBus(); p=dbus.Interface(b.get_object('org.bluez','/org/bluez/hci0'),'org.freedesktop.DBus.Properties'); print(int(p.Get('org.bluez.LEAdvertisingManager1','SupportedInstances')))" >/dev/null 2>&1; then
  INST="$(python3 -c "import dbus; b=dbus.SystemBus(); p=dbus.Interface(b.get_object('org.bluez','/org/bluez/hci0'),'org.freedesktop.DBus.Properties'); print(int(p.Get('org.bluez.LEAdvertisingManager1','SupportedInstances')))")"
  echo "BlueZ BLE Wake: available (SupportedInstances=$INST)"
else
  echo "BlueZ BLE Wake: unavailable (AirDrop still works while iPhone Share Sheet is open)"
fi

echo ""
FOUND=0
for dev in /sys/bus/pci/devices/*; do
  [ -r "$dev/class" ] || continue
  cls="$(cat "$dev/class" 2>/dev/null || true)"
  [[ "$cls" == 0x0280* ]] || continue
  FOUND=1
  bdf="$(basename "$dev")"
  ven="$(cat "$dev/vendor" | sed 's/^0x//' | tr '[:lower:]' '[:upper:]')"
  did="$(cat "$dev/device" | sed 's/^0x//' | tr '[:lower:]' '[:upper:]')"
  sub="$(cat "$dev/subsystem_device" | sed 's/^0x//' | tr '[:lower:]' '[:upper:]')"
  drv="$(basename "$(readlink -f "$dev/driver" 2>/dev/null || echo none)")"

  grp="none"
  isolated="NO"
  if [ -L "$dev/iommu_group" ]; then
    gpath="$(readlink -f "$dev/iommu_group")"
    grp="$(basename "$gpath")"
    cnt="$(ls -1 "$gpath/devices" 2>/dev/null | wc -l)"
    [ "$cnt" -eq 1 ] && isolated="YES" || isolated="NO (shared with $cnt devices)"
  fi

  verdict="Unsupported"
  if [ "$ven" = "8086" ]; then
    case "$did" in
      A0F0|43F0) verdict="Supported (VERIFIED on Linux - Intel AX201 QuZ)" ;;
      02F0|06F0|34F0|3DF0|4DF0) verdict="Supported (Built-in - Intel AX201/9560 Qu)" ;;
      2723) verdict="Supported (Built-in - Intel AX200)" ;;
      2725) verdict="Supported (Built-in - Intel AX210)" ;;
      7AF0|7A70|51F0|51F1|54F0|7F70) verdict="Supported (Built-in - Intel AX211/AX411 So)" ;;
      7740) verdict="Supported (Built-in Experimental - Intel AX203/BE201 Bz)" ;;
      7E40) verdict="Supported (Built-in Experimental - Intel AX211 Ma)" ;;
      272B|A840) verdict="Supported (Built-in Experimental - Intel BE200/BE201)" ;;
      9DF0) verdict="Unsupported (Intel 9560 legacy FH DMA)" ;;
      *) verdict="Unknown Intel Wi-Fi ID (may be unsupported)" ;;
    esac
  elif [ "$ven" = "14C3" ]; then
    case "$did" in
      7902|7922|0616|7920|7961|0608|7925|0717|7927)
        verdict="Planned for FreeDrop (currently consider https://github.com/t4t5/owly)" ;;
    esac
  elif [ "$ven" = "10EC" ]; then
    case "$did" in
      B851|8852|B852|C852|8922)
        verdict="Planned for FreeDrop (currently consider https://github.com/t4t5/owly)" ;;
    esac
  fi

  echo "PCI Device: $bdf  [$ven:$did subsys:$sub]"
  echo "  Driver:   $drv"
  echo "  IOMMU:    group=$grp  isolated=$isolated"
  echo "  Status:   $verdict"
done

if [ "$FOUND" -eq 0 ]; then
  echo "No PCIe Wi-Fi controller (class 0280) detected."
fi
