#!/usr/bin/env python3
"""FreeDrop privileged system daemon (freedropd).

Manages Intel Wi-Fi handoff between iwlwifi and vfio-pci, launches the
freedrop-radio / freedrop-awdld / freedrop-airdrop stack, and exposes a
JSON-Lines control + event socket at /run/freedrop/control.sock so the
GTK4 desktop client runs completely unprivileged without sudo prompts.
"""
from __future__ import annotations

import asyncio
import grp
import json
import logging
import os
from pathlib import Path
import pwd
import re
import shutil
import signal
import socket
import subprocess
import sys
import time
from typing import Any

RUN_DIR = Path("/run/freedrop")
CTRL_SOCK = RUN_DIR / "control.sock"
RADIO_SOCK = RUN_DIR / "radio.sock"
CONFIG_PATH = Path("/etc/freedrop/config.json")
STATE_DIR = Path("/var/lib/freedrop")
KEYS_DIR = STATE_DIR / "keys"
LIB_DIR = Path("/usr/local/lib/freedrop")
RADIO_BIN = LIB_DIR / "freedrop-radio"
AWDL_BIN = LIB_DIR / "freedrop-awdld"
AIRDROP_BIN = LIB_DIR / "freedrop-airdrop"
BLE_HELPER = LIB_DIR / "ble-wake.py"
FW_DIR = LIB_DIR / "firmware"
STA_CONF = RUN_DIR / "sta.conf"
TAP_NAME = "freedrop0"
TAP_MAC = "02:4e:44:00:00:01"
AWDL_IF = "awdl0"

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s freedropd[%(levelname)s]: %(message)s",
    stream=sys.stderr,
)
log = logging.getLogger("freedropd")


def default_config() -> dict[str, Any]:
    host = socket.gethostname().split(".")[0] or "linux"
    user = os.environ.get("SUDO_USER", "root")
    try:
        home = pwd.getpwnam(user).pw_dir
    except KeyError:
        home = "/root"
    return {
        "name": host,
        "folder": str(Path(home) / "Downloads" / "FreeDrop"),
        "ask": True,
        "channel": 44,
        "width": 80,
        "user": user,
        "pci_bdf": "auto",
        "fixed_mac": "02:4e:44:aa:bb:01",
    }


def load_config() -> dict[str, Any]:
    cfg = default_config()
    if CONFIG_PATH.exists():
        try:
            loaded = json.loads(CONFIG_PATH.read_text(encoding="utf-8"))
            if isinstance(loaded, dict):
                cfg.update(loaded)
        except Exception as exc:
            log.warning("Failed to read %s: %s", CONFIG_PATH, exc)
    return cfg


def save_config(cfg: dict[str, Any]) -> None:
    CONFIG_PATH.parent.mkdir(parents=True, exist_ok=True)
    tmp = CONFIG_PATH.with_suffix(".tmp")
    tmp.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
    os.chmod(tmp, 0o644)
    tmp.replace(CONFIG_PATH)


def run_cmd(cmd: list[str], timeout: float = 10.0) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, check=False)


def detect_intel_wifi_bdf(configured: str) -> str | None:
    if configured and configured != "auto":
        p = Path(f"/sys/bus/pci/devices/{configured}")
        return configured if p.exists() else None
    base = Path("/sys/bus/pci/devices")
    if not base.exists():
        return None
    for dev in sorted(base.iterdir()):
        try:
            vendor = (dev / "vendor").read_text().strip().lower()
            cls = (dev / "class").read_text().strip().lower()
            if vendor == "0x8086" and cls.startswith("0x0280"):
                return dev.name
        except OSError:
            continue
    return None


def find_wifi_ifname(bdf: str) -> str | None:
    net_dir = Path(f"/sys/bus/pci/devices/{bdf}/net")
    if not net_dir.exists():
        return None
    entries = sorted(p.name for p in net_dir.iterdir())
    return entries[0] if entries else None


