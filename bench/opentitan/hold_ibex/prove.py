"""Prove local CSR data independence on the pinned Earlgrey Ibex RTL."""

import argparse
import csv
import hashlib
import json
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
RTL = HERE.parent / ".ot-src"
SOURCE = "top_earlgrey.u_rv_timer.gen_harts[0].u_intr_hw.gen_flop_intr_output.intr_o"
CSR = "top_earlgrey.u_rv_core_ibex.u_core.u_ibex_core.cs_registers_i."
PARAMS = (
    "-G DataIndTiming=1 -G DummyInstructions=1 -G ICache=1 -G MHPMCounterWidth=32 "
    "-G RV32M=ibex_pkg::RV32MSingleCycle -G PMPEnable=1 -G PMPNumRegions=16 -G DbgTriggerEn=1"
)


def targets():
    for i in range(16):
        base = f"g_pmp_registers.g_pmp_csrs[{i}]."
        yield (
            base + "u_pmp_cfg_csr.rdata_q",
            "g_pmp_registers.pmp_cfg_we",
            i,
            0x3A0 + i // 4,
        )
        yield (
            base + "u_pmp_addr_csr.rdata_q",
            "g_pmp_registers.pmp_addr_we",
            i,
            0x3B0 + i,
        )
    for name, address in (("control", 0x7A1), ("value", 0x7A2)):
        base = "gen_trigger_regs.g_dbg_tmatch_reg[0]."
        yield (
            base + f"u_tmatch_{name}_csr.rdata_q",
            f"gen_trigger_regs.tmatch_{name}_we",
            0,
            address,
        )


def miter(out):
    design = json.loads((out / "rtl.json").read_bytes())
    module = design["modules"]["ibex_cs_registers"]

    def bits(name):
        return module["netnames"][name]["bits"]

    # Both copies share all environment inputs and the same arbitrary Q values.
    shared = []
    for name, port in module["ports"].items():
        if port["direction"] == "input" and name not in ("irq_timer_i", "rst_ni"):
            shared.extend(port["bits"])
    state, reset, drivers = [], [], {}
    for name, cell in list(module["cells"].items()):
        pins = cell["connections"]
        if cell["type"] == "$anyseq":
            shared.extend(pins["Y"])
        elif cell["type"] == "$aldff":
            params = cell["parameters"]
            if not (
                pins["CLK"] == bits("clk_i")
                and int(params["CLK_POLARITY"], 2) == 1
                and pins["ALOAD"] == bits("rst_ni")
                and int(params["ALOAD_POLARITY"], 2) == 0
            ):
                raise ValueError(f"Unexpected clock or reset on {name}")
            state.extend(pins["Q"])
            reset.extend(pins["AD"])
            drivers[tuple(pins["Q"])] = pins
        else:
            continue
        del module["cells"][name]
    if len(drivers) != 65 or len(set(state)) != 1441 or set(reset) - {"0", "1"}:
        raise ValueError("Unexpected Ibex CSR state layout")

    enables, data, expected, changed, rows = [], [], [], [], []
    for name, enable, index, address in targets():
        pins = drivers[tuple(bits(name))]
        d = pins["D"]
        if set(pins["AD"]) != {"0"}:
            raise ValueError(f"Nonzero reset value for {name}")
        changed.append(f"(|d0[{len(data)} +: {len(d)}])")
        enables.append(bits(enable)[index])
        data.extend(d)
        expected.append(f"(addr == 12'h{address:03x})")
        rows.append([SOURCE, CSR + name, f"0x{address:03x}", len(d), "independent"])
    outputs = {
        "d": data,
        "we": enables,
        "w": bits("csr_wdata_int"),
        "irq": bits("irq_pending_o"),
        "addr": bits("csr_addr_i"),
        "issue": bits("csr_access_i")
        + bits("csr_op_en_i")
        + bits("debug_mode_i")
        + bits("csr_op_i")
        + bits("csr_wdata_i"),
    }
    inputs = {
        "shared": shared,
        "state": state,
        "timer": bits("irq_timer_i"),
        "rst_n": bits("rst_ni"),
    }
    module["ports"] = {
        name: {"direction": direction, "bits": bus}
        for direction, ports in (("input", inputs), ("output", outputs))
        for name, bus in ports.items()
    }
    (out / "cut.json").write_text(json.dumps(design))
    (out / "miter.v").write_text(f"""module miter(
  input [{len(shared) - 1}:0] shared, input [{len(state) - 1}:0] state,
  output mismatch, rmw, irq, command, output [11:0] addr);
wire [{len(data) - 1}:0] d0,d1;
wire [33:0] we0,we1;
wire [31:0] w0,w1;
wire [36:0] issue;
wire pending0,pending1;
ibex_cs_registers left(.shared(shared),.state(state),.timer(1'b0),.rst_n(1'b1),
    .d(d0),.we(we0),.w(w0),.irq(pending0),.addr(addr),.issue(issue));
ibex_cs_registers right(.shared(shared),.state(state),.timer(1'b1),.rst_n(1'b1),
    .d(d1),.we(we1),.w(w1),.irq(pending1));
wire [33:0] select = {{{", ".join(reversed(expected))}}};
wire [33:0] changed = {{{", ".join(reversed(changed))}}};
wire post_reset = state == {len(reset)}'b{"".join(reversed(reset))};
assign command = post_reset && issue == {{32'h04040404,2'd2,3'b111}};
assign mismatch = d0 != d1 || we0 != we1 || |(we0 & ~select)
                || ((w0 != w1) && addr != 12'h344)
                || (command && (we0 != select || changed != select));
assign rmw = w0[7] != w1[7];
assign irq = pending0 != pending1;
endmodule
""")
    return rows


def run(out, name, script):
    (out / f"{name}.ys").write_text(script)
    with (out / f"{name}.log").open("w") as log:
        subprocess.run(
            ["yosys", "-Q", "-m", "slang", "-s", f"{name}.ys"],
            cwd=out,
            stdout=log,
            stderr=subprocess.STDOUT,
            check=True,
            timeout=90,
        )


def prove(root, out):
    out.mkdir(parents=True, exist_ok=True)
    (out / "targets.csv").unlink(missing_ok=True)
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        if hashlib.sha256((root / name).read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected OpenTitan revision for {name}")
    sources = " ".join(
        f'"{root}/hw/vendor/lowrisc_ibex/rtl/ibex_{s}.sv"'
        for s in ("pkg", "csr", "counter", "cs_registers")
    )
    (out / "rtl.f").write_text(f'-I"{root}/hw/ip/prim/rtl" {sources}\n')
    run(
        out,
        "extract",
        f"""read_slang --top ibex_cs_registers --ignore-assertions {PARAMS} -f rtl.f
hierarchy -check -top ibex_cs_registers
proc; opt_clean; dffunmap; check -assert
setundef -anyseq
write_json rtl.json
""",
    )
    rows = miter(out)
    run(
        out,
        "check",
        """read_json cut.json
read_verilog miter.v
prep -top miter -flatten
opt -full; check -assert
sat -set-def-inputs -verify -prove mismatch 0
sat -set-def-inputs -set command 1 -set rmw 1 -show addr,rmw
sat -set-def-inputs -set irq 1 -show irq
""",
    )
    if (out / "check.log").read_text().count(
        "SAT solving finished - model found:"
    ) != 2:
        raise ValueError("Missing RMW or IRQ witness")
    with (out / "targets.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(
            ["source", "dest", "write_address", "bits", "fixed_edge_csr_data"]
        )
        writer.writerows(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--root", type=Path, default=RTL)
    args = parser.parse_args()
    prove(args.root.resolve(), args.out)
