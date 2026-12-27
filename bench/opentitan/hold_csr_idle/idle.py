"""Prove one-edge preservation of Earlgrey prim_subreg banks under local CSR idle."""
import argparse
import csv
import hashlib
import json
import sys
import tempfile
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys


def require(value, reason):
    if not value:
        raise ValueError(reason)


def extract(top, drivers, ip):
    scope = f"u_{ip}.u_reg."
    nets = {name.removeprefix(scope): net["bits"] for name, net in top["netnames"].items()
            if name.startswith(scope)}

    def local(bit, target):
        seen = set()
        while bit != target and bit not in seen and drivers.get(bit):
            seen.add(bit)
            _, cell, lane = drivers[bit]
            if cell["type"] != "$buf":
                return False
            bit = cell["connections"]["A"][lane]
        return bit == target

    soft, hardware = [], []
    for name in sorted(nets):
        if not name.startswith("u_") or name.count(".") != 1 or not name.endswith(".q"):
            continue
        bits = nets[name]
        _, ff, _ = drivers[bits[0]]
        if ff["type"] == "$buf":  # prim_subreg_ext wires have no storage.
            continue
        pins = ff["connections"]
        require(ff["type"] == "$aldff" and "prim_subreg.sv:" in ff["attributes"]["src"]
                and pins["Q"] == bits and len(pins["D"]) == len(bits)
                and all(b in ("0", "1") for b in pins["AD"]) and len(pins["AD"]) == len(bits)
                and int(ff["parameters"]["CLK_POLARITY"], 2) == 1
                and int(ff["parameters"]["ALOAD_POLARITY"], 2) == 0
                and local(pins["CLK"][0], nets["clk_i"][0])
                and local(pins["ALOAD"][0], nets["rst_ni"][0]), f"Unexpected FF {scope}{name}")
        prefix = name[:-1]
        # Group candidates by the hardware port. The SAT miter checks actual
        # write enables and next values for every member of both groups.
        group = soft if local(nets[prefix + "de"][0], "0") else hardware
        group.append((name, pins))

    inputs = {key: nets[key] for key in ("reg_we", "reg_addr", "reg_wdata", "reg_error", "hw2reg")}
    inputs["q"] = []
    outputs = {"d": [], "ad": [], "we": [], "wr_en": []}
    rows = []
    for name, pins in soft + hardware:
        lo = len(inputs["q"])
        inputs["q"].extend(pins["Q"])
        outputs["d"].extend(pins["D"])
        outputs["ad"].extend(pins["AD"])
        for key in ("we", "wr_en"):
            outputs[key].extend(nets[name[:-1] + key])
        held = len(rows) < len(soft)
        rows.append({"ip": ip, "source": f"{TOP}.{scope}{name}", "lo": lo, "width": len(pins["Q"]),
                     "idle": "held" if held else "open", "integrated": "held" if held else "unchecked"})

    cut = [x for word in inputs.values() for x in word]
    require(len(set(cut)) == len(cut) and all(isinstance(b, int) for b in cut), "Aliased or constant input")
    cells, extra = cone(drivers, set(cut), [b for word in outputs.values() for b in word], None)
    require(not extra, "Additional state in CSR cone")
    return module(cells, inputs, outputs), rows


def prove(out, ip, dut, rows):
    out.mkdir(exist_ok=True)
    (out / "csr.json").write_text(json.dumps({"modules": {"csr": dut}}))
    widths = {k: len(port["bits"]) for k, port in dut["ports"].items()}
    soft = [r for r in rows if r["idle"] == "held"]
    sw_bits = sum(r["width"] for r in soft)
    params = {"WIDTH": widths["q"], "BANKS": len(rows), "SW_BITS": sw_bits, "SW_BANKS": len(soft),
              "AW": widths["reg_addr"], "HW": widths["hw2reg"]}
    require(widths["reg_wdata"] == 32 and widths["we"] == widths["wr_en"] == len(rows), "CSR pin width")
    defines = " ".join(f"-D {k}={v}" for k, v in params.items())
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    commands = [
        "read_json csr.json",
        f"read_verilog -sv {defines} miter.sv",
        "hierarchy -check -top miter",
        "flatten",
        "opt -full",
        "check -assert",
        "sat -set-def-inputs -set reg_we 0 -set rst_ni 1 -verify -prove sw_change 0",
        ("sat -set-def-inputs -set reg_we 0 -set rst_ni 1 -set hw_change 1 "
         "-show hw_change -show hw2reg -show q -show updated -dump_json hardware.json"),
        "sat -set-def-inputs -set reg_we 0 -set reset_change 1 -show rst_ni -show q -show updated -dump_json reset.json",
    ]
    # Without the idle constraint the real decoder must allow a whole
    # filter word (or USB ISO field) to change together at one address.
    words = 8 if ip == "spi_device" else 1
    for word in range(words):
        prefix = f".u_cmd_filter_{word}_" if ip == "spi_device" else ".u_iso_iso_"
        lanes = [r["lo"] for r in soft if prefix in r["source"] and r["width"] == 1]
        count = 32 if ip == "spi_device" else 12
        require(len(lanes) == count and lanes == list(range(lanes[0], lanes[0] + count)), prefix)
        commands.append(
            f"sat -set-def-inputs -set rst_ni 1 -set changed[{lanes[-1]}:{lanes[0]}] {count}'b{'1' * count} "
            f"-show reg_we -show reg_addr -show reg_wdata -show q -show updated -dump_json write_{word}.json"
        )
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 1
            and log.count("SAT solving finished - model found:") == words + 2,
            f"Missing idle proof or write, reset or hardware witness in {ip}")


