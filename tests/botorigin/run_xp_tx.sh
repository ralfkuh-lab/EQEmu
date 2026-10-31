#!/bin/bash
# Build and run the transaction test against a scratch MariaDB (never the live one). Needs a built libcommon.a (container paths).
#   tests/botorigin/run_xp_tx.sh host port user password schema
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
BUILD=${BUILD:-$ROOT/build}; VCPKG=${VCPKG:-/home/eqemu/code/build/vcpkg_installed/x64-linux}
OUT=$BUILD/botorigin_tx; mkdir -p "$OUT"
clang++ -std=c++20 -O1 -g -Wno-everything -I"$ROOT" -I"$ROOT/submodules/websocketpp" -isystem "$VCPKG/include" -isystem "$VCPKG/include/mysql" \
	"$HERE/xp_tx_test.cpp" "$ROOT/zone/bot_origin_xp.cpp" "$ROOT/zone/experience.cpp" "$BUILD/bin/libcommon.a" \
	"$VCPKG/lib/libuv.a" "$VCPKG/lib/libmariadbclient.a" "$VCPKG/lib/libssl.a" "$VCPKG/lib/libcrypto.a" "$VCPKG/lib/libsodium.a" "$VCPKG/lib/libfmt.a" "$VCPKG/lib/libz.a" \
	-luuid -lrt -lpthread -ldl -o "$OUT/xp_tx_test" 2> "$OUT/compile.log" || { head -60 "$OUT/compile.log" >&2; exit 3; }
"$OUT/xp_tx_test" "$@"
