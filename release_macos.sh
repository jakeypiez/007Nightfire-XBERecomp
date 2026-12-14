#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

OUT="out/build/macos-release"
ARCH="$(uname -m)"
STAGE="${OUT}/release/007Nightfire-XBERecomp-macOS-${ARCH}"
APP="${STAGE}/007 Nightfire.app"
MACOS="${APP}/Contents/MacOS"
ZIP="007Nightfire-XBERecomp-macOS-${ARCH}.zip"

if [ ! -x "${OUT}/nightfire" ] || [ ! -f "${OUT}/libnightfireRuntime.dylib" ] || [ ! -f "${OUT}/libdrivingRuntime.dylib" ]; then
    ./build.sh
fi

find_lib() {
    local name="$1"
    for dir in \
        "${VULKAN_SDK:+${VULKAN_SDK}/lib}" \
        "/opt/homebrew/lib" \
        "/usr/local/lib" \
        "${OUT}"; do
        if [ -n "$dir" ] && [ -f "${dir}/${name}" ]; then
            echo "${dir}/${name}"
            return 0
        fi
    done
    return 1
}

VK_LOADER="$(find_lib libvulkan.1.dylib)" || {
    echo "Error: libvulkan.1.dylib not found. Install with: brew install vulkan-loader molten-vk" >&2
    exit 1
}
MOLTENVK="$(find_lib libMoltenVK.dylib)" || {
    echo "Error: libMoltenVK.dylib not found. Install with: brew install molten-vk" >&2
    exit 1
}
DXC="$(find_lib libdxcompiler.dylib)" || {
    echo "Error: libdxcompiler.dylib not found. Run ./scripts/fetch_dxc_macos.sh first." >&2
    exit 1
}

rm -rf "${STAGE}" "${ZIP}"
mkdir -p "${MACOS}" "${APP}/Contents/Resources" "${STAGE}/assets"

# Bundle macOS app icon if present
if [ -f "resources/macos/AppIcon.icns" ]; then
    cp -f "resources/macos/AppIcon.icns" "${APP}/Contents/Resources/AppIcon.icns"
fi

# Bundle executable, runtimes, shaders, and first-start compiler (excluding work/ and any game dylibs)
cp -f "${OUT}/nightfire" "${MACOS}/nightfire"
cp -f "${OUT}/libnightfireRuntime.dylib" "${MACOS}/libnightfireRuntime.dylib"
cp -f "${OUT}/libdrivingRuntime.dylib" "${MACOS}/libdrivingRuntime.dylib"
cp -f "${DXC}" "${MACOS}/libdxcompiler.dylib"
cp -f "${VK_LOADER}" "${MACOS}/libvulkan.1.dylib"
cp -f "${MOLTENVK}" "${MACOS}/libMoltenVK.dylib"

chmod u+w "${MACOS}/libvulkan.1.dylib" "${MACOS}/libMoltenVK.dylib" "${MACOS}/libdxcompiler.dylib"
install_name_tool -id "@rpath/libvulkan.1.dylib" "${MACOS}/libvulkan.1.dylib"
install_name_tool -id "@rpath/libMoltenVK.dylib" "${MACOS}/libMoltenVK.dylib"

cat > "${MACOS}/MoltenVK_icd.json" << 'EOF'
{
    "file_format_version" : "1.0.0",
    "ICD": {
        "library_path": "./libMoltenVK.dylib",
        "api_version" : "1.4.0",
        "is_portability_driver" : true
    }
}
EOF

# Copy compiler/ without compiler/work/
mkdir -p "${MACOS}/compiler"
rsync -a --exclude 'work' "${OUT}/compiler/" "${MACOS}/compiler/"
rsync -a "${OUT}/FSR/" "${MACOS}/FSR/"

cat > "${APP}/Contents/Info.plist" << 'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleDisplayName</key>
    <string>007 Nightfire</string>
    <key>CFBundleExecutable</key>
    <string>nightfire</string>
    <key>CFBundleIconFile</key>
    <string>AppIcon</string>
    <key>CFBundleIdentifier</key>
    <string>com.nightfire.xbercomp</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>007 Nightfire</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>1.0</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
</dict>
</plist>
EOF

cp -f "README.md" "${STAGE}/README.md"
if [ -f "sdk/THIRD_PARTY.txt" ]; then
    cp -f "sdk/THIRD_PARTY.txt" "${STAGE}/THIRD_PARTY.txt"
fi

# Ad-hoc sign the app bundle so Apple Silicon macOS runs it cleanly
codesign --force --deep --sign - "${APP}"

(cd "${OUT}/release" && zip -qry "${OLDPWD}/${ZIP}" "007Nightfire-XBERecomp-macOS-${ARCH}")

echo ""
echo "Packaged macOS release:"
echo "  App bundle: ${APP}"
echo "  Archive:    ${ZIP}"
echo ""