def prove_feedback(top, drivers, row, bank, out):
    """Keep the hardware path to the first pre-edge flops above hw2reg."""
    out.mkdir(exist_ok=True)
    root = f"u_{row['ip']}.u_reg."
    field = row["source"].removeprefix(TOP + "." + root).removesuffix("q")
    require(row["idle"] == "open", f"Expected hardware port for {field}")

    def reg(name):
        return top["netnames"][root + name]["bits"]

    inputs = {name: reg(name) for name in ("reg_we", "reg_addr", "reg_wdata", "reg_error")}
    inputs["q"] = reg(field + "q")
    outputs = {
        "d": drivers[inputs["q"][0]][1]["connections"]["D"],
        "wr_en": reg(field + "wr_en"),
        "de": reg(field + "de"),
    }
    if bank == "rxerr":
        outputs["test_we"] = reg("u_intr_test_rxerr.qe")
        outputs["event_rx"] = top["netnames"]["u_spi_device.intr_fwm_rxerr"]["bits"]
    cut = {b for word in inputs.values() for b in word}
    cells, state = cone(drivers, cut, [b for word in outputs.values() for b in word], None)
    inputs["state"] = sorted(state)
    (out / "feedback.json").write_text(json.dumps({"modules": {"feedback": module(cells, inputs, outputs)}}))
    rules = ["read_json feedback.json", "hierarchy -check -top feedback", "check -assert"]
    if bank == "rxerr":
        require(state == set(top["netnames"]["u_spi_device.fwm_rxerr_q"]["bits"]), "Unexpected RXERR state")
        for old in (0, 1):
            rules.append(f"sat -set-def-inputs -set reg_we 0 -set q {old} -verify -prove d {old} "
                         "-prove wr_en 0 -prove de 0 -prove test_we 0 -prove event_rx 0")
        rules.append("sat -set-def-inputs -set q 0 -set d 1 -show-inputs -show-outputs -dump_json test.json")
    else:
        # SPI events set a sticky flag. A USB device-clear pulse clears the address.
        change = "-set q 1 -set d 0" if bank == "device_address" else "-set q 0 -set d 1"
        rules.append(f"sat -set-def-inputs -set reg_we 0 {change} -show-inputs -show-outputs -dump_json event.json")
    yosys(out, "prove", "\n".join(rules) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == (2 if bank == "rxerr" else 0)
            and log.count("SAT solving finished - model found:") == 1, f"Missing feedback evidence for {bank}")
    row["integrated"] = "held" if bank == "rxerr" else "open"


def check(top, out):
    drivers = index(top)
    rows = []
    for ip in ("spi_device", "usbdev"):
        dut, fields = extract(top, drivers, ip)
        prove(out / ip, ip, dut, fields)
        rows.extend(fields)
    for row in rows:
        name = row["source"]
        if name.startswith(f"{TOP}.u_spi_device.u_reg.u_intr_state_"):
            bank = name.split("u_intr_state_")[1].removesuffix(".q")
        elif name == f"{TOP}.u_usbdev.u_reg.u_usbctrl_device_address.q":
            bank = "device_address"
        else:
            continue
        prove_feedback(top, drivers, row, bank, out / bank)
    with (out / "csr_idle.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]), lineterminator="\n")
        w.writeheader()
        w.writerows(rows)
    return rows


def generate(out):
    out.mkdir(parents=True, exist_ok=True)
    (out / "csr_idle.csv").unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        (path,) = [Path(name) for name in files if name.endswith("/" + suffix)]
        require(hashlib.sha256(path.read_bytes()).hexdigest() == digest, f"Unexpected RTL {suffix}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        (work / "earlgrey.f").write_text(FILELIST.read_text())
        yosys(work, "elab", f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
              "flatten\nwrite_json -noscopeinfo net.json\n")
        top = json.loads((work / "net.json").read_bytes())["modules"][TOP]
    return check(top, out)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    rows = generate(cli.parse_args().output)
    print(Counter((r["ip"], r["idle"]) for r in rows))
