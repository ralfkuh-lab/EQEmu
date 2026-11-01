#!/bin/bash
# Build and run reopen_test.cpp under AddressSanitizer against a scratch MariaDB. Needs a built libcommon.a (container paths).
#   ROOT=/home/eqemu/code/wt-xxx tests/dbcore/run_reopen.sh host port user password schema
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=${ROOT:-$(cd "$HERE/../.." && pwd)}
BUILD=${BUILD:-$ROOT/build}; VCPKG=${VCPKG:-/home/eqemu/code/build/vcpkg_installed/x64-linux}
OUT=$BUILD/dbcore_reopen; mkdir -p "$OUT"
clang++ -std=c++20 -O1 -g -fsanitize=address -fno-omit-frame-pointer -Wno-everything -I"$ROOT" -I"$ROOT/submodules/websocketpp" -isystem "$VCPKG/include" -isystem "$VCPKG/include/mysql" \
	"$HERE/reopen_test.cpp" "${DBCORE_CPP:-$ROOT/common/dbcore.cpp}" "$BUILD/bin/libcommon.a" \
	"$VCPKG/lib/libuv.a" "$VCPKG/lib/libmariadbclient.a" "$VCPKG/lib/libssl.a" "$VCPKG/lib/libcrypto.a" "$VCPKG/lib/libsodium.a" "$VCPKG/lib/libfmt.a" "$VCPKG/lib/libz.a" \
	-luuid -lrt -lpthread -ldl -o "$OUT/reopen_test" 2> "$OUT/compile.log" || { head -40 "$OUT/compile.log" >&2; exit 3; }
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
# on some kernels AddressSanitizer itself can fail to initialise under ASLR (exit 139 before main): retry that only
for i in 1 2 3 4 5; do "$OUT/reopen_test" "$@" && exit 0; rc=$?; [ $rc = 139 ] || exit $rc; done; exit 139
