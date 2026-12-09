#!/bin/zsh
# Prepare another firmware version for the report card: a worktree of REF with this
# tree's e2e suite laid over its own, sharing the toolchain (.deps) and the emulator
# (build/esp32sim). Builds REF's firmware and the suite against REF's decoder.
# The overlay is for ir_verify only: journeys need the tree's own e2e/ (git checkout
# HEAD -- e2e in the worktree), since its trace replay compiles that tree's decoder.
# Usage: e2e/ir_tools/tree.sh REF NAME   ->  e2e/local/trees/NAME
set -e
root=$(cd "$(dirname "$0")/../.." && pwd)
ref=$1; name=$2
dir=$root/e2e/local/trees/$name
if [ ! -d "$dir" ]; then
    git -C "$root" worktree add --detach "$dir" "$ref"
fi
rsync -a --delete --exclude target --exclude local --exclude __pycache__ "$root/e2e/" "$dir/e2e/"
ln -sfn "$root/.deps" "$dir/.deps"
mkdir -p "$dir/build"
ln -sfn "$root/build/esp32sim" "$dir/build/esp32sim"
log=$root/e2e/local/ir/tree-$name.log
mkdir -p "$(dirname "$log")"
(cd "$dir" && tools/build.sh --no-package) > "$log" 2>&1 || { tail -20 "$log"; echo "firmware build failed: $log"; exit 1; }
(cd "$dir/e2e" && cargo build --release --bin ir_verify) >> "$log" 2>&1 || { grep -E "^error" -A8 "$log" | head -40; echo "suite build failed: $log"; exit 1; }
echo "ready: $dir"
