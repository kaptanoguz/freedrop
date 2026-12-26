#!/usr/bin/env python3
"""Prepare a standalone Linux build workspace for nekodrop-airdrop with BlueZ BLE Wake
and SO_BINDTODEVICE mDNS isolation for awdl0."""
from pathlib import Path
import shutil
import sys

def replace_once(path: Path, marker: str, old: str, new: str) -> None:
    text = path.read_text(encoding="utf-8")
    if marker in text:
        print(f"{path.name}: already patched")
        return
    if text.count(old) != 1:
        sys.exit(f"{path.name}: patch anchor not found uniquely")
    path.write_text(text.replace(old, new, 1), encoding="utf-8")
    print(f"{path.name}: patched")

def main() -> None:
    if len(sys.argv) != 3:
        sys.exit("Usage: apply-airdrop-patches.py <upstream_nekodrop_dir> <build_airdrop_dir>")
    upstream = Path(sys.argv[1]).resolve()
    out = Path(sys.argv[2]).resolve()
    src_crate = upstream / "rust" / "crates" / "nekodrop-airdrop"
    dst_crate = out / "nekodrop-airdrop"
    out.mkdir(parents=True, exist_ok=True)
    if dst_crate.exists():
        shutil.rmtree(dst_crate)
    shutil.copytree(src_crate, dst_crate)

    transfer_path = (upstream / "rust" / "crates" / "nekodrop-transfer").as_posix()
    tpm_path = (upstream / "rust" / "crates" / "nekodrop-appleid-tpm").as_posix()

    (out / "Cargo.toml").write_text(f"""[workspace]
resolver = "2"
members = [
    "nekodrop-airdrop",
]

[workspace.package]
version = "0.1.0"
edition = "2021"
license = "GPL-2.0-only"

[workspace.dependencies]
base64 = "0.22"
flate2 = {{ version = "1", default-features = false, features = ["zlib-rs"] }}
hex = "0.4"
p256 = {{ version = "0.13", features = ["ecdsa", "pkcs8"] }}
regex = "1.11"
reqwest = {{ version = "0.12", default-features = false, features = [
    "rustls-tls-native-roots",
    "http2",
    "charset",
    "cookies",
    "system-proxy",
    "gzip",
] }}
serde = {{ version = "1.0", features = ["derive"] }}
serde_json = "1.0"
sha2 = "0.10"
tempfile = "3.14"
thiserror = "2.0"
tokio = {{ version = "1.43", features = [
    "fs", "io-util", "macros", "net", "process", "rt", "rt-multi-thread", "signal", "sync", "time",
] }}
uuid = {{ version = "1.11", features = ["v4", "serde"] }}
nekodrop-transfer = {{ path = "{transfer_path}" }}
""", encoding="utf-8")

    replace_once(
        dst_crate / "Cargo.toml",
        tpm_path,
        'nekodrop-appleid-tpm = { path = "../nekodrop-appleid-tpm" }',
        f'nekodrop-appleid-tpm = {{ path = "{tpm_path}" }}',
    )

    beacon = dst_crate / "src" / "beacon.rs"
    text = beacon.read_text(encoding="utf-8")
    text = text.replace("#[cfg(any(windows, test))]", '#[cfg(any(windows, target_os = "linux", test))]')
    beacon.write_text(text, encoding="utf-8")

    linux_ble = '''#[cfg(target_os = "linux")]
mod linux_ble {
    use super::*;
    use std::io::{BufRead, BufReader};
    use std::path::PathBuf;
    use std::process::{Child, Command, Stdio};

    struct LinuxBle {
        child: Mutex<Child>,
    }

    impl Publisher for LinuxBle {
        fn started(&self) -> bool {
            let mut c = self.child.lock().unwrap_or_else(|e| e.into_inner());
            matches!(c.try_wait(), Ok(None))
        }
        fn stop(&self) {
            let mut c = self.child.lock().unwrap_or_else(|e| e.into_inner());
            let _ = c.stdin.take();
            let _ = c.kill();
            let _ = c.wait();
        }
    }

    fn helper_path() -> Option<PathBuf> {
        if let Ok(p) = std::env::var("NEKODROP_BLE_HELPER") {
            let pb = PathBuf::from(p);
            if pb.exists() {
                return Some(pb);
            }
        }
        if let Ok(exe) = std::env::current_exe() {
            if let Some(dir) = exe.parent() {
                let sib = dir.join("ble-wake.py");
                if sib.exists() {
                    return Some(sib);
                }
            }
        }
        let installed = PathBuf::from("/usr/local/lib/freedrop/ble-wake.py");
        installed.exists().then_some(installed)
    }

    pub fn start(
        hashes: &Option<String>,
        recent_nonces: &mut Vec<[u8; 2]>,
    ) -> Result<Box<dyn Publisher>, String> {
        let helper = helper_path().ok_or_else(|| "ble-wake.py helper not found".to_string())?;
        let (bytes, next_nonce) = payload_with_nonce(hashes, recent_nonces);
        let hex_payload = hex::encode(&bytes);
        let mut child = Command::new("python3")
            .arg(&helper)
            .arg(&hex_payload)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .spawn()
            .map_err(|e| format!("failed to spawn ble-wake.py: {e}"))?;

        let stdout = child.stdout.take().ok_or_else(|| "ble-wake.py stdout missing".to_string())?;
        let (tx, rx) = channel::<String>();
        std::thread::spawn(move || {
            let mut reader = BufReader::new(stdout);
            let mut line = String::new();
            let _ = reader.read_line(&mut line);
            let _ = tx.send(line.trim().to_string());
        });

        match rx.recv_timeout(START_WAIT) {
            Ok(line) if line == "advertising" => {
                if let Some(nonce) = next_nonce {
                    record_recent_nonce(recent_nonces, nonce);
                }
                Ok(Box::new(LinuxBle { child: Mutex::new(child) }))
            }
            Ok(line) => {
                let _ = child.kill();
                let _ = child.wait();
                Err(format!("BlueZ BLE advert failed: {line}"))
            }
            Err(_) => {
                let _ = child.kill();
                let _ = child.wait();
                Err("BlueZ BLE advert timed out".into())
            }
        }
    }
}

#[cfg(target_os = "linux")]
fn start(
    hashes: &Option<String>,
    recent_nonces: &mut Vec<[u8; 2]>,
) -> Result<Box<dyn Publisher>, String> {
    linux_ble::start(hashes, recent_nonces)
}

#[cfg(all(not(windows), not(target_os = "linux")))]
fn start(
    _hashes: &Option<String>,
    _recent_nonces: &mut Vec<[u8; 2]>,
) -> Result<Box<dyn Publisher>, String> {
    Err("Bluetooth advertising needs Windows or Linux BlueZ".into())'''

    replace_once(
        beacon,
        "mod linux_ble",
        '''#[cfg(not(windows))]
fn start(
    _hashes: &Option<String>,
    _recent_nonces: &mut Vec<[u8; 2]>,
) -> Result<Box<dyn Publisher>, String> {
    Err("Bluetooth advertising needs Windows".into())''',
        linux_ble,
    )

    replace_once(
        dst_crate / "src" / "mdns.rs",
        "s.bind_device",
        '''    s.set_only_v6(true)?;
    s.bind(&bind_socket_addr(index, address, PORT)?.into())?;''',
        '''    s.set_only_v6(true)?;
    #[cfg(target_os = "linux")]
    {
        let mut name_buf = [0 as libc::c_char; libc::IFNAMSIZ];
        let ptr = unsafe { libc::if_indextoname(index, name_buf.as_mut_ptr()) };
        if !ptr.is_null() {
            let cstr = unsafe { std::ffi::CStr::from_ptr(ptr) };
            let _ = s.bind_device(Some(cstr.to_bytes()));
        }
    }
    s.bind(&bind_socket_addr(index, address, PORT)?.into())?;''',
    )

if __name__ == "__main__":
    main()