def read_driver_name(bdf: str) -> str:
    drv = Path(f"/sys/bus/pci/devices/{bdf}/driver")
    if drv.is_symlink():
        return drv.resolve().name
    return "none"


def read_active_wifi_connection(ifname: str | None) -> dict[str, str] | None:
    if not ifname:
        return None
    r = run_cmd(["nmcli", "-t", "-f", "DEVICE,TYPE,STATE,CONNECTION", "dev", "status"])
    conn_name = ""
    for line in r.stdout.splitlines():
        parts = line.split(":", 3)
        if len(parts) == 4 and parts[0] == ifname and parts[1] == "wifi" and parts[2] == "connected":
            conn_name = parts[3]
            break
    if not conn_name:
        return None
    mode = run_cmd(["nmcli", "-g", "802-11-wireless.mode", "connection", "show", conn_name]).stdout.strip()
    if mode == "ap":
        return {"conn": conn_name, "mode": "ap"}
    ssid = run_cmd(["nmcli", "-g", "802-11-wireless.ssid", "connection", "show", conn_name]).stdout.strip()
    psk = run_cmd(["nmcli", "-s", "-g", "802-11-wireless-security.psk", "connection", "show", conn_name]).stdout.strip()
    if not ssid or not psk:
        return {"conn": conn_name, "mode": "unsupported"}
    # Find currently active BSSID and channel
    bssid = ""
    chan = ""
    scan = run_cmd(["nmcli", "-t", "-f", "IN-USE,SSID,BSSID,CHAN", "dev", "wifi", "list", "ifname", ifname])
    for line in scan.stdout.splitlines():
        # Split on unescaped ':'
        parts = re.split(r"(?<!\\):", line)
        if len(parts) >= 4 and parts[0] == "*" and parts[1].replace("\\:", ":") == ssid:
            bssid = parts[2].replace("\\:", ":")
            chan = parts[3]
            break
    if not bssid or not chan:
        for line in scan.stdout.splitlines():
            parts = re.split(r"(?<!\\):", line)
            if len(parts) >= 4 and parts[1].replace("\\:", ":") == ssid:
                bssid = parts[2].replace("\\:", ":")
                chan = parts[3]
                break
    if not bssid or not chan:
        return {"conn": conn_name, "mode": "not_found"}
    return {
        "conn": conn_name,
        "mode": "infra",
        "ssid": ssid,
        "psk": psk,
        "bssid": bssid,
        "channel": chan,
    }


def has_other_default_route() -> bool:
    r = run_cmd(["ip", "-4", "route", "show", "default"])
    for line in r.stdout.splitlines():
        if TAP_NAME in line:
            continue
        if line.startswith("default via "):
            # Check metric if present
            m = re.search(r"metric\s+(\d+)", line)
            metric = int(m.group(1)) if m else 0
            if metric < 500:
                return True
    return False


def format_size_safe(path: Path) -> int:
    try:
        return path.stat().st_size
    except OSError:
        return 0


