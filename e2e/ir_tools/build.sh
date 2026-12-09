#!/bin/sh
# Build the host replay tool against the working tree's decoder.
# Usage: e2e/ir_tools/build.sh [-dbg]   (-dbg adds -DIR_REFINE_DEBUG)
root=$(cd "$(dirname "$0")/../.." && pwd)
out=${IR_LOCAL:-$root/e2e/local/ir}
mkdir -p "$out"
name=ir_capture; extra=
[ "$1" = "-dbg" ] && { name=ir_capture_dbg; extra=-DIR_REFINE_DEBUG; }
cd "$root" && exec cc -O2 -g -w $extra -I main/infrared -I pokewalker/include -DCALIBRATION_SAMPLES=4096u \
    -DIR_DECODER_TRACE=ir_replay_trace -DIR_LATTICE_TRACE=ir_replay_lattice -DIR_DECODER_COST=ir_replay_cost \
    -o "$out/$name" e2e/ir_tools/ir_capture.c main/infrared/infrared_decoder.c main/infrared/ir_physics.c
