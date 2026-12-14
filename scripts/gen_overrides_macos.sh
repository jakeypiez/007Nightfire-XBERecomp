#!/bin/sh
# Generates a C preprocessor header listing every host-overridden sub_* symbol
# exported by lib<target>Runtime.dylib so Mach-O game code dylibs leave those
# symbols undefined and bind directly to the runtime via two-level namespace.
set -eu
if [ "$#" -ne 2 ]; then
    echo "Usage: $0 <runtime.dylib> <out_overrides.h>" >&2
    exit 1
fi
dylib="$1"
out="$2"
tmp="${out}.tmp"
mkdir -p "$(dirname "$out")"
{
    echo "/* Auto-generated from $(basename "$dylib") — do not edit */"
    nm -gU --defined-only "$dylib" | awk '$2 == "T" && $3 ~ /^_sub_/ { print "#define X86_OVR_" substr($3, 2) " 1" }' | sort -u
} > "$tmp"
mv "$tmp" "$out"