class FreeDropDaemon:
    def __init__(self) -> None:
        self.cfg = load_config()
        self.state = "off"  # off | starting | active | stopping | error
        self.error = ""
        self.wifi_name = ""
        self.wifi_connected = False
        self.saved_conn = ""
        self.saved_ifname: str | None = None
        self.bdf: str | None = None
        self.peers: dict[str, dict[str, Any]] = {}
        self.recent: list[dict[str, Any]] = []
        self.clients: set[asyncio.StreamWriter] = set()
        self.radio_proc: asyncio.subprocess.Process | None = None
        self.awdl_proc: asyncio.subprocess.Process | None = None
        self.airdrop_proc: asyncio.subprocess.Process | None = None
        self.tasks: list[asyncio.Task[Any]] = []
        self.lock = asyncio.Lock()
        self.stopping_all = False
        self.active_incoming: dict[str, dict[str, Any]] = {}
        self.active_outgoing: dict[str, dict[str, Any]] = {}
        self.radio_log_file: Any = None
        self.awdl_log_file: Any = None
        self.airdrop_log_file: Any = None

    def ensure_user_dir(self, folder: str) -> None:
        p = Path(folder)
        p.mkdir(parents=True, exist_ok=True)
        user = self.cfg.get("user", "root")
        try:
            pw = pwd.getpwnam(user)
            os.chown(p, pw.pw_uid, pw.pw_gid)
        except (KeyError, OSError):
            pass

    def chown_path(self, path: Path) -> None:
        user = self.cfg.get("user", "root")
        try:
            pw = pwd.getpwnam(user)
            if path.is_dir():
                for root, dirs, files in os.walk(path):
                    os.chown(root, pw.pw_uid, pw.pw_gid)
                    for d in dirs:
                        os.chown(os.path.join(root, d), pw.pw_uid, pw.pw_gid)
                    for f in files:
                        os.chown(os.path.join(root, f), pw.pw_uid, pw.pw_gid)
            elif path.exists():
                os.chown(path, pw.pw_uid, pw.pw_gid)
        except (KeyError, OSError):
            pass

    def status_payload(self) -> dict[str, Any]:
        return {
            "event": "status",
            "state": self.state,
            "error": self.error,
            "wifi": self.wifi_name,
            "wifiConnected": self.wifi_connected,
            "peers": list(self.peers.values()),
            "recent": self.recent[:20],
            "config": {
                "name": self.cfg["name"],
                "folder": self.cfg["folder"],
                "ask": bool(self.cfg["ask"]),
                "channel": int(self.cfg["channel"]),
                "width": int(self.cfg["width"]),
            },
        }

    async def broadcast(self, msg: dict[str, Any]) -> None:
        data = (json.dumps(msg, ensure_ascii=False) + "\n").encode("utf-8")
        dead: list[asyncio.StreamWriter] = []
        for w in list(self.clients):
            try:
                w.write(data)
                await w.drain()
            except Exception:
                dead.append(w)
        for w in dead:
            self.clients.discard(w)
            try:
                w.close()
            except Exception:
                pass

    async def set_state(self, state: str, error: str = "") -> None:
        self.state = state
        self.error = error
        await self.broadcast(self.status_payload())

    def _bind_vfio(self, bdf: str) -> None:
        run_cmd(["modprobe", "vfio-pci"])
        Path(f"/sys/bus/pci/devices/{bdf}/driver_override").write_text("vfio-pci\n")
        unbind = Path("/sys/bus/pci/drivers/iwlwifi/unbind")
        if Path(f"/sys/bus/pci/drivers/iwlwifi/{bdf}").exists():
            unbind.write_text(f"{bdf}\n")
        if not Path(f"/sys/bus/pci/drivers/vfio-pci/{bdf}").exists():
            Path("/sys/bus/pci/drivers/vfio-pci/bind").write_text(f"{bdf}\n")

    def _restore_iwlwifi(self, bdf: str | None) -> None:
        if not bdf:
            return
        try:
            Path(f"/sys/bus/pci/devices/{bdf}/driver_override").write_text("\n")
        except OSError:
            pass
        try:
            if Path(f"/sys/bus/pci/drivers/vfio-pci/{bdf}").exists():
                Path("/sys/bus/pci/drivers/vfio-pci/unbind").write_text(f"{bdf}\n")
        except OSError:
            pass
        try:
            if not Path(f"/sys/bus/pci/drivers/iwlwifi/{bdf}").exists():
                Path("/sys/bus/pci/drivers/iwlwifi/bind").write_text(f"{bdf}\n")
        except OSError:
            pass

    async def _send_airdrop(self, cmd: dict[str, Any]) -> None:
        if self.airdrop_proc and self.airdrop_proc.stdin and not self.airdrop_proc.stdin.is_closing():
            try:
                line = (json.dumps(cmd) + "\n").encode("utf-8")
                self.airdrop_proc.stdin.write(line)
                await self.airdrop_proc.stdin.drain()
            except Exception as exc:
                log.warning("Failed writing to freedrop-airdrop: %s", exc)

    async def _watch_airdrop(self) -> None:
        assert self.airdrop_proc and self.airdrop_proc.stdout
        while True:
            raw = await self.airdrop_proc.stdout.readline()
            if not raw:
                break
            text = raw.decode("utf-8", errors="replace").strip()
            if not text:
                continue
            try:
                ev = json.loads(text)
            except json.JSONDecodeError:
                continue
            etype = ev.get("event", "")
            if etype == "peer":
                pid = str(ev.get("id", ""))
                if pid:
                    self.peers[pid] = {
                        "id": pid,
                        "name": ev.get("name") or "Apple Device",
                        "model": ev.get("model"),
                        "address": ev.get("address", pid),
                    }
            elif etype == "peer_gone":
                pid = str(ev.get("id", ""))
                self.peers.pop(pid, None)
            elif etype == "asked":
                tid = str(ev.get("id", ""))
                if tid:
                    self.active_incoming[tid] = {
                        "sender": ev.get("sender") or "Apple Device",
                        "files": ev.get("files") or [],
                        "total": ev.get("total", 0),
                    }
            elif etype == "stored":
                folder = Path(str(ev.get("folder") or self.cfg["folder"]))
                names = ev.get("names") or []
                for n in names:
                    p = folder / n
                    self.chown_path(p)
                    self.recent.insert(0, {
                        "direction": "in",
                        "name": n,
                        "path": str(p),
                        "size": format_size_safe(p),
                        "peer": self.active_incoming.get(str(ev.get("id", "")), {}).get("sender", "iPhone"),
                        "ts": int(time.time()),
                    })
                self.recent = self.recent[:20]
                self.active_incoming.pop(str(ev.get("id", "")), None)
            elif etype == "lost":
                self.active_incoming.pop(str(ev.get("id", "")), None)
            elif etype == "send":
                tid = str(ev.get("id", ""))
                if ev.get("confirmed") and ev.get("state") == "sent":
                    meta = self.active_outgoing.pop(tid, {})
                    for fp in meta.get("files", []):
                        p = Path(fp)
                        self.recent.insert(0, {
                            "direction": "out",
                            "name": p.name,
                            "path": str(p),
                            "size": format_size_safe(p),
                            "peer": meta.get("peerName", "Apple Device"),
                            "ts": int(time.time()),
                        })
                    self.recent = self.recent[:20]
                elif ev.get("state") in ("failed", "declined", "cancelled"):
                    self.active_outgoing.pop(tid, None)
            await self.broadcast(ev)

    async def start_stack(self) -> None:
        async with self.lock:
            if self.state in ("active", "starting"):
                return
            self.peers.clear()
            self.active_incoming.clear()
            self.active_outgoing.clear()
            self.wifi_name = ""
            self.wifi_connected = False
            self.saved_conn = ""
            await self.set_state("starting")

            try:
                bdf = detect_intel_wifi_bdf(str(self.cfg.get("pci_bdf", "auto")))
                if not bdf:
                    raise RuntimeError("Compatible Intel Wi-Fi card not found")
                self.bdf = bdf
                ifname = find_wifi_ifname(bdf)
                self.saved_ifname = ifname
                wifi = read_active_wifi_connection(ifname)
                use_sta = False

                if wifi and wifi.get("mode") == "infra":
                    self.saved_conn = wifi["conn"]
                    self.wifi_name = wifi["ssid"]
                    use_sta = True
                    log.info("Saving active Wi-Fi '%s' (ch %s) for concurrent mode", wifi["ssid"], wifi["channel"])
                    RUN_DIR.mkdir(parents=True, exist_ok=True)
                    STA_CONF.write_text(
                        f"ssid={wifi['ssid']}\n"
                        f"bssid={wifi['bssid']}\n"
                        f"channel={wifi['channel']}\n"
                        f"passphrase={wifi['psk']}\n"
                        f"tap={TAP_NAME}\n"
                        f"ba=1\n"
                        f"tap_writers=1\n",
                        encoding="utf-8",
                    )
                    os.chmod(STA_CONF, 0o600)
                elif wifi:
                    self.saved_conn = wifi.get("conn", "")
                    log.info("Wi-Fi connection '%s' (mode=%s) cannot be bridged concurrently; starting standalone",
                             self.saved_conn, wifi.get("mode"))

                self.ensure_user_dir(self.cfg["folder"])
                KEYS_DIR.mkdir(parents=True, exist_ok=True)

                log.info("Binding %s to vfio-pci", bdf)
                self._bind_vfio(bdf)

                if use_sta:
                    run_cmd(["ip", "link", "delete", TAP_NAME])
                    run_cmd(["ip", "tuntap", "add", "dev", TAP_NAME, "mode", "tap"])
                    run_cmd(["ip", "link", "set", "dev", TAP_NAME, "address", TAP_MAC])
                    run_cmd(["nmcli", "device", "set", TAP_NAME, "managed", "no"])

                if RADIO_SOCK.exists():
                    RADIO_SOCK.unlink()

                ch = int(self.cfg.get("channel", 44))
                width = int(self.cfg.get("width", 80)) if ch > 14 else 20
                mtu = 1500 if ch > 14 else 1450

                radio_cmd = [
                    str(RADIO_BIN), str(ch),
                    "--width", str(width),
                    "--fast-unlock", "--aggregate", "--coex-plan",
                    "--firmware", str(FW_DIR),
                ]
                if use_sta:
                    radio_cmd += ["--sta-config", str(STA_CONF)]

                self.radio_log_file = open(RUN_DIR / "radio.log", "w", encoding="utf-8")
                self.radio_proc = await asyncio.create_subprocess_exec(
                    *radio_cmd,
                    stdout=self.radio_log_file,
                    stderr=subprocess.STDOUT,
                )

                # Wait for radio socket (and Wi-Fi station if configured)
                radio_log_path = RUN_DIR / "radio.log"
                ok = False
                for _ in range(80):
                    if self.radio_proc.returncode is not None:
                        raise RuntimeError("Radio daemon exited unexpectedly")
                    if RADIO_SOCK.exists():
                        if not use_sta:
                            ok = True
                            break
                        txt = radio_log_path.read_text(encoding="utf-8", errors="ignore") if radio_log_path.exists() else ""
                        if "station: connected" in txt:
                            self.wifi_connected = True
                            ok = True
                            break
                    await asyncio.sleep(0.25)
                if not ok:
                    raise RuntimeError("Timed out waiting for radio/Wi-Fi startup")

                # Start awdld
                self.awdl_log_file = open(RUN_DIR / "awdl.log", "w", encoding="utf-8")
                awdl_cmd = [
                    str(AWDL_BIN),
                    "-s", str(RADIO_SOCK),
                    "-i", AWDL_IF,
                    "-c", str(ch),
                    "-M", str(mtu),
                    "-a", str(self.cfg.get("fixed_mac", "02:4e:44:aa:bb:01")),
                ]
                self.awdl_proc = await asyncio.create_subprocess_exec(
                    *awdl_cmd,
                    stdout=self.awdl_log_file,
                    stderr=subprocess.STDOUT,
                )
                await asyncio.sleep(1.0)
                if self.awdl_proc.returncode is not None:
                    raise RuntimeError("AWDL daemon exited unexpectedly")
                run_cmd(["nmcli", "device", "set", AWDL_IF, "managed", "no"])

                # Bring up DHCP on freedrop0 if Wi-Fi is active
                if use_sta:
                    for old_lease in Path("/var/lib/dhcpcd").glob(f"{TAP_NAME}*.lease*"):
                        try:
                            old_lease.unlink()
                        except OSError:
                            pass
                    dhcp_cmd = ["dhcpcd", "-1", "-4", "-t", "15", "--noarp"]
                    if has_other_default_route():
                        dhcp_cmd += ["-m", "600", "--nohook", "resolv.conf"]
                    dhcp_cmd.append(TAP_NAME)
                    await asyncio.create_subprocess_exec(
                        *dhcp_cmd,
                        stdout=subprocess.DEVNULL,
                        stderr=subprocess.DEVNULL,
                    )

                # Start freedrop-airdrop
                env = os.environ.copy()
                env["NEKODROP_BLE_HELPER"] = str(BLE_HELPER)
                airdrop_cmd = [
                    str(AIRDROP_BIN),
                    "--iface", AWDL_IF,
                    "--name", str(self.cfg["name"]),
                    "--outdir", str(self.cfg["folder"]),
                    "--keys", str(KEYS_DIR),
                ]
                if not self.cfg.get("ask", True):
                    airdrop_cmd.append("--take-all")

                self.airdrop_log_file = open(RUN_DIR / "airdrop.log", "w", encoding="utf-8")
                self.airdrop_proc = await asyncio.create_subprocess_exec(
                    *airdrop_cmd,
                    stdin=asyncio.subprocess.PIPE,
                    stdout=asyncio.subprocess.PIPE,
                    stderr=self.airdrop_log_file,
                    env=env,
                )
                self.tasks.append(asyncio.create_task(self._watch_airdrop()))
                await asyncio.sleep(0.5)
                await self._send_airdrop({"do": "look", "on": True})

                await self.set_state("active")
                log.info("FreeDrop stack is active (ch=%d width=%dMHz wifi=%s)", ch, width, self.wifi_name or "standalone")
            except Exception as exc:
                log.error("Start failed: %s", exc)
                await self._stop_stack_unlocked(error_msg=str(exc))

    async def _stop_stack_unlocked(self, error_msg: str = "") -> None:
        self.state = "stopping"
        await self.broadcast(self.status_payload())

        if self.airdrop_proc and self.airdrop_proc.returncode is None:
            await self._send_airdrop({"do": "quit"})
            try:
                await asyncio.wait_for(self.airdrop_proc.wait(), timeout=2.0)
            except asyncio.TimeoutError:
                self.airdrop_proc.terminate()
                try:
                    await asyncio.wait_for(self.airdrop_proc.wait(), timeout=2.0)
                except asyncio.TimeoutError:
                    self.airdrop_proc.kill()
        self.airdrop_proc = None

        for proc in (self.awdl_proc, self.radio_proc):
            if proc and proc.returncode is None:
                proc.send_signal(signal.SIGINT)
                try:
                    await asyncio.wait_for(proc.wait(), timeout=3.0)
                except asyncio.TimeoutError:
                    proc.kill()
        self.awdl_proc = None
        self.radio_proc = None

        for t in self.tasks:
            t.cancel()
        self.tasks.clear()

        for f in (self.radio_log_file, self.awdl_log_file, self.airdrop_log_file):
            if f:
                try:
                    f.close()
                except Exception:
                    pass
        self.radio_log_file = self.awdl_log_file = self.airdrop_log_file = None

        run_cmd(["pkill", "-f", "[b]le-wake.py"])
        run_cmd(["dhcpcd", "-k", TAP_NAME])
        run_cmd(["ip", "link", "delete", AWDL_IF])
        run_cmd(["ip", "link", "delete", TAP_NAME])
        for p in (STA_CONF, RADIO_SOCK):
            try:
                p.unlink(missing_ok=True)
            except OSError:
                pass

        self._restore_iwlwifi(self.bdf)
        await asyncio.sleep(1.5)
        if self.saved_ifname:
            run_cmd(["nmcli", "device", "set", self.saved_ifname, "managed", "yes"])
        if self.saved_conn:
            run_cmd(["nmcli", "connection", "up", self.saved_conn], timeout=12.0)

        self.peers.clear()
        self.active_incoming.clear()
        self.active_outgoing.clear()
        self.wifi_connected = False
        self.wifi_name = ""
        if error_msg:
            await self.set_state("error", error_msg)
        else:
            await self.set_state("off")

    async def stop_stack(self) -> None:
        async with self.lock:
            if self.state == "off":
                return
            await self._stop_stack_unlocked()

    async def handle_command(self, cmd: dict[str, Any]) -> None:
        action = cmd.get("cmd", "")
        if action == "status":
            await self.broadcast(self.status_payload())
        elif action == "start":
            await self.start_stack()
        elif action == "stop":
            await self.stop_stack()
        elif action == "look":
            await self._send_airdrop({"do": "look", "on": bool(cmd.get("on", True))})
        elif action == "send":
            tid = str(cmd.get("id") or f"tx-{int(time.time() * 1000)}")
            peer = str(cmd.get("peer", ""))
            files = [str(x) for x in (cmd.get("files") or []) if x]
            if peer and files:
                pname = self.peers.get(peer, {}).get("name", "Apple Device")
                self.active_outgoing[tid] = {"files": files, "peerName": pname}
                await self._send_airdrop({"do": "send", "id": tid, "peer": peer, "files": files})
        elif action == "answer":
            await self._send_airdrop({
                "do": "answer",
                "id": str(cmd.get("id", "")),
                "accept": bool(cmd.get("accept", False)),
            })
        elif action == "cancel":
            await self._send_airdrop({"do": "cancel", "id": str(cmd.get("id", ""))})
        elif action == "set":
            for key in ("name", "folder", "ask", "channel", "width"):
                if key in cmd:
                    self.cfg[key] = cmd[key]
            if "folder" in cmd:
                self.ensure_user_dir(self.cfg["folder"])
            save_config(self.cfg)
            if self.state == "active":
                await self._send_airdrop({
                    "do": "set",
                    "name": str(self.cfg["name"]),
                    "folder": str(self.cfg["folder"]),
                    "ask": bool(self.cfg["ask"]),
                })
            await self.broadcast(self.status_payload())

    async def handle_client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        self.clients.add(writer)
        try:
            writer.write((json.dumps(self.status_payload(), ensure_ascii=False) + "\n").encode("utf-8"))
            await writer.drain()
            while True:
                raw = await reader.readline()
                if not raw:
                    break
                try:
                    cmd = json.loads(raw.decode("utf-8", errors="replace"))
                except json.JSONDecodeError:
                    continue
                if isinstance(cmd, dict):
                    asyncio.create_task(self.handle_command(cmd))
        except Exception:
            pass
        finally:
            self.clients.discard(writer)
            try:
                writer.close()
            except Exception:
                pass


