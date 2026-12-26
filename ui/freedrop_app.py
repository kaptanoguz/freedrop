#!/usr/bin/env python3
"""FreeDrop — native GTK4 + Libadwaita AirDrop client for Linux."""
from __future__ import annotations

import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import time
from typing import Any

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
gi.require_version("Notify", "0.7")
from gi.repository import Adw, Gdk, Gio, GLib, Gtk, Notify, Pango  # noqa: E402

APP_ID = "io.github.kaptanoguz.FreeDrop"
CTRL_SOCK = "/run/freedrop/control.sock"
SHARED_DIR = Path(__file__).resolve().parent


def fmt_bytes(n: int | float) -> str:
    val = float(n)
    for unit in ("B", "KB", "MB", "GB"):
        if val < 1024 or unit == "GB":
            return f"{val:.0f} {unit}" if unit == "B" else f"{val:.1f} {unit}"
        val /= 1024
    return f"{val:.1f} GB"


def rel_time(ts: int) -> str:
    diff = max(0, int(time.time()) - ts)
    if diff < 60:
        return "Just now"
    if diff < 3600:
        return f"{diff // 60}m ago"
    if diff < 86400:
        return f"{diff // 3600}h ago"
    return f"{diff // 86400}d ago"


class DaemonClient:
    """Non-blocking Unix socket JSON-Lines client connected to freedropd."""

    def __init__(self, on_event):
        self.on_event = on_event
        self.sock: socket.socket | None = None
        self.buf = b""
        self.watch_id = 0
        self.reconnect_id = 0
        self.connected = False

    def connect(self) -> bool:
        self.close()
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.setblocking(False)
            s.connect(CTRL_SOCK)
            self.sock = s
            self.connected = True
            self.watch_id = GLib.io_add_watch(
                s.fileno(),
                GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR,
                self._on_io,
            )
            return False
        except OSError:
            self.connected = False
            self.on_event({"event": "daemon_offline"})
            if not self.reconnect_id:
                self.reconnect_id = GLib.timeout_add_seconds(2, self._try_reconnect)
            return False

    def _try_reconnect(self) -> bool:
        self.reconnect_id = 0
        if not self.connected:
            self.connect()
        return False

    def _on_io(self, _fd: int, cond: int) -> bool:
        if cond & (GLib.IO_HUP | GLib.IO_ERR):
            self._handle_disconnect()
            return False
        if not self.sock:
            return False
        try:
            chunk = self.sock.recv(65536)
        except BlockingIOError:
            return True
        except OSError:
            self._handle_disconnect()
            return False
        if not chunk:
            self._handle_disconnect()
            return False
        self.buf += chunk
        while b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            line = line.strip()
            if not line:
                continue
            try:
                msg = json.loads(line.decode("utf-8", errors="replace"))
            except json.JSONDecodeError:
                continue
            if isinstance(msg, dict):
                self.on_event(msg)
        return True

    def _handle_disconnect(self) -> None:
        self.close()
        self.on_event({"event": "daemon_offline"})
        if not self.reconnect_id:
            self.reconnect_id = GLib.timeout_add_seconds(2, self._try_reconnect)

    def send(self, payload: dict[str, Any]) -> bool:
        if not self.sock or not self.connected:
            return False
        try:
            data = (json.dumps(payload) + "\n").encode("utf-8")
            self.sock.sendall(data)
            return True
        except OSError:
            self._handle_disconnect()
            return False

    def close(self) -> None:
        if self.watch_id:
            GLib.source_remove(self.watch_id)
            self.watch_id = 0
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None
        self.connected = False
        self.buf = b""


