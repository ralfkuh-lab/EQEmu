#!/bin/bash
# Build and run the XP regression harness. Needs a built `common` (libcommon.a) and the vcpkg headers.
#   tests/xpcore/run.sh record|check   (default check)   BASELINE=<rev with the pre-refactor zone/exp.cpp>
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
BUILD=${BUILD:-$ROOT/build}; BASELINE=${BASELINE:-faf51c9f1}
BASELINE_SHA256=d1cf5722bede5f749e30081dbb05ed5ff9e14ebd153967488f1a88ae141f9597   # git show faf51c9f1:zone/exp.cpp
VCPKG=${VCPKG:-/home/eqemu/code/build/vcpkg_installed/x64-linux}
OUT=$BUILD/xpcore; mkdir -p "$OUT"
# (inside the container the worktree .git path is not valid: then reuse the file written on the host)
if git -C "$ROOT" show "$BASELINE:zone/exp.cpp" > "$OUT/exp_baseline.cpp.new" 2>/dev/null; then
	mv "$OUT/exp_baseline.cpp.new" "$OUT/exp_baseline.cpp"
else
	rm -f "$OUT/exp_baseline.cpp.new"
fi
echo "$BASELINE_SHA256  $OUT/exp_baseline.cpp" | sha256sum -c --quiet - || { echo "baseline exp.cpp is not $BASELINE" >&2; exit 2; }
python3 "$HERE/extract.py" "$OUT/exp_baseline.cpp" ScaleAAXPBasedOnCurrentAATotal,MaxBankedGroupLeadershipPoints,MaxBankedRaidLeadershipPoints,GetConLevelModifierPercent,Client::CalculateNormalizedAAExp,Client::CalculateStandardAAExp,Client::CalculateLeadershipExp,Client::CalculateExp,Client::AddEXP,Client::SetEXP,Client::SetLevel,Client::GetEXPForLevel,Client::GetRequiredAAExperience,Client::SetLeadershipEXP,Client::AddLeadershipEXP > "$OUT/legacy.inc"
python3 "$HERE/extract.py" "$ROOT/zone/exp.cpp" KillZoneContext,Client::GetExpProgression,Client::GetExpZoneContext,Client::GetExpLeadershipInput,Client::ApplyLeadershipOutcome,Client::AddEXP,Client::SetEXP,Client::SetLevel,Client::GetEXPForLevel,Client::GetRequiredAAExperience,Client::SetLeadershipEXP,Client::AddLeadershipEXP > "$OUT/modern.inc"
rm -f "$OUT/xp_regression.new"
if ! clang++ -std=c++20 -O1 -g -Wno-everything -I"$OUT" -I"$HERE" -I"$ROOT" -I"$ROOT/submodules/websocketpp" -isystem "$VCPKG/include" \
	"$HERE/harness.cpp" "${CORE:-$ROOT/zone/experience.cpp}" "$BUILD/bin/libcommon.a" \
	"$VCPKG/lib/libuv.a" "$VCPKG/lib/libmariadbclient.a" "$VCPKG/lib/libssl.a" "$VCPKG/lib/libcrypto.a" "$VCPKG/lib/libsodium.a" "$VCPKG/lib/libfmt.a" "$VCPKG/lib/libz.a" \
	-luuid -lrt -lpthread -ldl -o "$OUT/xp_regression.new" > "$OUT/compile.log" 2>&1; then
	head -60 "$OUT/compile.log" >&2; echo "harness build FAILED (full log: $OUT/compile.log)" >&2; exit 3
fi
mv "$OUT/xp_regression.new" "$OUT/xp_regression"
"$OUT/xp_regression" "${1:-check}" "$HERE/golden.txt" ${COUNT:-}
