#!/bin/sh
# Rebuild the precompiled QuickJS + writ_codemode static archive used by package.blood.
#
# Blood's native object cache does not reliably hit for this package's c_sources (the 5 QuickJS
# TUs were recompiled inside every build's link stage, costing ~4-5s per build). Keeping the C
# objects in one static archive makes warm builds ~0.6s. Re-run this after updating the vendored
# quickjs sources or when changing target OS/arch:
#   ./plugins/codemode/build-vendor-lib.sh [target-triple]
# Default target matches the workspace's arm64 macOS deployment target; on another host pass its
# Blood target triple (e.g. x86_64-unknown-linux-gnu).
set -eu
ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"

CC="${BLOOD_CC:-${CC:-clang}}"
TARGET="${1:-arm64-apple-macosx15.0}"
OUT="vendor/lib/libwrit_codemode.a"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

mkdir -p vendor/lib
# clang -c with multiple inputs writes objects into the current directory; compile there.
(
    cd "$TMP"
    "$CC" -c -Oz -fno-asynchronous-unwind-tables -fno-unwind-tables \
        -std=c11 -D_GNU_SOURCE \
        -Wno-unused-function -Wno-sign-compare -Wno-missing-field-initializers \
        -I"$ROOT/vendor/quickjs" --target="$TARGET" \
        "$ROOT/writ_codemode.c" \
        "$ROOT/vendor/quickjs/quickjs.c" \
        "$ROOT/vendor/quickjs/dtoa.c" \
        "$ROOT/vendor/quickjs/libregexp.c" \
        "$ROOT/vendor/quickjs/libunicode.c"
    rm -f "$ROOT/$OUT"
    ar rcs "$ROOT/$OUT" writ_codemode.o quickjs.o dtoa.o libregexp.o libunicode.o
)
echo "built $OUT ($(ls -lh "$OUT" | awk '{print $5}'))"
