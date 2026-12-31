"""Check Earlgrey TAP strap storage and its two JTAG reset cones."""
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

PIN = "u_pinmux_aon.u_pinmux_strap_sampling."
FSM = "u_pwrmgr_aon.i_fsm."
RESET = "u_rstmgr_aon.u_aon_sys_io_div4.u_sync_2.q_o"
TAP = PIN + "tap_strap_q"
TAPS = ("u_dm_top.dap.", "u_lc_ctrl.u_dmi_jtag.")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][name]["bits"]

    def ff(name):
        c = drivers[bits(name)[0]][1]
        p = c["connections"]
        require(c["type"] == "$aldff" and p["Q"] == bits(name)
                and not int(c["parameters"]["ALOAD_POLARITY"], 2), name)
        return p

    def cut(inputs, outputs):
        roots = [b for word in outputs.values() for b in word]
        inputs_flat = [b for word in inputs.values() for b in word]
        require(len(inputs_flat) == len(set(inputs_flat)) and all(isinstance(b, int) for b in inputs_flat),
                "Unexpected alias at the cut")
        cells, extra = cone(drivers, set(inputs_flat), roots, None)
        require(not extra, "Unexpected state in retained logic")
        return module(cells, inputs, outputs)

    def sync(which):
        return ff(PIN + f"u_prim_lc_sync_{which}.gen_flops.u_prim_flop_2sync.u_sync_2.q_o")["Q"]

    sample = ff(TAP)
    require(sample["AD"] == ["0", "0"] and sample["ALOAD"] == bits(PIN + "rst_ni")
            and sample["CLK"] == bits(PIN + "clk_i") and sample["D"] == bits(PIN + "tap_strap_d")
            and int(drivers[sample["Q"][0]][1]["parameters"]["CLK_POLARITY"], 2), "TAP selector FF")
    # DefaultTargetCfg uses pad zero for both straps and TRST.
    shared = {"q": sample["Q"], "debug": sync("rv"), "pad": bits("mio_in_i")[:1]}
    controls = dict(**shared, dft=sync("dft"), state=ff(FSM + "state_q")["Q"],
                    sampled=ff(FSM + "strap_sampled")["Q"], hold=bits("dft_hold_tap_sel_i"))
    outputs = {"d": sample["D"], "ad": sample["AD"], "strap": bits(PIN + "strap_en_i"),
               "continuous": bits(PIN + "dft_sampling_en")}
    sampling = cut(controls, outputs)

    # Verify the wire before splitting it for an intentionally broken control.
    scan, pin_scan = bits("scanmode_i"), bits(PIN + "scanmode_i")
    require(len(scan) == len(pin_scan) == 4, "Unexpected scan bus")
    for bit, target in zip(pin_scan, scan):
        seen = set()
        while bit != target:
            require(bit not in seen and drivers.get(bit), "Unresolved scan input")
            seen.add(bit)
            _, c, lane = drivers[bit]
            require(c["type"] == "$buf", "Pinmux scan input is not a direct alias")
            bit = c["connections"]["A"][lane]
    inputs = dict(**shared, root_rst=ff(RESET)["Q"], scan=scan, pin_scan=pin_scan, scan_rst=bits("scan_rst_ni"))
    # Discover actual active-low FF loads independently of the CDC report.
    endpoints, loads = [], []
    for prefix in TAPS:
        reset_pins = (bits(prefix + "trst_ni"), bits(prefix + "i_dmi_jtag_tap.trst_ni"))
        names = {}
        for name in top["netnames"]:
            if not name.startswith(prefix) or not bits(name):
                continue
            # The frontend splits dtmcs_q into several FFs with one reset.
            flops = [d[1] for bit in bits(name) if (d := drivers.get(bit)) and d[1]["type"] == "$aldff"]
            if len(flops) != len(bits(name)):
                continue
            reset = flops[0]["connections"]["ALOAD"]
            if reset in reset_pins:
                parent = name.rsplit(".", 1)[0]
                clock = parent + (".tck_n" if name.endswith((".td_o", ".tdo_oe_o")) else ".tck_i")
                require(all(c["connections"]["ALOAD"] == reset and c["connections"]["CLK"] == bits(clock)
                            and int(c["parameters"]["CLK_POLARITY"], 2)
                            and not int(c["parameters"]["ALOAD_POLARITY"], 2) for c in flops), name)
                names[name] = (clock, parent + ".trst_ni", reset[0])
        require(len(names) == 13, f"Expected 13 JTAG receivers in {prefix}, got {names}")
        for name in sorted(names):
            clock, reset_pin, load = names[name]
            endpoints.append((name, clock, reset_pin))
            loads.append(load)
    # The reset manager can clear the selector itself. Keep that path
    # separate from the two-copy miter, which holds the selector fixed.
    resets = cut({k: inputs[k] for k in ("root_rst", "scan", "scan_rst")},
                 {"rst_n": sample["ALOAD"], "pin_n": bits("u_pinmux_aon.rst_ni"),
                  "sys_n": bits("u_sysrst_ctrl_aon.rst_ni")})
    return {"sampling": sampling, "route": cut(inputs, {"loads": loads}), "resets": resets}, endpoints


