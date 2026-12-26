#!/usr/bin/env python3
"""Lightweight Cinnamon/XApp system tray indicator for FreeDrop (GTK3 + Ayatana)."""
from __future__ import annotations

import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys

import gi

gi.require_version("Gtk", "3.0")
gi.require_version("AyatanaAppIndicator3", "0.1")
from gi.repository import AyatanaAppIndicator3, GLib, Gtk  # noqa: E402

CTRL_SOCK = "/run/freedrop/control.sock"
SHARED_DIR = Path(__file__).resolve().parent


class FreeDropTray:
    def __init__(self, parent_pid: int | None):
        self.parent_pid = parent_pid
        self.state = "off"
        self.folder = str(Path.home() / "Downloads" / "FreeDrop")
        self.sock: socket.socket | None = None
        self.watch_id = 0
        self.buf = b""

        icon_idle = str(SHARED_DIR / "freedrop-tray.png")
        self.icon_active = str(SHARED_DIR / "freedrop-tray-active.png")
        self.icon_idle = icon_idle

        self.ind = AyatanaAppIndicator3.Indicator.new(
            "freedrop",
            icon_idle,
            AyatanaAppIndicator3.IndicatorCategory.COMMUNICATIONS,
        )
        self.ind.set_status(AyatanaAppIndicator3.IndicatorStatus.ACTIVE)
        self.ind.set_title("FreeDrop")

        menu = Gtk.Menu()
        open_item = Gtk.MenuItem(label="Open FreeDrop")
        open_item.connect("activate", lambda *_: self._launch_app([]))
        menu.append(open_item)

        self.toggle_item = Gtk.MenuItem(label="Turn FreeDrop On")
        self.toggle_item.connect("activate", self._on_toggle)
        menu.append(self.toggle_item)

        dl_item = Gtk.MenuItem(label="Open Downloads Folder")
        dl_item.connect("activate", self._open_folder)
        menu.append(dl_item)

        menu.append(Gtk.SeparatorMenuItem())

        quit_item = Gtk.MenuItem(label="Quit FreeDrop")
        quit_item.connect("activate", self._on_quit)
        menu.append(quit_item)

        menu.show_all()
        self.ind.set_menu(menu)

        GLib.idle_add(self._connect)
        if self.parent_pid:
            GLib.timeout_add_seconds(3, self._check_parent)

    def _check_parent(self) -> bool:
        if self.parent_pid:
            try:
                os.kill(self.parent_pid, 0)
            except OSError:
                Gtk.main_quit()
                return False
        return True

    def _launch_app(self, extra: list[str]) -> None:
        app_py = SHARED_DIR / "freedrop_app.py"
        subprocess.Popen([sys.executable, str(app_py), *extra],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def _open_folder(self, *_args) -> None:
        Path(self.folder).mkdir(parents=True, exist_ok=True)
        subprocess.Popen(["xdg-open", self.folder],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def _on_toggle(self, *_args) -> None:
        cmd = "stop" if self.state in ("active", "starting") else "start"
        if self.sock:
            try:
                self.sock.sendall((json.dumps({"cmd": cmd}) + "\n").encode("utf-8"))
            except OSError:
                pass

    def _on_quit(self, *_args) -> None:
        self._launch_app(["--quit"])
        Gtk.main_quit()

    def _connect(self) -> bool:
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.setblocking(False)
            s.connect(CTRL_SOCK)
            self.sock = s
            self.watch_id = GLib.io_add_watch(
                s.fileno(),
                GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR,
                self._on_io,
            )
        except OSError:
            GLib.timeout_add_seconds(3, self._connect)
        return False

    def _on_io(self, _fd: int, cond: int) -> bool:
        if cond & (GLib.IO_HUP | GLib.IO_ERR):
            self._disconnect()
            return False
        if not self.sock:
            return False
        try:
            chunk = self.sock.recv(16384)
        except BlockingIOError:
            return True
        except OSError:
            self._disconnect()
            return False
        if not chunk:
            self._disconnect()
            return False
        self.buf += chunk
        while b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            try:
                ev = json.loads(line.decode("utf-8", errors="replace"))
            except json.JSONDecodeError:
                continue
            if ev.get("event") == "status":
                self.state = ev.get("state", "off")
                cfg = ev.get("config") or {}
                if cfg.get("folder"):
                    self.folder = cfg["folder"]
                if self.state == "active":
                    self.ind.set_icon_full(self.icon_active, "FreeDrop On")
                    self.toggle_item.set_label("Turn FreeDrop Off")
                else:
                    self.ind.set_icon_full(self.icon_idle, "FreeDrop Off")
                    self.toggle_item.set_label("Turn FreeDrop On")
        return True

    def _disconnect(self) -> None:
        if self.watch_id:
            GLib.source_remove(self.watch_id)
            self.watch_id = 0
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None
        self.buf = b""
        GLib.timeout_add_seconds(3, self._connect)


def main() -> int:
    parent_pid = int(sys.argv[1]) if len(sys.argv) > 1 and sys.argv[1].isdigit() else None
    signal.signal(signal.SIGTERM, lambda *_: Gtk.main_quit())
    signal.signal(signal.SIGINT, lambda *_: Gtk.main_quit())
    FreeDropTray(parent_pid)
    Gtk.main()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
