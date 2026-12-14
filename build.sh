#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

PRESET="macos-release"
if [ "${1:-}" = "debug" ]; then
    PRESET="macos-debug"
elif [ "${1:-}" = "relwithdebinfo" ]; then
    PRESET="macos-relwithdebinfo"
fi

OUT="out/build/${PRESET}"

echo ""
echo "  007: Nightfire - XBE Recomp (macOS)"
echo "  ================================================"
echo ""

echo "[1/3] Checking toolchain..."
missing=()
command -v clang++ >/dev/null 2>&1 || missing+=("clang++ (xcode-select --install)")
command -v cmake   >/dev/null 2>&1 || missing+=("cmake (brew install cmake)")
command -v ninja   >/dev/null 2>&1 || missing+=("ninja (brew install ninja)")

if [ "${#missing[@]}" -gt 0 ]; then
    echo "Missing required build tools:" >&2
    for item in "${missing[@]}"; do
        echo "  - ${item}" >&2
    done
    exit 1
fi

if [ ! -f "/opt/homebrew/lib/libMoltenVK.dylib" ] && [ ! -f "/usr/local/lib/libMoltenVK.dylib" ] && [ -z "${VULKAN_SDK:-}" ]; then
    echo "Warning: MoltenVK / vulkan-loader not found in Homebrew or VULKAN_SDK." >&2
    echo "         Install with: brew install molten-vk vulkan-loader" >&2
fi

clang++ --version | head -n 1

echo "[2/3] Ensuring DXC shader compiler (libdxcompiler.dylib)..."
./scripts/fetch_dxc_macos.sh >/dev/null

echo "[3/3] Configuring & building (${PRESET})..."
cmake --preset "${PRESET}"
cmake --build "${OUT}"

echo ""
echo "  007: Nightfire built successfully!"
echo "  Executable: ${OUT}/nightfire"
echo ""
if [ -f "assets/default.xbe" ] && [ -f "assets/Driving.xbe" ]; then
    echo "  Game code was precompiled alongside the runtime."
else
    echo "  Drop your legally acquired Nightfire .iso or extracted game files into ./assets/"
    echo "  then run: ./${OUT}/nightfire"
    echo "  The first launch will compile the game code natively for your Mac."
fi
echo ""
