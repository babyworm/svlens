#!/usr/bin/env bash
set -eu
here=$(cd "$(dirname "$0")" && pwd)
src="$here/../.ot-src"
(cd "$src" && sha256sum -c "$here/sources.sha256")
out=${1:?supply an output directory}
mkdir -p "$out"
cd "$out"
cat > timer.ys <<EOF
read_slang --top timer --single-unit $src/hw/ip/prim/rtl/prim_subreg_arb.sv $src/hw/ip/prim/rtl/prim_subreg.sv $src/hw/ip/prim/rtl/prim_intr_hw.sv $src/hw/ip/rv_timer/rtl/timer_core.sv $here/timer.sv
prep -top timer -flatten
async2sync
opt_clean
check -assert
sat -seq 4 -set-init-zero -set rst_ni 1 -set enable 0 -prove irq 0 -verify
sat -seq 3 -set-init-zero -set rst_ni 1 -set enable 1 -prove irq 0 -verify
sat -seq 4 -set-init-zero -set rst_ni 1 -set enable 1 -prove irq 0 -falsify -show-inputs -show-outputs -dump_vcd timer.vcd
EOF
yosys -Q -m slang -s timer.ys > timer.log