def check(top, out):
    modules, endpoints = extract(top)
    (out / "cones.json").write_text(json.dumps({"modules": modules}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    sat = "sat -set-def-inputs"
    show = "-show-inputs -show-outputs -dump_json"
    functional = "-set scan 5 -set root_rst 1"
    idle = "-set strap 0 -set continuous 0"
    checks = {
        "strap": [
            "-set strap 0 -set continuous 0 -set rst_n 1 -verify -prove changed 0",
            "-set sampled 1 -set dft 5 -set rst_n 1 -verify -prove changed 0 -prove strap 0 -prove continuous 0",
            f"-set continuous 0 -set rst_n 1 -set q 0 -set changed 3 -set hold 0 -set dft 5 {show} boot.json",
            f"-set strap 0 -set rst_n 1 -set q 0 -set changed 3 -set state 8 -set sampled 1 {show} dft.json",
            f"-set strap 0 -set continuous 0 -set q 3 -set changed 3 -set dft 5 -set hold 0 {show} reset.json",
        ],
        "reset": [
            "-set split 0 -verify -prove delta 0",
            f"-set split 1 -set scan 5 -set q 2 -set delta 8191 {show} split_rv.json",
            f"-set split 1 -set scan 5 -set q 1 -set debug 5 -set delta {8191 << 13} {show} split_lc.json",
        ],
        "postreset": [
            "-set scan 5 -verify -prove alias_error 0",
            "-set scan 5 -set root_rst 0 -verify -prove updated 0 -prove next_loads 0",
            (f"-set scan 5 -set q 0 {idle} "
             "-verify -prove updated 0 -prove loads 0 -prove next_loads 0"),
            f"{functional} {idle} -set q 2 -set debug 10 -set dft 5 -set pad 1 {show} warm_rv.json",
            f"{functional} {idle} -set q 1 -set debug 5 -set dft 5 -set pad 1 {show} warm_lc.json",
            f"{functional} -set q 0 -set debug 5 -set dft 5 -set pad 1 -set strap 1 {show} boot_lc.json",
            f"{functional} -set q 0 -set debug 5 -set pad 1 -set strap 0 -set continuous 1 {show} dft_lc.json",
            f"-set scan 10 -set scan_rst 1 -set q 0 {idle} -set debug 5 -set dft 5 {show} scan_bypass.json",
        ],
    }
    for kind, rules in checks.items():
        head = ["read_json cones.json", "read_verilog -sv miter.sv", f"hierarchy -check -top {kind}_check",
                "flatten", "opt -full", "check -assert"]
        yosys(out, kind, "\n".join(head + [f"{sat} {rule}" for rule in rules]) + "\n")
        log = (out / f"{kind}.log").read_text()
        require(log.count("SAT proof finished - no model found: SUCCESS!") == sum("-verify" in r for r in rules)
                and log.count("SAT solving finished - model found:") == sum("-dump_json" in r for r in rules),
                f"Missing witness or proof for {kind}")
    with (out / "pairs.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("source", "dest", "check", "load_bit", "clock", "reset_n"))
        for source, label in ((TAP, "strap_idle"), (RESET, "reset_blocked")):
            for i, (name, clock, reset) in enumerate(endpoints):
                writer.writerow((f"{TOP}.{source}", f"{TOP}.{name}", label, i, f"{TOP}.{clock}", f"{TOP}.{reset}"))


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    (out / "pairs.csv").unlink(missing_ok=True)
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
        check(json.loads(net.read_bytes())["modules"][TOP], out)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted flattened Yosys JSON from the same checkout")
    args = cli.parse_args()
    run(args.output, args.net)