class SettingsDialog(Adw.Dialog):
    def __init__(self, parent: FreeDropWindow, cfg: dict[str, Any], on_save):
        super().__init__()
        self.set_title("Settings")
        self.set_content_width(380)
        self.set_content_height(410)
        self.cfg = dict(cfg)
        self.on_save = on_save
        self.parent_win = parent

        toolbar_view = Adw.ToolbarView()
        header = Adw.HeaderBar()
        save_btn = Gtk.Button(label="Save")
        save_btn.add_css_class("suggested-action")
        save_btn.connect("clicked", self._save)
        header.pack_end(save_btn)
        toolbar_view.add_top_bar(header)

        page = Adw.PreferencesPage()

        gen_group = Adw.PreferencesGroup(title="General")
        self.name_row = Adw.EntryRow(title="Device Name")
        self.name_row.set_text(str(self.cfg.get("name", "linux")))
        gen_group.add(self.name_row)

        self.folder_row = Adw.ActionRow(title="Save Folder")
        self.folder_row.set_subtitle(str(self.cfg.get("folder", "")))
        self.folder_row.set_subtitle_lines(1)
        pick_btn = Gtk.Button(label="Choose…", valign=Gtk.Align.CENTER)
        pick_btn.connect("clicked", self._pick_folder)
        self.folder_row.add_suffix(pick_btn)
        gen_group.add(self.folder_row)

        self.ask_row = Adw.SwitchRow(
            title="Ask Before Accepting",
            subtitle="Show confirmation before saving incoming files",
        )
        self.ask_row.set_active(bool(self.cfg.get("ask", True)))
        gen_group.add(self.ask_row)
        page.add(gen_group)

        radio_group = Adw.PreferencesGroup(
            title="Speed Band",
            description="Takes effect next time FreeDrop is turned on.",
        )
        self.band_row = Adw.ComboRow(title="Wireless Mode")
        model = Gtk.StringList.new([
            "5 GHz · Fast (80 MHz)",
            "2.4 GHz · Compatible (20 MHz)",
        ])
        self.band_row.set_model(model)
        self.band_row.set_selected(0 if int(self.cfg.get("channel", 44)) > 14 else 1)
        radio_group.add(self.band_row)
        page.add(radio_group)

        toolbar_view.set_content(page)
        self.set_child(toolbar_view)

    def _pick_folder(self, _btn: Gtk.Button) -> None:
        dlg = Gtk.FileDialog(title="Select Save Folder")
        cur = Path(self.cfg.get("folder", str(Path.home() / "Downloads")))
        if cur.exists():
            dlg.set_initial_folder(Gio.File.new_for_path(str(cur)))

        def done(dialog, res):
            try:
                f = dialog.select_folder_finish(res)
                if f and f.get_path():
                    self.cfg["folder"] = f.get_path()
                    self.folder_row.set_subtitle(self.cfg["folder"])
            except GLib.Error:
                pass

        dlg.select_folder(self.parent_win, None, done)

    def _save(self, _btn: Gtk.Button) -> None:
        name = self.name_row.get_text().strip() or "linux"
        fast = self.band_row.get_selected() == 0
        self.on_save({
            "name": name,
            "folder": self.cfg["folder"],
            "ask": self.ask_row.get_active(),
            "channel": 44 if fast else 6,
            "width": 80 if fast else 20,
        })
        self.close()


