#!/usr/bin/env bash
# Build Bloodborne 1.09 unlock payloads (v3) with modern sdk-nxg.
# usage: build.sh [out-dir]   (default: ./dist)
# Requires PS5_PAYLOAD_SDK pointing at an installed sdk-nxg tree.
#
# Link order matters: prospero-clang puts crt1.o LAST, so _start lands
# at a non-zero address (main at 0). The proven BrowserPS5 boot.elf has
# _start at 0x0 with entry==0x0. So we compile to .o and link manually
# with crt1.o FIRST (same libs prospero-clang would add: -lc -lkernel_web
# -lSceLibcInternal -lSceNet) plus -lSceSystemService for the v2+
# foreground-app detection (sceSystemServiceGetAppIdOfRunningBigApp).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
out="${1:-$here/../dist}"
sdk="${PS5_PAYLOAD_SDK:-}"
if [ -z "$sdk" ] || [ ! -x "$sdk/bin/prospero-clang" ]; then
  echo "error: PS5_PAYLOAD_SDK must point at an installed sdk-nxg tree" >&2
  echo "  git clone --depth 1 https://github.com/ps-payload-dev/sdk-nxg" >&2
  echo "  NO_SETENV=1 make -C sdk-nxg ps5 clean install DESTDIR=\$PS5_PAYLOAD_SDK" >&2
  exit 1
fi
[ -f "$sdk/target/lib/crt1.o" ] || { echo "error: $sdk/target/lib/crt1.o missing" >&2; exit 1; }
mkdir -p "$out"
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
build_one() {
  name="$1"; shift
  echo "build: $name"
  "$sdk/bin/prospero-clang" -O2 -Wall "$@" -c -o "$tmp/$name.o" "$here/bb_unlock.c"
  "$sdk/bin/prospero-lld" --sysroot="$sdk" -o "$out/$name" \
    -L"$sdk/target/lib" -L"$sdk/target/user/homebrew/lib" \
    "$sdk/target/lib/crt1.o" "$tmp/$name.o" \
    -lc -lkernel_web -lSceLibcInternal -lSceNet -lSceSystemService
  if [ -x "$sdk/bin/prospero-strip" ]; then "$sdk/bin/prospero-strip" "$out/$name" || true; fi
  entry="$(python3 -c "
import struct,sys
d=open(sys.argv[1],'rb').read(64)
print(hex(struct.unpack_from('<Q',d,24)[0]))
" "$out/$name")"
  [ "$entry" = "0x0" ] || { echo "error: $name entry $entry != 0x0 (crt1 link order broken)" >&2; exit 1; }
  bytes="$(stat -c%s "$out/$name")"
  [ "$bytes" -lt 120000 ] || { echo "error: $name is $bytes bytes (>=120000, too large for 14.23 elfldr)" >&2; exit 1; }
  echo "  ok: $name entry=0x0 bytes=$bytes"
}
# v3 variants:
#  bb_unlock.elf       fps-only safe test (Lance table only) — try FIRST
#  bb_unlock_full.elf  full native (preamble+fps+extras, native res)
#  bb_unlock_2k.elf    full + Kyo 1440p (PS4 Pro mode patch)
#  bb_unlock_1080p.elf fps + 1920x1080 two-word
build_one bb_unlock.elf       -DBB_RES_MODE=0
build_one bb_unlock_full.elf  -DBB_RES_MODE=1
build_one bb_unlock_2k.elf    -DBB_RES_MODE=2 -DBB_RES_W=2560 -DBB_RES_H=1440
build_one bb_unlock_1080p.elf -DBB_RES_MODE=3 -DBB_RES_W=1920 -DBB_RES_H=1080
(cd "$out" && sha256sum bb_unlock.elf bb_unlock_full.elf bb_unlock_2k.elf bb_unlock_1080p.elf > SHA256SUMS.txt)
ls -lh "$out"
