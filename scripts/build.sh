#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIST="$ROOT/dist"
mkdir -p "$DIST"

if [ ! -d "$ROOT/third_party/nekodrop" ] || [ ! -d "$ROOT/third_party/winawdl" ]; then
  "$ROOT/scripts/fetch-upstream.sh"
fi

echo "=== Building freedrop-radio ==="
cmake -S "$ROOT/radio" -B "$ROOT/build/radio" -DCMAKE_BUILD_TYPE=Release
cmake --build "$ROOT/build/radio" -j"$(nproc)" --target nekodrop_radio
cp "$ROOT/build/radio/nekodrop_radio" "$DIST/freedrop-radio"

echo "=== Building freedrop-awdld ==="
cmake -S "$ROOT/awdl" -B "$ROOT/build/awdl" -DCMAKE_BUILD_TYPE=Release
cmake --build "$ROOT/build/awdl" -j"$(nproc)" --target awdld
cp "$ROOT/build/awdl/awdld" "$DIST/freedrop-awdld"

echo "=== Building freedrop-airdrop ==="
python3 "$ROOT/scripts/apply-airdrop-patches.py" "$ROOT/third_party/nekodrop" "$ROOT/build/airdrop"
cargo build --manifest-path "$ROOT/build/airdrop/Cargo.toml" --release --bin nekodrop-airdrop
cp "$ROOT/build/airdrop/target/release/nekodrop-airdrop" "$DIST/freedrop-airdrop"

echo "=== Build complete ==="
ls -lh "$DIST"
