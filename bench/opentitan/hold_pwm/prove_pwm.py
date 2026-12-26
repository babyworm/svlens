"""Check first-stage PWM capture against an independent field layout."""

import argparse
import csv
import hashlib
import re
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
RTL = HERE.parent / ".ot-src"
PWM = "top_earlgrey.u_pwm_aon."


def lanes():
    # Least significant field first, independent of the actual concatenations.
    yield "u_common_sync1", ["cfg.cntr_en", "cfg.dc_resn", "cfg.clk_div"]
    for i in range(6):
        yield (
            f"gen_chan_cdc[{i}].u_common_sync2",
            [
                f"blink_param[{i}].y",
                f"blink_param[{i}].x",
                f"duty_cycle[{i}].b",
                f"duty_cycle[{i}].a",
                f"pwm_param[{i}].blink_en",
                f"pwm_param[{i}].htbt_en",
                f"pwm_param[{i}].phase_delay",
                f"invert[{i}]",
                f"pwm_en[{i}]",
            ],
        )


def run(out):
    with (out / "check.log").open("w") as log:
        subprocess.run(
            ["yosys", "-Q", "-m", "slang", "-s", "check.ys"],
            cwd=out,
            check=True,
            stdout=log,
            stderr=subprocess.STDOUT,
            timeout=60,
        )


def prove(root, out):
    out.mkdir(parents=True, exist_ok=True)
    (out / "bits.csv").unlink(missing_ok=True)
    src = {}
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        data = (root / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Unexpected OpenTitan source {name}")
        src[Path(name).stem] = data.decode()
    (out / "LICENSE").write_text(src["LICENSE"])
    code = [
        "// Modified lowRISC OpenTitan ed044fc. Bind generic flops and cut bus at write ports. See LICENSE."
    ]
    for name in (
        "pwm_reg_pkg",
        "prim_subreg_arb",
        "prim_subreg",
        "prim_generic_flop",
        "prim_generic_flop_2sync",
        "pwm_cdc",
    ):
        code.append(
            src[name]
            .replace("module prim_generic_", "module prim_")
            .replace('`include "prim_assert.sv"', "")
        )
    ports = [
        "input clk_i, rst_ni, clk_core_i, rst_core_ni",
        "output mismatch, changed, full",
    ]
    cells = ["pwm_reg_pkg::pwm_reg2hw_t reg2hw;"]
    mapping = {}
    for block in re.findall(
        r"prim_subreg #\(.*?\n  \);", src["pwm_reg_top"], re.DOTALL
    ):
        width = int(re.search(r"\.DW\s*\((\d+)\)", block)[1])
        name = re.search(r"\) (u_\w+) \(", block)[1]
        field = re.search(r"\.q\s*\(reg2hw\.(\S+)\.q\s*\)", block)[1]
        mapping[field] = name, width
        ports.append("input " + re.search(r"\.we\s*\((\w+)\)", block)[1])
        ports.append(
            f"input [{width - 1}:0] " + re.search(r"\.wd\s*\((\w+)\)", block)[1]
        )
        cells.append(re.sub(r"\.qs\s*\(\w+\)", ".qs()", block))
    if len(mapping) != 58:
        raise ValueError("Unexpected PWM field count")
    code.append("module dut(" + ",\n".join(ports) + ");")
    code.extend(cells)
    code.append(
        "pwm_cdc cdc(.clk_core_i,.rst_core_ni,.reg2hw,.reg2hw_sync(),.clr_phase_cntr(),.clr_blink_cntr());"
    )
    captures, sources, rows = [], [], []
    for bank, fields in lanes():
        dest = bank + ".u_sync_1.q_o"
        captures.append("cdc." + dest)
        offset = 0
        for field in fields:
            name, width = mapping.pop(field)
            sources.append(name + ".q")
            for bit in range(width):
                rows.append(
                    [
                        PWM + "u_reg." + name + ".q",
                        bit,
                        PWM + "u_pwm_core.u_pwm_cdc." + dest,
                        offset + bit,
                        "direct",
                    ]
                )
            offset += width
    if set(mapping) != {"regen"} or len(rows) != 536:
        raise ValueError("Incomplete PWM bit mapping")
    code += [
        "logic [535:0] history;",
        "wire [535:0] launched = {" + ",".join(reversed(sources)) + "};",
        "wire [535:0] captured = {" + ",".join(reversed(captures)) + "};",
        "always_ff @(posedge clk_core_i) history <= launched;",
        "assign mismatch = history != captured;",
        "assign changed = (&launched) && !(|captured);",
        "assign full = &captured;",
        "endmodule",
    ]
    (out / "dut.sv").write_text("\n".join(code) + "\n")
    (out / "check.ys").write_text("""read_slang --top dut dut.sv
prep -top dut -flatten
async2sync; opt_clean; check -assert
sat -seq 2 -set rst_ni 1 -set rst_core_ni 1 -set-def-inputs -set-init-def -prove-skip 1 -verify -prove mismatch 0
sat -seq 2 -set rst_ni 1 -set rst_core_ni 1 -set-def-inputs -set-init-def -set-at 1 changed 1 -set-at 2 full 1 -show changed,full
""")
    run(out)
    if "SAT solving finished - model found:" not in (out / "check.log").read_text():
        raise ValueError("Missing all-bits-changing capture witness")
    with (out / "bits.csv").open("w") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["source", "source_bit", "dest", "dest_bit", "capture"])
        writer.writerows(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--root", type=Path, default=RTL)
    args = parser.parse_args()
    prove(args.root, args.out)
