#!/bin/sh
# Turnkey builder: fetch Apple iOS Simulator Runtime via x86Sim, trim non-essential assets
# (extra non-zh/en .lproj locales, speech voices, wallpapers, docs/dSYMs), and pack into a
# single read-only zstd SquashFS image (~6-8 GB) for zero-copy OverlayFS multi-instance sharing.
#
# Usage (on any Linux host with >= 50 GB free disk and squashfs-tools installed):
#   ./tools/build_ios_sqfs.sh [BUILD_ID] [OUT.sqfs]
# Example:
#   ./tools/build_ios_sqfs.sh 23A343 ./ios-26.0-23A343-trimmed.sqfs
set -eu

BUILD_ID="${1:-23A343}"
OUT_SQFS="${2:-ios-${BUILD_ID}-trimmed.sqfs}"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
BLOOD="${BLOODX86SIM_BIN:-$ROOT_DIR/target/bloodx86sim}"
BACKEND="${BLOODX86SIM_BACKEND:-$HOME/.local/opt/x86sim-0.23.0/AppRun}"
DATA_DIR="${X86SIM_DATA:-$HOME/.local/share/x86sim}"

if [ ! -x "$BACKEND" ] && [ -x /data/home/bloodx86sim/x86sim-0.23.0/AppRun ]; then
  BACKEND=/data/home/bloodx86sim/x86sim-0.23.0/AppRun
fi
if [ ! -x "$BACKEND" ]; then
  echo "Installing x86Sim 0.23.0 backend..."
  "$SCRIPT_DIR/install-backend.sh" "$HOME/.local/opt/x86sim-0.23.0"
  BACKEND="$HOME/.local/opt/x86sim-0.23.0/AppRun"
fi
command -v mksquashfs >/dev/null 2>&1 || {
  echo "error: mksquashfs not found. Install squashfs-tools (sudo apt-get install -y squashfs-tools)." >&2
  exit 1
}

echo "[1/3] Fetching Apple Simulator Runtime build ${BUILD_ID} via x86Sim (no Mac / Apple ID required)..."
X86SIM_DATA="$DATA_DIR" "$BACKEND" runtime fetch "$BUILD_ID"

RT_ROOT="$(find "$DATA_DIR/runtimes" -maxdepth 6 -name RuntimeRoot -path "*${BUILD_ID}*" -type d | head -n 1)"
if [ -z "$RT_ROOT" ] || [ ! -d "$RT_ROOT" ]; then
  echo "error: could not locate extracted RuntimeRoot for build ${BUILD_ID} under $DATA_DIR/runtimes" >&2
  exit 1
fi

echo "[2/3] Trimming & packing ${RT_ROOT} -> ${OUT_SQFS} (zstd SquashFS)..."
"$BLOOD" runtime pack "$RT_ROOT" -o "$OUT_SQFS" --trim --comp zstd --level 15

echo "[3/3] Done! Copy ${OUT_SQFS} (and ${OUT_SQFS}.json) to any multi-instance Linux node and run:"
echo "  ./target/bloodx86sim runtime mount ${OUT_SQFS}"
echo "  $BACKEND device create --model 'iPhone 17 Pro' main && $BACKEND start main"
