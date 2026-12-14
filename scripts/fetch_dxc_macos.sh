#!/usr/bin/env bash
# Locate or fetch macOS libdxcompiler.dylib (from LunarG Vulkan SDK) into .local/dxc/lib/
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
OUT_LIB="$ROOT_DIR/.local/dxc/lib/libdxcompiler.dylib"

if [[ -f "$OUT_LIB" ]]; then
    echo "DXC already present: $OUT_LIB"
    exit 0
fi

# Check common existing installations first (Vulkan SDK, Homebrew, /usr/local)
CANDIDATES=()
if [[ -n "${VULKAN_SDK:-}" ]]; then
    CANDIDATES+=("$VULKAN_SDK/lib/libdxcompiler.dylib")
fi
for d in "$HOME"/VulkanSDK/*/macOS/lib/libdxcompiler.dylib /opt/homebrew/lib/libdxcompiler.dylib /usr/local/lib/libdxcompiler.dylib; do
    [[ -f "$d" ]] && CANDIDATES+=("$d")
done

if [[ ${#CANDIDATES[@]} -gt 0 ]]; then
    mkdir -p "$(dirname "$OUT_LIB")"
    cp -a "${CANDIDATES[0]}" "$OUT_LIB"
    echo "Copied libdxcompiler.dylib from ${CANDIDATES[0]}"
    exit 0
fi

echo "Downloading LunarG Vulkan SDK for macOS to extract libdxcompiler.dylib ..."
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/nightfire-dxc.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

curl -L --fail --progress-bar "https://sdk.lunarg.com/sdk/download/latest/mac/vulkan-sdk.dmg" -o "$TMP_DIR/vulkansdk.zip"
unzip -q "$TMP_DIR/vulkansdk.zip" -d "$TMP_DIR/unpack"
INSTALLER="$(find "$TMP_DIR/unpack" -maxdepth 4 -path '*.app/Contents/MacOS/vulkansdk-*' -type f | head -n 1)"
if [[ -z "$INSTALLER" ]]; then
    echo "Error: Could not find Vulkan SDK installer executable in archive." >&2
    exit 1
fi

"$INSTALLER" --root "$TMP_DIR/sdk" --accept-licenses --default-answer --confirm-command install com.lunarg.vulkan.core
mkdir -p "$(dirname "$OUT_LIB")"
cp -a "$TMP_DIR/sdk/macOS/lib/libdxcompiler.dylib" "$OUT_LIB"
echo "Installed $OUT_LIB"
