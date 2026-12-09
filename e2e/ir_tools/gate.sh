#!/bin/zsh
# The fast gate: build ir_verify (stop on a build failure), run the host sections
# (real captures, bootstrap, quiet false bytes), and optionally a fleet subset.
# Usage: e2e/ir_tools/gate.sh ["fleet label regex"]
root=$(cd "$(dirname "$0")/../.." && pwd)
out=${IR_LOCAL:-$root/e2e/local/ir}
mkdir -p "$out"
cd "$root/e2e"
if ! cargo build --release --bin ir_verify > "$out/cargo.log" 2>&1; then grep -E "error" "$out/cargo.log" | head; echo BUILD FAILED; exit 1; fi
cd "$root"
e2e/ir_tools/build.sh >/dev/null 2>&1
HOST_ONLY=1 e2e/target/release/ir_verify 2>&1 | grep -E "FAIL|HOST"
[ -n "$1" ] && IR_ONLY="$1" e2e/target/release/ir_verify 2>&1 | grep -E "TIER1 FAIL|=== 4" | cut -c1-120
exit 0
