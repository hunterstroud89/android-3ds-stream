#!/usr/bin/env bash
# Install makerom + bannertool into $DEVKITPRO/tools/bin (or /usr/local/bin).
set -euo pipefail

DEST="${1:-${DEVKITPRO:-/opt/devkitpro}/tools/bin}"
mkdir -p "$DEST"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

cd "$TMP"

echo "Downloading bannertool..."
curl -fsSL -o bannertool.zip \
  "https://github.com/diasurgical/bannertool/releases/download/1.2.0/bannertool.zip"
unzip -qo bannertool.zip
install -m 755 linux-x86_64/bannertool "$DEST/bannertool"

echo "Downloading makerom..."
# v0.18.3 targets older glibc (compatible with current devkitpro/devkitarm images).
curl -fsSL -o makerom.zip \
  "https://github.com/3DSGuy/Project_CTR/releases/download/makerom-v0.18.3/makerom-v0.18.3-ubuntu_x86_64.zip"
unzip -qo makerom.zip
install -m 755 makerom "$DEST/makerom"

echo "Installed:"
command -v bannertool || ls -la "$DEST/bannertool"
command -v makerom || ls -la "$DEST/makerom"
bannertool -h >/dev/null 2>&1 || true
makerom -help >/dev/null 2>&1 || true
echo "OK -> $DEST"