async def amain() -> None:
    RUN_DIR.mkdir(parents=True, exist_ok=True)
    os.chmod(RUN_DIR, 0o755)
    CTRL_SOCK.unlink(missing_ok=True)

    daemon = FreeDropDaemon()
    server = await asyncio.start_unix_server(daemon.handle_client, path=str(CTRL_SOCK))

    # Make control socket immediately usable by desktop user without relogin
    try:
        gid = grp.getgrnam("freedrop").gr_gid
        user = daemon.cfg.get("user", "root")
        uid = pwd.getpwnam(user).pw_uid if user != "root" else 0
        os.chown(CTRL_SOCK, uid, gid)
    except (KeyError, OSError):
        pass
    os.chmod(CTRL_SOCK, 0o660)

    stop_ev = asyncio.Event()
    loop = asyncio.get_running_loop()
    for sig in (signal.SIGINT, signal.SIGTERM):
        loop.add_signal_handler(sig, stop_ev.set)

    log.info("freedropd listening on %s", CTRL_SOCK)
    await stop_ev.wait()
    log.info("freedropd shutting down...")
    server.close()
    await server.wait_closed()
    if daemon.state != "off":
        await daemon.stop_stack()
    CTRL_SOCK.unlink(missing_ok=True)


if __name__ == "__main__":
    asyncio.run(amain())
