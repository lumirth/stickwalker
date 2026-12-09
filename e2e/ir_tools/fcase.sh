#!/bin/zsh
# Dump one fleet case, replay it through the host decoder, show the first byte that differs.
# Usage: e2e/ir_tools/fcase.sh "<fleet label>" name
root=$(cd "$(dirname "$0")/../.." && pwd)
out=${IR_LOCAL:-$root/e2e/local/ir}
mkdir -p "$out/fleet"
cd "$root"
IR_ONLY="$1" IR_DUMP=$out/fleet/$2.txt e2e/target/release/ir_verify > /dev/null 2>&1
python3 e2e/ir_tools/dump2far.py $out/fleet/$2.txt $out/fleet/$2.far > $out/fleet/$2.want
$out/ir_capture -f $out/fleet/$2.far | grep BYTE | awk '{print $2}' | tr '\n' ' ' > $out/fleet/$2.got
python3 - $out/fleet/$2 <<'PY'
import sys
b=sys.argv[1]
want=open(b+'.want').read().split('\n')[0].split()[1:]
got=open(b+'.got').read().split()
print('got', len(got), 'want>=', len(want))
for i,(g,w) in enumerate(zip(got,want)):
    if g!=w: print('first diff at', i, 'got', got[max(0,i-2):i+4], 'want', want[max(0,i-2):i+4]); break
else: print('prefix ok')
PY
