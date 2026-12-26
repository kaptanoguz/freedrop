#!/usr/bin/env python3
"""Minimal BlueZ LEAdvertisement1 helper for Apple AirDrop BLE wake beacons."""
import signal
import sys
import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

APPLE_COMPANY_ID = 0x004C
AD_PATH = "/org/freedrop/advertisement0"
BLUEZ_SERVICE = "org.bluez"
AD_MANAGER_IFACE = "org.bluez.LEAdvertisingManager1"
AD_IFACE = "org.bluez.LEAdvertisement1"
PROP_IFACE = "org.freedesktop.DBus.Properties"


class AirDropAdvertisement(dbus.service.Object):
    def __init__(self, bus, path, ad_type, payload_bytes):
        self.path = path
        self.ad_type = ad_type
        self.payload = dbus.Array([dbus.Byte(b) for b in payload_bytes], signature="y")
        super().__init__(bus, path)

    def get_properties(self):
        return {
            AD_IFACE: {
                "Type": self.ad_type,
                "ManufacturerData": dbus.Dictionary(
                    {dbus.UInt16(APPLE_COMPANY_ID): self.payload},
                    signature="qv",
                ),
            }
        }

    @dbus.service.method(PROP_IFACE, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        if interface != AD_IFACE:
            raise dbus.exceptions.DBusException(
                "org.freedesktop.DBus.Error.InvalidArgs",
                f"Unknown interface {interface}",
            )
        return self.get_properties()[AD_IFACE]

    @dbus.service.method(AD_IFACE, in_signature="", out_signature="")
    def Release(self):
        pass


def main():
    if len(sys.argv) < 2:
        print("error: missing hex payload", flush=True)
        return 2
    try:
        payload = bytes.fromhex(sys.argv[1].strip())
    except ValueError as exc:
        print(f"error: invalid hex payload: {exc}", flush=True)
        return 2
    if not payload:
        print("error: empty payload", flush=True)
        return 2

    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SystemBus()
    ad_mgr = dbus.Interface(bus.get_object(BLUEZ_SERVICE, "/org/bluez/hci0"), AD_MANAGER_IFACE)
    loop = GLib.MainLoop()
    state = {"adv": None, "rc": 0, "idx": 0, "types": ["broadcast", "peripheral"]}

    def cleanup_and_quit(rc=0):
        state["rc"] = rc
        adv = state["adv"]
        if adv is not None:
            try:
                ad_mgr.UnregisterAdvertisement(adv.path)
            except Exception:
                pass
            try:
                adv.remove_from_connection()
            except Exception:
                pass
            state["adv"] = None
        loop.quit()
        return False

    def try_register():
        if state["idx"] >= len(state["types"]):
            print("error: all advertisement types failed", flush=True)
            cleanup_and_quit(1)
            return
        ad_type = state["types"][state["idx"]]
        state["idx"] += 1
        adv = AirDropAdvertisement(bus, AD_PATH, ad_type, payload)
        state["adv"] = adv

        def on_ok():
            print("advertising", flush=True)

        def on_err(err):
            try:
                adv.remove_from_connection()
            except Exception:
                pass
            state["adv"] = None
            if state["idx"] < len(state["types"]):
                GLib.idle_add(lambda: (try_register(), False)[1])
            else:
                print(f"error: {err}", flush=True)
                cleanup_and_quit(1)

        ad_mgr.RegisterAdvertisement(
            adv.path, {}, reply_handler=on_ok, error_handler=on_err
        )

    signal.signal(signal.SIGTERM, lambda *_: GLib.idle_add(cleanup_and_quit, 0))
    signal.signal(signal.SIGINT, lambda *_: GLib.idle_add(cleanup_and_quit, 0))
    try:
        GLib.io_add_watch(0, GLib.IO_HUP | GLib.IO_ERR, lambda *_: cleanup_and_quit(0))
    except Exception:
        pass

    GLib.idle_add(lambda: (try_register(), False)[1])
    loop.run()
    return state["rc"]


if __name__ == "__main__":
    raise SystemExit(main())
