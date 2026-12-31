"""Prove Earlgrey IRQ mask retention after reset with live hardware events."""

import argparse
import csv
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys
from bench.opentitan.hold_plic import plic


def require(ok, message):
    if not ok:
        raise ValueError(message)


def extract(top):
    # ID 0 is reserved. IDs 65 through 70 use combinational SPI interrupts.
    routes = [r for r in plic.extract(top) if 1 <= r["plic_id"] <= 64 or 71 <= r["plic_id"] <= 151]
    require([r["plic_id"] for r in routes] == [*range(1, 65), *range(71, 152)], "Unexpected PLIC routes")
    drivers = index(top)
    nets = {k: v["bits"] for k, v in top["netnames"].items()}
    enables = {tuple(v): k for k, v in nets.items() if ".u_intr_enable" in k and k.endswith(".q")}

    def stem(bit):
        seen = set()
        while drivers.get(bit):
            _, cell, lane = drivers[bit]
            if cell["type"] != "$buf":
                break
            require(bit not in seen, "Buffer loop")
            seen.add(bit)
            bit = cell["connections"]["A"][lane]
        return bit

    def net(name):
        return [stem(bit) for bit in nets[name]]

    def ff(q, ip, rtl):
        _, cell, lane = drivers[q[0]]
        pins, params = cell["connections"], cell["parameters"]
        require(cell["type"] == "$aldff" and lane == 0 and pins["Q"] == q
                and len(pins["D"]) == len(pins["AD"]) == len(q)
                and rtl + ":" in cell["attributes"]["src"]
                and int(params["CLK_POLARITY"], 2) == 1 and int(params["ALOAD_POLARITY"], 2) == 0
                and [stem(b) for b in pins["ALOAD"]] == net(ip + ".rst_ni")
                and [stem(b) for b in pins["CLK"]] == net(ip + ".clk_i"),
                f"Unexpected clock, reset or FF in {ip}")
        return pins

    inputs = {"enable_q": [], "irq_q": [], "state_q": [], "reg_we": []}
    outputs = {"enable_d": [], "irq_d": [], "enable_ad": [], "irq_ad": [], "write_lane": []}
    csr, rows = set(), []
    timer = None
    for offset, r in enumerate(routes):
        if r["source_bit"] != 0:
            continue
        source = r["source"].removeprefix(TOP + ".")
        ip = source.split(".")[0]
        prefix = source.removesuffix(".gen_flop_intr_output.intr_o")
        irq = net(prefix + ".intr_o")
        state = net(prefix + ".reg2hw_intr_state_q_i")
        enable = net(prefix + ".reg2hw_intr_enable_q_i")
        name = enables[tuple(enable)]
        bank = name.split(".u_intr_enable")[0]
        require(bank.startswith(ip + ".") and len(irq) == len(enable) == len(state), f"Unexpected mask for {source}")
        for i in range(len(irq)):
            lane = routes[offset + i]
            require(lane["source"] == r["source"] and lane["source_bit"] == i and lane["logic"] == "wire",
                    f"Unexpected IRQ lane for {source}")
        for key, q, rtl in (("enable", enable, "prim_subreg.sv"), ("irq", irq, "prim_intr_hw.sv")):
            pins = ff(q, ip, rtl)
            inputs[key + "_q"].extend(q)
            outputs[key + "_d"].extend(pins["D"])
            outputs[key + "_ad"].extend(pins["AD"])
        inputs["state_q"].extend(state)
        we, = nets[bank + ".reg_we"]
        outputs["write_lane"].extend([we] * len(irq))
        if we not in inputs["reg_we"]:
            inputs["reg_we"].append(we)
            for suffix in ("reg_addr", "reg_error", "reg_wdata"):
                csr.update(nets[bank + "." + suffix])
        if ip == "u_rv_timer":
            require(enable == net(ip + ".intr_timer_en") and len(enable) == 1, "Wrong timer mask")
            timer = offset
        rows.append({
            "source": r["source"], "enable": TOP + "." + name,
            "first_id": r["plic_id"], "width": len(irq),
            "rst_ni": TOP + "." + ip + ".rst_ni", "reg_we": TOP + "." + bank + ".reg_we",
        })

    require(len(rows) == 114 and timer is not None and len(inputs["reg_we"]) == 18, "Incomplete IRQ population")
    require(all(len(bits) == 145 for bits in outputs.values()), "Incomplete FF banks")
    cut = [b for bits in inputs.values() for b in bits]
    require(len(set(cut)) == len(cut) and not csr.intersection(cut), "Aliased inputs")
    cells, other = cone(drivers, csr.union(cut), outputs["irq_d"] + outputs["enable_d"], None)
    require(not other, "Unexpected register outside the interrupt masks")
    inputs["csr"] = sorted(csr)
    return module(cells, inputs, outputs), rows, timer


def prove(out, dut, rows, timer):
    (out / "dut.json").write_text(json.dumps({"modules": {"irq_dut": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    width = len(dut["ports"]["csr"]["bits"])
    for name in ("configured", "write"):
        (out / f"{name}.json").unlink(missing_ok=True)
    yosys(out, "prove", f"""read_json dut.json
read_verilog -sv -D CSR={width} -D TIMER={timer} miter.sv
hierarchy -check -top miter
flatten
setundef -anyseq
opt -full
check -assert
sat -set-def-inputs -set rst_ni 0 -prove clear 1 -verify
sat -set-def-inputs -set rst_ni 1 -prove masked 1 -verify
sat -set-def-inputs -set rst_ni 1 -set reg_we 0 -set irq_q 0 -set all_high 1 -show-inputs -show-outputs -dump_json configured.json
sat -set-def-inputs -set rst_ni 1 -set enable_q 0 -set irq_q 0 -set enable_next -1 -show-inputs -show-outputs -dump_json write.json
""")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 2
            and log.count("SAT solving finished - model found:") == 2, "Incomplete proofs or negative controls")
    with (out / "irq_reset.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, [*rows[0], "base", "step"], lineterminator="\n")
        writer.writeheader()
        for row in rows:
            writer.writerow(dict(row, base="proven", step="proven"))


def generate(out):
    out.mkdir(parents=True, exist_ok=True)
    (out / "irq_reset.csv").unlink(missing_ok=True)
    plic.gateway_source(FILELIST)
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        (work / "earlgrey.f").write_text(FILELIST.read_text())
        yosys(work, "elab", f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
              "flatten\nwrite_json -noscopeinfo net.json\n")
        dut, rows, timer = extract(json.loads((work / "net.json").read_bytes())["modules"][TOP])
    prove(out, dut, rows, timer)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    dest = cli.parse_args().output
    generate(dest)
    print(f"Verified 114 IRQ sources and 145 lanes in {dest / 'irq_reset.csv'}")
