"""Check USB mixed samples and offset data-hold in the output directory of usb_link.py."""

import argparse
import csv
import json
from pathlib import Path

if __package__:
    from .usb_link import HERE, require, timeline, yosys
else:
    from usb_link import HERE, require, timeline, yosys


def check_trace(trace, steps):
    before = [1] * (steps - 2)
    require(trace["link_q"] == before + [2, 2] and trace["link_d"] == before[:-1] + [2, 2, 2],
            "Expected the powered-to-suspended edge")
    require(len(trace["take_new"]) == steps, "Wrong sample count")
    # Only the two low bits change on 001 -> 010.
    mixed = 0b001 ^ (0b011 & trace["take_new"][-3])
    require(mixed in (0, 3), "Expected a mixed status")
    require(trace["stage1"] == before + [mixed, 2] and trace["stage2"] == before + [1, mixed],
            "Wrong synchronizer history")
    require(trace["mixed"] == [0] * (steps - 1) + [1], "Unexpected sample time")


def check_offset(trace):
    require(trace["sys_before_usb"] == [1, 0, 1, 0, 1, 0] and trace["link_q"] == [1, 1, 2, 2, 2, 2],
            "Wrong clock order or source transition")
    require(trace["late_capture"] == trace["changed_capture"] == [0, 0, 1, 0, 0, 0],
            "Expected a data-hold violation only at the second system sample")
    # The first system edge copies an unconstrained stage 1 into stage 2.
    first = trace["stage1"][0]
    require(trace["stage1"][1:] == [1, 1, 2, 2, 2] and trace["stage2"][1:] == [first, first, 1, 1, 2],
            "Wrong two-stage delivery after an offset sample")


def run(out):
    # These suffixes depend on the counter induction and the lane
    # aliases already checked during generation of the timing cone.
    labels = out / "depth.csv"
    labels.unlink(missing_ok=True)
    for name in ("depth51", "depth3", "offset"):
        for ext in ("json", "vcd"):
            (out / f"{name}.{ext}").unlink(missing_ok=True)
    for filename in ("status.csv", "powered.csv", "timing.sv"):
        require((out / filename).read_bytes() == (HERE / filename).read_bytes(), f"Unexpected {filename}")
    timing = json.loads((out / "timing.json").read_bytes())["modules"]["timing_dut"]
    width = len(timing["ports"]["free_bits"]["bits"])
    (out / "depth.sv").write_bytes((HERE / "depth.sv").read_bytes())

    def setup(top):
        return ["read_json timing.json", f"read_verilog -sv -D FREE_BITS={width} timing.sv depth.sv",
                f"prep -top {top} -flatten", "setundef -anyseq", "opt -full", "check -assert"]

    commands = setup("depth")
    prefix = ("sat -set-def-inputs -set-init-def -set vbus 1 -set-at 1 counting 1 -set-at 1 timer_q 3000 "
              "-set-init stage1 1 -set-init stage2 1 -set-init old1 1 -set-init old2 1 -prove mixed 0")
    rows = []
    for ns, steps in ((0, 51), (48, 3)):
        test = f"{prefix} -set-at 1 ns_q {ns}"
        commands += [f"{test} -seq {steps - 1} -verify",
                     (f"{test} -seq {steps} -falsify -show stage1,stage2,take_new,mixed,link_q,link_d "
                      f"-dump_json depth{steps}.json -dump_vcd depth{steps}.vcd")]
        rows += [(3000, ns, steps - 1, "independent", "no_mix_in_prefix", ""),
                 (3000, ns, steps, "independent", "mixed", f"depth{steps}.vcd")]
        if ns == 0:
            commands.append(f"{test} -seq {steps} -set coherent 1 -verify")
            rows.append((3000, ns, steps, "coherent", "no_mix_in_prefix", ""))
    yosys(out, "depth", "\n".join(commands) + "\n")
    for steps in (51, 3):
        signals = json.loads((out / f"depth{steps}.json").read_bytes())["signal"]
        check_trace({s["name"]: timeline(s) for s in signals
                     if s["name"] in ("stage1", "stage2", "take_new", "mixed", "link_q", "link_d")}, steps)
        require((out / f"depth{steps}.vcd").stat().st_size > 0, "Missing status waveform")
    # Keep both receiving FFs arbitrary. Prove the late sample and
    # eventual delivery separately, then check a non-vacuous trace.
    test = ("sat -set-def-inputs -set-init-def -set vbus 1 -set-at 1 counting 1 "
            "-set-at 1 timer_q 3000 -set-at 1 ns_q 47")
    names = ("link_q", "stage1", "stage2", "sys_before_usb", "late_capture", "changed_capture")
    commands = setup("offset") + [
        f"{test} -seq 3 -prove-skip 2 -prove late_capture 1 -prove changed_capture 1 -verify",
        f"{test} -seq 6 -prove-skip 5 -prove stage2 2 -verify",
        f"{test} -seq 6 -show {','.join(names)} -dump_json offset.json -dump_vcd offset.vcd",
    ]
    yosys(out, "offset", "\n".join(commands) + "\n")
    signals = json.loads((out / "offset.json").read_bytes())["signal"]
    check_offset({s["name"]: timeline(s) for s in signals if s["name"] in names})
    require((out / "offset.vcd").stat().st_size > 0, "Missing offset waveform")
    rows += [(3000, 47, 3, "sys_before_odd_usb", "local_data_hold_violated", "offset.vcd"),
             (3000, 47, 6, "sys_before_odd_usb", "stage2_010", "offset.vcd")]
    with labels.open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(["timer_q", "ns_q", "steps", "sampling", "result", "wave"])
        writer.writerows(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True, help="existing usb_link.py output directory")
    run(parser.parse_args().output)
