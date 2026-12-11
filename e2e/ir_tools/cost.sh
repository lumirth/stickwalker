#!/bin/sh
# Census of CPU0's cost per reading, by function, in the dark, room light and
# daylight (136-byte packet at 80 uA). Builds the cost firmware and leaves a
# normal one behind. Usage: e2e/ir_tools/cost.sh [SIGS] [AMBS]
root=$(cd "$(dirname "$0")/../.." && pwd)
sigs=${1:-80}; ambs=${2:-"1.5 20 160"}
cd "$root" || exit 1
touch main/CMakeLists.txt
IR_COST_BUILD=1 tools/build.sh --no-package > "${IR_LOCAL:-$root/e2e/local/ir}/build-cost.log" 2>&1 || { echo "cost build failed"; exit 1; }
for a in $ambs; do
    echo "== amb $a"
    HEADROOM_DRAW=0 HEADROOM_BLOCKS=1 HEADROOM_SIGS=$sigs HEADROOM_AMB=$a e2e/target/release/ir_verify --sweeps-only 2>&1 |
        grep -E "work:|CPU0 [0-9]+ insns|^ +[0-9.]+ insns/obs|CPU0-priced headroom" | head -${COST_LINES:-10} | cut -c1-140
done
touch main/CMakeLists.txt
tools/build.sh --no-package > "${IR_LOCAL:-$root/e2e/local/ir}/build-normal.log" 2>&1 || echo "normal build failed"
