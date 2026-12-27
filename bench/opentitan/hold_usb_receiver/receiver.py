"""Check USB endpoint FF influence with and without a CSR reset history."""
import argparse
import csv
import hashlib
import json
import re
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

USB = "u_usbdev."
SOURCES = {"event_q": "event_link_reset_q",
           **{f"{ep}_ep": f"usbdev_impl.u_usb_fs_nb_pe.u_usb_fs_nb_{ep}_pe.{ep}_ep_current_o"
              for ep in ("in", "out")}}
DESTS = [f"u_reg.u_stall_stall_{ep}.q" for ep in range(12)] + [
    f"u_reg.u_configin_{ep}_{field}_{ep}.q" for field in ("rdy", "pend") for ep in range(12)]


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][USB + name]["bits"]

    def root(bit):
        seen = set()
        while drivers.get(bit):
            _, c, lane = drivers[bit]
            if c["type"] != "$buf":
                break
            require(bit not in seen, "Loop in pin aliases")
            seen.add(bit)
            bit = c["connections"]["A"][lane]
        return bit

    def storage(name, width, clock, reset):
        word = bits(name)
        _, cell, _ = drivers[word[0]]
        pins, params = cell["connections"], cell["parameters"]
        require(cell["type"] == "$aldff" and pins["Q"] == word and len(word) == width
                and int(params["CLK_POLARITY"], 2) == 1 and int(params["ALOAD_POLARITY"], 2) == 0
                and root(pins["CLK"][0]) == root(bits(clock)[0])
                and root(pins["ALOAD"][0]) == root(bits(reset)[0]), "Unexpected FF " + name)
        return pins

    require(root(bits("rst_ni")[0]) == root(top["netnames"]["u_rv_timer.rst_ni"]["bits"][0]),
            "Unexpected USB CSR reset domain")
    inputs = {key: bits("u_reg." + key) for key in ("reg_we", "reg_addr", "reg_wdata", "reg_error")}
    for name in ("event_link_reset", "setup_received", "set_sent"):
        inputs[name] = bits(name)
    for key, name in SOURCES.items():
        inputs[key] = storage(name, 1 if key == "event_q" else 4, "clk_usb_48mhz_i", "rst_usb_48mhz_ni")["Q"]
    inputs["q"], d = [], []
    # Base case at the asynchronous load. D is the step on every
    # subsequent rising edge, with unrelated event controls left free.
    for name in DESTS:
        pins = storage(name, 1, "clk_i", "rst_ni")
        require(pins["AD"] == ["0"], "Receiver does not reset to zero: " + name)
        inputs["q"].extend(pins["Q"])
        d.extend(pins["D"])
    require(len(inputs["reg_wdata"]) == 32 and all(len(word) == 1 for name, word in inputs.items()
            if name not in {"reg_addr", "reg_wdata", "in_ep", "out_ep", "q"}), "Control width")
    cut = [b for word in inputs.values() for b in word]
    require(len(set(cut)) == len(cut) and all(isinstance(b, int) for b in cut), "Aliased or constant input")
    cells, state = cone(drivers, set(cut), d, None)
    require(not state, "Unmodeled state in USB receiver cone")
    return module(cells, inputs, {"d": d})


def prove(out, dut):
    (out / "receiver.json").write_text(json.dumps({"modules": {"dut": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    width = len(dut["ports"]["reg_addr"]["bits"])
    show = "-show-inputs -show-outputs -dump_json"
    commands = [
        "read_json receiver.json",
        f"read_verilog -sv -D AW={width} miter.sv",
        "hierarchy -check -top miter",
        "flatten",
        "check -assert",
        "opt -full",
        "sat -set-def-inputs -set reg_we 0 -set q 0 -verify -prove d 0",
        f"sat -set-def-inputs -set q 0 -set d[11:0] 4095 {show} write.json",
        f"sat -set-def-inputs -set reg_we 0 -set q 36'h000fff000 -set d[35:24] 4095 {show} pend.json",
    ]
    pairs = []
    for selector, (port, source) in enumerate(SOURCES.items()):
        for lane, dest in enumerate(DESTS):
            path = out / f"{port}_{lane}.json"
            path.unlink(missing_ok=True)
            # A valid endpoint witness must exist whenever arbitrary
            # four-bit endpoint IDs could make this receiver sensitive.
            check = f"sat -set-def-inputs -set reg_we 0 -set select {selector} -set changed[{lane}] 1"
            commands.extend((check, f"{check} -set valid 1 {show} {path.name}"))
            pairs.append((port, lane, f"{TOP}.{USB}{source}", f"{TOP}.{USB}{dest}"))
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    results = re.findall(r"SAT solving finished - (model found|no model found)", log)
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 1
            and len(results) == 2 + 2 * len(pairs) and results[:2] == ["model found"] * 2,
            "Missing induction proof, negative control or influence check")
    require(results[2::2] == results[3::2], "Influence depends on an unimplemented endpoint ID")
    with (out / "results.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("port", "lane", "source", "dest", "free_start", "from_reset"))
        for pair, result in zip(pairs, results[3::2], strict=True):
            writer.writerow((*pair, "sensitive" if result == "model found" else "independent", "receiver_zero"))


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    (out / "results.csv").unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        (path,) = [Path(file) for file in files if file.endswith("/" + suffix)]
        require(hashlib.sha256(path.read_bytes()).hexdigest() == digest, f"Unexpected RTL {suffix}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        if net is None:
            work = Path(tmp)
            (work / "earlgrey.f").write_text(FILELIST.read_text())
            yosys(work, "elab", f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
                  "flatten\nwrite_json -noscopeinfo net.json\n")
            net = work / "net.json"
        dut = extract(json.loads(net.read_bytes())["modules"][TOP])
    prove(out, dut)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted flattened Yosys JSON from the same checkout")
    args = cli.parse_args()
    run(args.output, args.net)