class FreeDropWindow(Adw.ApplicationWindow):
    def __init__(self, app: Adw.Application):
        super().__init__(application=app, title="FreeDrop")
        self.set_default_size(420, 560)
        self.set_size_request(360, 460)
        self.add_css_class("freedrop-window")

        self.app_ref = app
        self.client = DaemonClient(self._on_daemon_event)
        self.daemon_state = "off"
        self.cfg: dict[str, Any] = {
            "name": socket.gethostname().split(".")[0],
            "folder": str(Path.home() / "Downloads" / "FreeDrop"),
            "ask": True,
            "channel": 44,
            "width": 80,
        }
        self.peers: dict[str, dict[str, Any]] = {}
        self.recent: list[dict[str, Any]] = []
        self.incoming_id: str | None = None
        self.incoming_total = 0
        self.outgoing_rows: dict[str, dict[str, Any]] = {}
        self.ignore_switch = False
        self.allow_close_hide = True

        self._build_ui()
        self._install_window_drop()
        self.connect("close-request", self._on_close_request)
        GLib.idle_add(self.client.connect)

    def _build_ui(self) -> None:
        root = Adw.ToolbarView()

        # Header Bar
        header = Adw.HeaderBar()
        header.add_css_class("freedrop-header")

        title_box = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        logo_path = SHARED_DIR / "freedrop-logo.png"
        if logo_path.exists():
            img = Gtk.Image.new_from_file(str(logo_path))
            img.set_pixel_size(22)
            title_box.append(img)
        title_lbl = Gtk.Label(label="FreeDrop")
        title_lbl.add_css_class("heading")
        title_box.append(title_lbl)
        header.set_title_widget(title_box)

        self.spinner = Gtk.Spinner()
        self.spinner.set_visible(False)
        header.pack_end(self.spinner)

        settings_btn = Gtk.Button(icon_name="emblem-system-symbolic", tooltip_text="Settings")
        settings_btn.connect("clicked", self._open_settings)
        header.pack_start(settings_btn)

        self.power_switch = Gtk.Switch(valign=Gtk.Align.CENTER, tooltip_text="Turn FreeDrop On or Off")
        self.power_switch.connect("state-set", self._on_switch_toggled)
        header.pack_end(self.power_switch)

        root.add_top_bar(header)

        # Scrollable main body
        scroll = Gtk.ScrolledWindow(hscrollbar_policy=Gtk.PolicyType.NEVER)
        body = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=16)
        body.set_margin_top(16)
        body.set_margin_bottom(20)
        body.set_margin_start(18)
        body.set_margin_end(18)

        # Quiet status strip
        strip = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        strip.add_css_class("status-strip")
        self.status_dot = Gtk.Box(valign=Gtk.Align.CENTER)
        self.status_dot.add_css_class("status-dot")
        strip.append(self.status_dot)

        self.status_label = Gtk.Label(label="Off", xalign=0, hexpand=True)
        self.status_label.set_ellipsize(Pango.EllipsizeMode.END)
        strip.append(self.status_label)

        self.wifi_pill = Gtk.Label(label="", valign=Gtk.Align.CENTER)
        self.wifi_pill.add_css_class("wifi-pill")
        self.wifi_pill.set_visible(False)
        strip.append(self.wifi_pill)

        self.install_svc_btn = Gtk.Button(label="Install Service", valign=Gtk.Align.CENTER)
        self.install_svc_btn.add_css_class("suggested-action")
        self.install_svc_btn.set_visible(False)
        self.install_svc_btn.connect("clicked", self._on_install_service)
        strip.append(self.install_svc_btn)
        body.append(strip)

        # Incoming transfer card (hidden until asked/receiving)
        self.incoming_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        self.incoming_card.add_css_class("incoming-card")
        self.incoming_card.set_visible(False)

        self.inc_title = Gtk.Label(xalign=0)
        self.inc_title.add_css_class("heading")
        self.incoming_card.append(self.inc_title)

        self.inc_sub = Gtk.Label(xalign=0)
        self.inc_sub.add_css_class("quiet-text")
        self.inc_sub.set_ellipsize(Pango.EllipsizeMode.MIDDLE)
        self.incoming_card.append(self.inc_sub)

        self.inc_progress = Gtk.ProgressBar()
        self.inc_progress.add_css_class("transfer-progress")
        self.inc_progress.set_visible(False)
        self.incoming_card.append(self.inc_progress)

        self.inc_btn_box = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8, halign=Gtk.Align.END)
        decline_btn = Gtk.Button(label="Decline")
        decline_btn.connect("clicked", lambda *_: self._answer_incoming(False))
        accept_btn = Gtk.Button(label="Accept")
        accept_btn.add_css_class("suggested-action")
        accept_btn.connect("clicked", lambda *_: self._answer_incoming(True))
        self.inc_btn_box.append(decline_btn)
        self.inc_btn_box.append(accept_btn)
        self.incoming_card.append(self.inc_btn_box)
        body.append(self.incoming_card)

        # Nearby Devices section
        dev_hdr = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL)
        dev_lbl = Gtk.Label(label="NEARBY DEVICES", xalign=0, hexpand=True)
        dev_lbl.add_css_class("section-label")
        dev_hdr.append(dev_lbl)
        refresh_btn = Gtk.Button(icon_name="view-refresh-symbolic", tooltip_text="Look for nearby devices")
        refresh_btn.add_css_class("flat")
        refresh_btn.connect("clicked", lambda *_: self.client.send({"cmd": "look", "on": True}))
        dev_hdr.append(refresh_btn)
        body.append(dev_hdr)

        self.drop_frame = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        self.empty_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6, halign=Gtk.Align.CENTER)
        self.empty_box.add_css_class("drop-hint")
        empty_icon = Gtk.Image.new_from_icon_name("network-wireless-symbolic")
        empty_icon.set_pixel_size(28)
        empty_icon.set_opacity(0.45)
        self.empty_box.append(empty_icon)
        self.empty_title = Gtk.Label(label="FreeDrop is off")
        self.empty_title.add_css_class("heading")
        self.empty_box.append(self.empty_title)
        self.empty_sub = Gtk.Label(label="Turn on the switch above to discover Apple devices.")
        self.empty_sub.add_css_class("quiet-text")
        self.empty_sub.set_justify(Gtk.Justification.CENTER)
        self.empty_sub.set_wrap(True)
        self.empty_box.append(self.empty_sub)
        self.drop_frame.append(self.empty_box)

        self.peers_list = Gtk.ListBox(selection_mode=Gtk.SelectionMode.NONE)
        self.peers_list.add_css_class("boxed-list")
        self.peers_list.set_visible(False)
        self.drop_frame.append(self.peers_list)
        body.append(self.drop_frame)

        # Outgoing active transfer strip
        self.out_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6)
        self.out_box.set_visible(False)
        body.append(self.out_box)

        # Recent Transfers section
        rec_hdr = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL)
        rec_lbl = Gtk.Label(label="RECENT", xalign=0, hexpand=True)
        rec_lbl.add_css_class("section-label")
        rec_hdr.append(rec_lbl)
        open_dir_btn = Gtk.Button(label="Open Folder")
        open_dir_btn.add_css_class("flat")
        open_dir_btn.connect("clicked", self._open_downloads)
        rec_hdr.append(open_dir_btn)
        body.append(rec_hdr)

        self.recent_list = Gtk.ListBox(selection_mode=Gtk.SelectionMode.NONE)
        self.recent_list.add_css_class("boxed-list")
        body.append(self.recent_list)

        self.recent_empty = Gtk.Label(label="No transfers yet.", xalign=0)
        self.recent_empty.add_css_class("quiet-text")
        body.append(self.recent_empty)

        scroll.set_child(body)
        root.set_content(scroll)
        self.set_content(root)

    def _install_window_drop(self) -> None:
        drop = Gtk.DropTarget.new(Gdk.FileList, Gdk.DragAction.COPY)
        drop.connect("enter", lambda *_: (self.empty_box.add_css_class("drop-active"), Gdk.DragAction.COPY)[1])
        drop.connect("leave", lambda *_: self.empty_box.remove_css_class("drop-active"))

        def on_drop(_target, value, _x, _y) -> bool:
            self.empty_box.remove_css_class("drop-active")
            paths = self._extract_paths(value)
            if not paths:
                return False
            if len(self.peers) == 1:
                pid = next(iter(self.peers))
                self._send_files(pid, paths)
                return True
            if len(self.peers) > 1:
                self._notify("FreeDrop", "Drop files directly onto a device to choose where to send.")
                return False
            self._notify("FreeDrop", "No nearby Apple devices found yet.")
            return False

        drop.connect("drop", on_drop)
        self.drop_frame.add_controller(drop)

    @staticmethod
    def _extract_paths(value: Any) -> list[str]:
        if isinstance(value, Gdk.FileList):
            return [f.get_path() for f in value.get_files() if f.get_path()]
        return []

    def _on_close_request(self, _win) -> bool:
        if self.allow_close_hide:
            self.set_visible(False)
            return True
        return False

    def _on_switch_toggled(self, _sw: Gtk.Switch, active: bool) -> bool:
        if self.ignore_switch:
            return False
        if not self.client.connected:
            self._set_switch_silent(False)
            return True
        if active:
            self.client.send({"cmd": "start"})
        else:
            self.client.send({"cmd": "stop"})
        return True

    def _set_switch_silent(self, on: bool) -> None:
        self.ignore_switch = True
        self.power_switch.set_active(on)
        self.power_switch.set_state(on)
        self.ignore_switch = False

    def _open_settings(self, _btn: Gtk.Button) -> None:
        dlg = SettingsDialog(self, self.cfg, lambda data: self.client.send({"cmd": "set", **data}))
        dlg.present(self)

    def _open_downloads(self, *_args) -> None:
        folder = self.cfg.get("folder", str(Path.home() / "Downloads" / "FreeDrop"))
        Path(folder).mkdir(parents=True, exist_ok=True)
        subprocess.Popen(["xdg-open", folder], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def _appimage_installer(self) -> Path | None:
        appdir = os.environ.get("APPDIR")
        if not appdir:
            return None
        p = Path(appdir) / "usr" / "lib" / "freedrop" / "install-service.sh"
        return p if p.exists() else None

    def _on_install_service(self, _btn: Gtk.Button) -> None:
        installer = self._appimage_installer()
        if not installer:
            return
        self.install_svc_btn.set_sensitive(False)
        self.status_label.set_text("Installing service…")
        try:
            subprocess.Popen(
                ["pkexec", str(installer), os.environ.get("USER", "")],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
        except OSError:
            self.install_svc_btn.set_sensitive(True)
            self.status_label.set_text("Could not run pkexec")

    def _pick_and_send(self, peer_id: str) -> None:
        peer_name = self.peers.get(peer_id, {}).get("name", "Device")
        dlg = Gtk.FileDialog(title=f"Send to {peer_name}")

        def done(dialog, res):
            try:
                files = dialog.open_multiple_finish(res)
                paths = []
                for i in range(files.get_n_items()):
                    f = files.get_item(i)
                    if f and f.get_path():
                        paths.append(f.get_path())
                if paths:
                    self._send_files(peer_id, paths)
            except GLib.Error:
                pass

        dlg.open_multiple(self, None, done)

    def _send_files(self, peer_id: str, paths: list[str]) -> None:
        tid = f"tx-{int(time.time() * 1000)}"
        peer_name = self.peers.get(peer_id, {}).get("name", "Apple Device")
        label = Path(paths[0]).name if len(paths) == 1 else f"{len(paths)} files"
        self.client.send({"cmd": "send", "id": tid, "peer": peer_id, "files": paths})

        card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6)
        card.add_css_class("status-strip")
        title = Gtk.Label(label=f"Sending to {peer_name}: {label}", xalign=0)
        title.set_ellipsize(Pango.EllipsizeMode.MIDDLE)
        sub = Gtk.Label(label="Waiting for acceptance…", xalign=0)
        sub.add_css_class("quiet-text")
        bar = Gtk.ProgressBar()
        bar.add_css_class("transfer-progress")
        bar.pulse()
        card.append(title)
        card.append(sub)
        card.append(bar)
        self.out_box.append(card)
        self.out_box.set_visible(True)
        self.outgoing_rows[tid] = {"card": card, "sub": sub, "bar": bar}

    def _answer_incoming(self, accept: bool) -> None:
        if not self.incoming_id:
            return
        self.client.send({"cmd": "answer", "id": self.incoming_id, "accept": accept})
        self.inc_btn_box.set_visible(False)
        if accept:
            self.inc_sub.set_text("Receiving…")
            self.inc_progress.set_visible(True)
            self.inc_progress.set_fraction(0.0)
        else:
            self.incoming_card.set_visible(False)
            self.incoming_id = None

    def _notify(self, title: str, body: str, actions: list[tuple[str, str, Any]] | None = None) -> None:
        try:
            n = Notify.Notification.new(title, body, str(SHARED_DIR / "freedrop-logo.png"))
            if actions:
                for aid, label, cb in actions:
                    n.add_action(aid, label, cb)
            n.show()
        except Exception:
            pass

    def _on_daemon_event(self, ev: dict[str, Any]) -> None:
        etype = ev.get("event", "")
        if etype == "daemon_offline":
            self.daemon_state = "offline"
            self.peers.clear()
            self._set_switch_silent(False)
            self.power_switch.set_sensitive(False)
            self.install_svc_btn.set_visible(self._appimage_installer() is not None)
            self.install_svc_btn.set_sensitive(True)
            self._update_status_ui(
                "Service not installed" if self._appimage_installer() else "Service unavailable",
                "error",
                "",
            )
            self._rebuild_peers()
            return

        if etype == "status":
            self.install_svc_btn.set_visible(False)
            self.power_switch.set_sensitive(True)
            self.cfg.update(ev.get("config") or {})
            self.daemon_state = ev.get("state", "off")
            self.peers = {p["id"]: p for p in (ev.get("peers") or []) if "id" in p}
            self.recent = ev.get("recent") or []
            wifi = ev.get("wifi") or ""
            wifi_ok = bool(ev.get("wifiConnected"))
            err = ev.get("error") or ""

            if self.daemon_state == "active":
                self._set_switch_silent(True)
                self.spinner.stop()
                self.spinner.set_visible(False)
                self._update_status_ui(f'Visible as "{self.cfg["name"]}"', "active", wifi if wifi_ok else "")
            elif self.daemon_state in ("starting", "stopping"):
                self._set_switch_silent(self.daemon_state == "starting")
                self.spinner.set_visible(True)
                self.spinner.start()
                lbl = "Starting…" if self.daemon_state == "starting" else "Restoring Wi-Fi…"
                self._update_status_ui(lbl, "starting", "")
            elif self.daemon_state == "error":
                self._set_switch_silent(False)
                self.spinner.stop()
                self.spinner.set_visible(False)
                self._update_status_ui(err or "Could not start", "error", "")
            else:
                self._set_switch_silent(False)
                self.spinner.stop()
                self.spinner.set_visible(False)
                self._update_status_ui("Off", "", "")

            self._rebuild_peers()
            self._rebuild_recent()
            return

        if etype == "peer":
            pid = str(ev.get("id", ""))
            if pid:
                self.peers[pid] = {
                    "id": pid,
                    "name": ev.get("name") or "Apple Device",
                    "model": ev.get("model"),
                    "address": ev.get("address", pid),
                }
                self._rebuild_peers()
        elif etype == "peer_gone":
            self.peers.pop(str(ev.get("id", "")), None)
            self._rebuild_peers()
        elif etype == "asked":
            self.incoming_id = str(ev.get("id", ""))
            sender = ev.get("sender") or "Apple Device"
            files = ev.get("files") or []
            total = int(ev.get("total") or 0)
            self.incoming_total = total
            if len(files) == 1:
                desc = f"{files[0].get('name', 'file')} · {fmt_bytes(total)}"
            else:
                desc = f"{len(files)} files · {fmt_bytes(total)}"
            self.inc_title.set_text(f"Incoming from {sender}")
            self.inc_sub.set_text(desc)
            self.inc_progress.set_visible(not bool(self.cfg.get("ask", True)))
            self.inc_btn_box.set_visible(bool(self.cfg.get("ask", True)))
            self.incoming_card.set_visible(True)
            if bool(self.cfg.get("ask", True)):
                self.present()
                self._notify(
                    f"FreeDrop from {sender}",
                    desc,
                    [
                        ("accept", "Accept", lambda *_: GLib.idle_add(self._answer_incoming, True)),
                        ("decline", "Decline", lambda *_: GLib.idle_add(self._answer_incoming, False)),
                    ],
                )
        elif etype == "incoming":
            done = int(ev.get("done") or 0)
            total = int(ev.get("total") or self.incoming_total or 1)
            self.inc_btn_box.set_visible(False)
            self.inc_progress.set_visible(True)
            frac = min(1.0, done / max(1, total))
            self.inc_progress.set_fraction(frac)
            self.inc_sub.set_text(f"{fmt_bytes(done)} / {fmt_bytes(total)} ({int(frac * 100)}%)")
            self.incoming_card.set_visible(True)
        elif etype == "stored":
            names = ev.get("names") or []
            self.incoming_card.set_visible(False)
            self.incoming_id = None
            label = names[0] if len(names) == 1 else f"{len(names)} files"
            self._notify(
                "Received via FreeDrop",
                f"Saved {label}",
                [("open", "Open Folder", lambda *_: GLib.idle_add(self._open_downloads))],
            )
            self.client.send({"cmd": "status"})
        elif etype == "lost":
            self.incoming_card.set_visible(False)
            self.incoming_id = None
        elif etype == "send":
            tid = str(ev.get("id", ""))
            row = self.outgoing_rows.get(tid)
            if not row:
                return
            state = ev.get("state", "")
            done = int(ev.get("done") or 0)
            total = int(ev.get("total") or 1)
            if state == "asking":
                row["sub"].set_text("Waiting for acceptance…")
                row["bar"].pulse()
            elif state == "sending":
                frac = min(1.0, done / max(1, total))
                row["bar"].set_fraction(frac)
                row["sub"].set_text(f"Sending… {fmt_bytes(done)} / {fmt_bytes(total)}")
            elif state == "sent" and ev.get("confirmed"):
                row["bar"].set_fraction(1.0)
                row["sub"].set_text("Sent")
                GLib.timeout_add_seconds(3, self._remove_outgoing, tid)
                self.client.send({"cmd": "status"})
            elif state in ("failed", "declined", "cancelled"):
                row["sub"].set_text(state.capitalize())
                GLib.timeout_add_seconds(4, self._remove_outgoing, tid)

    def _remove_outgoing(self, tid: str) -> bool:
        row = self.outgoing_rows.pop(tid, None)
        if row:
            self.out_box.remove(row["card"])
        if not self.outgoing_rows:
            self.out_box.set_visible(False)
        return False

    def _update_status_ui(self, text: str, dot_cls: str, wifi: str) -> None:
        self.status_label.set_text(text)
        for cls in ("active", "starting", "error"):
            self.status_dot.remove_css_class(cls)
        if dot_cls:
            self.status_dot.add_css_class(dot_cls)
        if wifi:
            self.wifi_pill.set_text(f"Wi-Fi · {wifi}")
            self.wifi_pill.set_visible(True)
        else:
            self.wifi_pill.set_visible(False)

    def _rebuild_peers(self) -> None:
        while (child := self.peers_list.get_first_child()) is not None:
            self.peers_list.remove(child)
        if not self.peers:
            self.peers_list.set_visible(False)
            self.empty_box.set_visible(True)
            if self.daemon_state == "active":
                self.empty_title.set_text("Looking for nearby devices…")
                self.empty_sub.set_text("Open AirDrop on your iPhone, iPad, or Mac, or drop files here.")
            elif self.daemon_state == "starting":
                self.empty_title.set_text("Starting FreeDrop…")
                self.empty_sub.set_text("Keeping your Wi-Fi connection online.")
            else:
                self.empty_title.set_text("FreeDrop is off")
                self.empty_sub.set_text("Turn on the switch above to discover Apple devices.")
            return

        self.empty_box.set_visible(False)
        self.peers_list.set_visible(True)
        for pid, p in self.peers.items():
            name = p.get("name") or "Apple Device"
            model = p.get("model") or ""
            icon_name = "computer-symbolic" if "mac" in (name + model).lower() else "phone-symbolic"
            row = Adw.ActionRow(title=name, subtitle=model if model else "Ready to receive")
            row.add_css_class("device-row")
            row.add_prefix(Gtk.Image.new_from_icon_name(icon_name))
            send_btn = Gtk.Button(label="Send…", valign=Gtk.Align.CENTER)
            send_btn.connect("clicked", lambda _b, id_=pid: self._pick_and_send(id_))
            row.add_suffix(send_btn)

            # Drop files directly onto this device row
            drop = Gtk.DropTarget.new(Gdk.FileList, Gdk.DragAction.COPY)
            drop.connect("drop", lambda _t, val, _x, _y, id_=pid: (
                self._send_files(id_, self._extract_paths(val)) if self._extract_paths(val) else None,
                bool(self._extract_paths(val)),
            )[1])
            row.add_controller(drop)
            self.peers_list.append(row)

    def _rebuild_recent(self) -> None:
        while (child := self.recent_list.get_first_child()) is not None:
            self.recent_list.remove(child)
        items = self.recent[:6]
        self.recent_empty.set_visible(not items)
        self.recent_list.set_visible(bool(items))
        for item in items:
            direction = item.get("direction", "in")
            arrow = "document-save-symbolic" if direction == "in" else "mail-send-symbolic"
            peer = item.get("peer", "")
            sz = fmt_bytes(item.get("size", 0))
            when = rel_time(int(item.get("ts", time.time())))
            verb = "From" if direction == "in" else "To"
            row = Adw.ActionRow(
                title=item.get("name", "file"),
                subtitle=f"{verb} {peer} · {sz} · {when}",
            )
            row.add_prefix(Gtk.Image.new_from_icon_name(arrow))
            self.recent_list.append(row)


class FreeDropApp(Adw.Application):
    def __init__(self):
        super().__init__(application_id=APP_ID, flags=Gio.ApplicationFlags.HANDLES_COMMAND_LINE)
        self.win: FreeDropWindow | None = None
        self.tray_proc: subprocess.Popen | None = None

    def do_startup(self) -> None:
        Adw.Application.do_startup(self)
        Notify.init("FreeDrop")
        css_path = SHARED_DIR / "style.css"
        if css_path.exists():
            provider = Gtk.CssProvider()
            provider.load_from_path(str(css_path))
            Gtk.StyleContext.add_provider_for_display(
                Gdk.Display.get_default(),
                provider,
                Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION,
            )
        self._start_tray()

    def _start_tray(self) -> None:
        tray_py = SHARED_DIR / "freedrop_tray.py"
        if tray_py.exists() and (not self.tray_proc or self.tray_proc.poll() is not None):
            try:
                self.tray_proc = subprocess.Popen(
                    [sys.executable, str(tray_py), str(os.getpid())],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
            except OSError:
                pass

    def do_activate(self) -> None:
        if not self.win:
            self.win = FreeDropWindow(self)
        self.win.present()

    def do_command_line(self, cmdline: Gio.ApplicationCommandLine) -> int:
        args = cmdline.get_arguments()[1:]
        if "--toggle" in args:
            if self.win and self.win.get_visible():
                self.win.set_visible(False)
            else:
                self.do_activate()
        elif "--quit" in args:
            if self.win:
                self.win.allow_close_hide = False
            self.quit()
        else:
            self.do_activate()
        return 0

    def do_shutdown(self) -> None:
        if self.tray_proc and self.tray_proc.poll() is None:
            self.tray_proc.terminate()
        Notify.uninit()
        Adw.Application.do_shutdown(self)


def main() -> int:
    app = FreeDropApp()
    return app.run(sys.argv)


if __name__ == "__main__":
    raise SystemExit(main())
