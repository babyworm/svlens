"""Replay USB link startup through the pinned dividers, clocks and reset controls."""

import argparse
import csv
import hashlib
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
HW = ROOT / ".ot-src/hw"
PRIM = HW / "ip/prim/rtl"
GEN = ROOT / "filelists/generated/top_earlgrey"
MODES = ("run", "usb_off", "sys_off", "reset", "ip_off")


def compile_rtl(work):
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        if hashlib.sha256((ROOT / name).read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected RTL {name}")
    # Only domain constants are used in rstmgr_ctrl. The second import is unused.
    pkg = (HW / "top_earlgrey/ip/rstmgr/rtl/autogen/rstmgr_pkg.sv").read_text()
    local = pkg[:pkg.index("  // positions of software controllable reset bits")]
    (work / "params.sv").write_text(local + "endpackage\npackage rstmgr_reg_pkg; endpackage\n")

    link = [GEN / "prim_flop.sv", GEN / "prim_flop_2sync.sv", PRIM / "prim_filter.sv",
            HW / "ip/usbdev/rtl/usbdev_linkstate.sv", HERE / "link.sv"]
    clocks = [GEN / f"prim_clock_{name}.sv" for name in ("buf", "inv", "mux2", "gating")]
    clocks += [PRIM / f"prim_{name}.sv" for name in ("clock_div", "clock_gating_sync", "subreg_arb", "subreg")]
    cmd = ["iverilog", "-g2012", "-s", "replay", "-DSYNTHESIS", "-DDIRECT", "-I", PRIM,
           "-o", "sim", "params.sv", *link, *clocks, HW / "ip/rstmgr/rtl/rstmgr_ctrl.sv",
           ROOT / "hold_usb_startup/usb_startup.sv", HERE / "gates.sv", HERE / "replay.sv"]
    subprocess.run(cmd, cwd=work, check=True, timeout=30)
    return link


def prove(work, link):
    # Step 1 resets the design. Step 2 observes the reset state.
    script = [f"read_verilog -sv -DSYNTHESIS -I{PRIM} " + " ".join(map(str, link)),
              "prep -top link_check -flatten", "async2sync", "opt_clean"]
    for edge in (8, 9, 10):
        script.append(f"sat -seq {edge+2} -set-def-inputs -set rst_n 1 -set-at 1 rst_n 0 "
                      f"-prove after{edge} 1 -prove-skip {edge+1} -verify")
    (work / "link.ys").write_text("\n".join(script) + "\n")
    log = work / "link.log"
    with log.open("w") as f:
        subprocess.run(["yosys", "-Q", "-s", "link.ys"], cwd=work, check=True,
                       stdout=f, stderr=subprocess.STDOUT, timeout=30)
    if log.read_text().count("SAT proof finished - no model found: SUCCESS!") != 3:
        raise ValueError("Missing USB source proof")
    print("Verified the original link word at USB 8 and 9 and its nonzero predicate at USB 10.")


def verify(row, phase, text):
    mode = row["control"]
    delay, high = int(row["delay"]), int(row["high"])
    events = {name: [] for name in ("P", "RU", "RS", "U", "S", "F")}
    for line in text.splitlines():
        name, *fields = line.split()
        if name in events:
            events[name].append(tuple(map(int, fields)))

    def expect(name, values):
        if events[name] != values:
            raise ValueError(f"{row['name']} phase {phase} {name}: {events[name]} != {values}")

    # P is the rising system source reset. Leaf reset clocks are ungated.
    base = events["P"][0][0]
    expect("P", [(base, 0 if mode == "ip_off" else 3, {"usb_off": 1, "sys_off": 2}.get(mode, 3),
                  int(mode != "reset"))])
    expect("RU", [] if mode == "reset" else [(base + phase + 16,)])
    expect("RS", [(base + 64,)])
    pu, ps, nu, ns, rise = (int(row[k]) for k in ("passed_u", "passed_s", "active_u", "active_s", "rise_u"))

    def link(n):
        return int(rise != 0 and rise <= n < rise + high)

    expect("U", [(base + phase + (n + 1) * 16, n, int(delay < n <= delay + high), link(n + 1), link(n))
                 for n in range(1, nu + 1)])
    first = second = 0
    captures = []
    for n in range(1, ns + 1):
        seen = 2 * n + 2 if nu else 0
        captures.append((base + (n + 2) * 32, n, seen, link(seen), first, second))
        first, second = link(seen), first
    expect("S", captures)
    expect("F", [(base + 368, 23, pu, ps, nu, ns, link(nu))])
    changed = "NA"
    if len(events["S"]) >= 4:
        _, _, _, data, held, _ = events["S"][3]
        changed = str(int(data != held))
    if changed != row["changed_s4"]:
        raise ValueError(f"Unexpected fourth sample in {row['name']}")
    return base, changed


def run(work, retain):
    work.mkdir(parents=True, exist_ok=True)
    prove(work, compile_rtl(work))
    with (HERE / "expected.csv").open() as f:
        rows = list(csv.DictReader(f))
    if len(rows) != 9 or len({r["name"] for r in rows}) != 9:
        raise ValueError("Incomplete gate controls")
    with (work / "observed.csv").open("w") as f:
        writer = csv.writer(f)
        writer.writerow(("name", "phase", "source_release", "changed_s4"))
        for row in rows:
            cmd = ["vvp", "sim", "+n=" + row["high"], "+d=" + row["delay"],
                   "+m=" + str(MODES.index(row["control"]))]
            for phase in range(1, 16):
                dump = retain and phase == 5
                text = subprocess.check_output(cmd + [f"+p={phase}"] + (["+vcd"] if dump else []),
                                               cwd=work, text=True, timeout=10)
                if dump:
                    (work / "trace.vcd").replace(work / (row["name"] + ".vcd"))
                    (work / (row["name"] + ".log")).write_text(text)
                writer.writerow((row["name"], phase, *verify(row, phase, text)))
    print("Verified nine controls over 15 noncoincident phase offsets each.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, help="Retain replay logs and phase-5 VCDs")
    args = parser.parse_args()
    if args.output:
        run(args.output.resolve(), True)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            run(Path(tmp), False)
