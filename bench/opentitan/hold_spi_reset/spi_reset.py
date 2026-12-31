"""Identify Earlgrey endpoint banks held in asynchronous reset by the external CSB pad."""
import argparse
import csv
import hashlib
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

SPI = "u_spi_device."
# Some source-level reports use the write process scope for the array.
ARRAYS = {
    SPI + "u_fwmode.u_rx_fifo.g_storage_mux.storage": SPI + "u_fwmode.u_rx_fifo.storage",
    SPI + "u_readcmd.u_fifo.gen_normal_fifo.gen_depth_gt1.storage": SPI + "u_readcmd.u_fifo.gen_normal_fifo.storage",
    **{SPI + f"u_memory_2p.u_mem.mem[{port}_addr_i]": SPI + "u_memory_2p.u_mem.mem" for port in ("a", "b")},
}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def extract(top, pairs):
    drivers = index(top)

    def bits(name):
        return top["netnames"][name]["bits"]

    def root(bit):
        seen = set()
        while drivers.get(bit):
            _, c, lane = drivers[bit]
            if c["type"] != "$buf":
                break
            require(bit not in seen, "Loop in reset aliases")
            seen.add(bit)
            bit = c["connections"]["A"][lane]
        return bit

    other_controls = ("rst_txfifo_n", "rst_rxfifo_n", "sram_rst_n")
    controls = [SPI + k for k in ("rst_spi_n", "rst_ni", *other_controls)]
    controls.extend(("u_rv_plic.rst_ni", "u_pinmux_aon.rst_aon_ni"))
    aliases = {root(bits(path)[0]): path.removeprefix(SPI) for path in controls}
    require(len(aliases) == len(controls), "Unexpected common reset root")
    forced, other, banks = [], [], {}
    for name in sorted({endpoint for pair in pairs for endpoint in pair}):
        path = name.removeprefix(TOP + ".")
        path = ARRAYS.get(path, path)
        if path in top["memories"]:
            banks[name] = ("memory", top["memories"][path]["width"], "")
            continue
        word = bits(path)
        groups, values = set(), []
        for bit in word:
            _, c, lane = drivers[root(bit)]
            pins = c["connections"]
            if c["type"] == "$dff":
                groups.add("no_async_load")
                continue
            require(c["type"] == "$aldff" and not int(c["parameters"]["ALOAD_POLARITY"], 2), name)
            pin, = pins["ALOAD"]
            label = aliases[root(pin)]
            groups.add(label)
            if label == "rst_spi_n":
                require(pins["AD"][lane] in ("0", "1"), "Dynamic reset value at " + name)
                forced.append(pin)
                values.append(pins["AD"][lane])
            else:
                other.append(pin)
        require(len(groups) == 1, "Mixed reset bank at " + name)
        banks[name] = (groups.pop(), len(word), "".join(reversed(values)))

    inputs = {"csb": bits("dio_in_i")[12:13], "scan": bits("scanmode_i"), "scan_rst": bits("scan_rst_ni"),
              "rst": bits(SPI + "rst_ni"), "plic_rst": bits("u_rv_plic.rst_ni"),
              "aon_rst": bits("u_pinmux_aon.rst_aon_ni")}
    outputs = {"csb_pin": bits(SPI + "cio_csb_i"), "forced": forced, "other": sorted(set(other))}
    for name in (*other_controls, "spi_mode"):
        outputs[name] = bits(SPI + name)
    cut = {b for word in inputs.values() for b in word}
    require(len(cut) == sum(map(len, inputs.values())) and all(isinstance(b, int) for b in cut), "Unexpected input")
    cells, state = cone(drivers, cut, [b for word in outputs.values() for b in word], None)
    inputs["free_state"] = sorted(state)
    return module(cells, inputs, outputs), banks


def prove(out, dut):
    (out / "reset.json").write_text(json.dumps({"modules": {"dut": dut}}))

    def ones(signal):
        width = len(dut["ports"][signal]["bits"])
        return f"{width}'b{'1' * width}"

    show = "-show-inputs -show-outputs -dump_json"
    commands = [
        "read_json reset.json",
        "hierarchy -check -top dut",
        "check -assert",
        "opt -full",
        "sat -set-def-inputs -set scan 5 -set csb 1 -verify -prove csb_pin 1 -prove forced 0",
        f"sat -set-def-inputs -set scan 5 -set csb 1 -set other {ones('other')} {show} live.json",
        f"sat -set-def-inputs -set scan 5 -set csb 0 -set forced {ones('forced')} {show} selected.json",
        f"sat -set-def-inputs -set scan 10 -set csb 1 -set forced {ones('forced')} {show} scan.json",
    ]
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 1
            and log.count("SAT solving finished - model found:") == 3, "Missing proof or witness")


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    (out / "results.csv").unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        (path,) = [Path(file) for file in files if file.endswith("/" + suffix)]
        require(hashlib.sha256(path.read_bytes()).hexdigest() == digest, f"Unexpected RTL {suffix}")
    with (HERE / "cases.csv").open() as f:
        pairs = [(row["source"], row["dest"]) for row in csv.DictReader(f)]
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        if net is None:
            work = Path(tmp)
            (work / "earlgrey.f").write_text(FILELIST.read_text())
            yosys(work, "elab", f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
                  "flatten\nwrite_json -noscopeinfo net.json\n")
            net = work / "net.json"
        dut, banks = extract(json.loads(net.read_bytes())["modules"][TOP], pairs)
    prove(out, dut)
    with (out / "banks.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("bank", "reset", "width", "value"))
        for name, row in banks.items():
            writer.writerow((name, *row))
    with (out / "results.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("source", "dest", "result"))
        for src, dest in pairs:
            left, right = banks[src][0] == "rst_spi_n", banks[dest][0] == "rst_spi_n"
            writer.writerow((src, dest, "both" if left and right else "source" if left else "dest" if right else "neither"))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted flattened Yosys JSON from the same checkout")
    args = cli.parse_args()
    run(args.output, args.net)
