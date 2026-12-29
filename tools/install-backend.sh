#!/bin/sh
# Install the upstream Linux distribution without requiring FUSE or root.
set -eu
dest=${1:-"$HOME/.local/opt/x86sim-0.23.0"}
if [ -e "$dest" ]; then
    echo "Destination already exists: $dest" >&2
    exit 1
fi
mkdir -p "$(dirname "$dest")"
stage=$(mktemp -d "$dest.tmp.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
url=https://github.com/x86sim/x86sim/releases/download/v0.23.0/x86sim-0.23.0-x86_64.AppImage
if [ -n "${X86SIM_APPIMAGE:-}" ]; then
    cp "$X86SIM_APPIMAGE" "$stage/x86sim.AppImage"
else
    curl -fsSL --retry 2 "$url" -o "$stage/x86sim.AppImage"
fi
(
    cd "$stage"
    echo 'dc730a082366cd5635f790762488affe5aab504658378d34ac37ac74b9528466  x86sim.AppImage' | sha256sum -c -
    chmod +x x86sim.AppImage
    ./x86sim.AppImage --appimage-extract >/dev/null
)
mv -T "$stage/squashfs-root" "$dest"
echo "Set BLOODX86SIM_BACKEND to $(realpath "$dest/AppRun")"
