#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 gfgerard and the Gyro4All contributors
# Additional permissions under GNU GPL version 3 section 7: see COPYING.md

# Downloads and splats the MSVC CRT and Windows SDK into third_party/xwin for cross-compiling
# Windows targets with clang-cl and lld-link on Linux. Idempotent: skips when crt/ already exists.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
XWIN_DIR="$ROOT/third_party/xwin"
XWIN_CACHE="$ROOT/third_party/.xwin-cache"
XWIN_ARCH="${XWIN_ARCH:-x86_64}"

if [ -d "$XWIN_DIR/crt" ]; then
    echo "have xwin sysroot: $XWIN_DIR"
    exit 0
fi

command -v xwin >/dev/null || {
    echo "xwin not found on PATH; install xwin to fetch the MSVC CRT and Windows SDK on Linux" >&2
    exit 1
}

mkdir -p "$ROOT/third_party"
xwin --accept-license --cache-dir "$XWIN_CACHE" --arch "$XWIN_ARCH" splat --output "$XWIN_DIR"
echo "xwin sysroot ready: $XWIN_DIR"
