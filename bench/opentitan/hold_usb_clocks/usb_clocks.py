"""Replay Earlgrey POR, clock and reset handshakes through real USB status FFs."""

import argparse
import csv
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_flash.flash import FILELIST, TOP, index, module, yosys
from bench.opentitan.hold_usb_clocks.usb_vcd import decode
from bench.opentitan.hold_usb_idle.usb_idle import require
from bench.opentitan.hold_usb_link.usb_link import LINK, STAGE2, STATUS

MANIFEST = "8a0fd597556b5a14bba156bf4a20abe60db2c9adc9a0440b74dbd5f55398918d"
CONTROLS = ("slow", "fast", "roots", "status", "reset_n", "fetch")
COUNTS = ("passed_u", "passed_s", "transitions", "capture_after_u", "late", "changed")
START = 3_120_221
WINDOW = 4800
SYS_PHASE = 350


def labels():
    with (HERE / "expected.csv").open() as f:
        yield from csv.DictReader(f)


def check_sources(filelist):
    # Preserve compilation order, defines and includes across checkout locations.
    manifest = hashlib.sha256()
    for line in filelist.splitlines():
        manifest.update((line.replace(str(HERE.parent) + "/", "") + "\n").encode())
        if line.startswith("/"):
            manifest.update(hashlib.sha256(Path(line).read_bytes()).digest())
    for name in ("top_earlgrey/data/autogen/top_earlgrey.gen.hjson", "ip/prim/rtl/prim_assert.sv",
                 "ip/prim/rtl/prim_assert_dummy_macros.svh"):
        manifest.update(hashlib.sha256((HERE.parent / ".ot-src/hw" / name).read_bytes()).digest())
    require(manifest.hexdigest() == MANIFEST, "Unexpected Earlgrey filelist, clock configuration or RTL")


def cone(top, pins, outputs):
    """Keep feedback, latches, entire registers and every USB memory write."""
    drivers = index(top)
    boundary = {b for bits in pins.values() for b in bits}
    todo = [b for bits in outputs.values() for b in bits]
    cells, seen = {}, set()
    memories = {k: v for k, v in top["memories"].items() if k.startswith("u_usbdev.")}
    for name, cell in top["cells"].items():
        # Write ports have no outputs and cannot be reached from a read port.
        if cell["type"].startswith(("$memwr", "$meminit")) and (
                cell["parameters"]["MEMID"].lstrip("\\") in memories):
            cells[name] = cell
            for bits in cell["connections"].values():
                todo.extend(bits)

    while todo:
        bit = todo.pop()
        if isinstance(bit, str) or bit in seen:
            continue
        seen.add(bit)
        if bit in boundary:
            continue
        driver = drivers.get(bit)
        if not driver:
            raise ValueError(f"Missing or ambiguous driver at bit {bit}")
        name, cell, lane = driver
        ports = cell["connections"]
        if cell["type"] in ("$buf", "$mux"):
            # Slang packs unrelated fields into one cell. Preserve selects.
            todo.append(ports["A"][lane])
            if cell["type"] == "$mux":
                todo.append(ports["B"][lane])
                todo.extend(ports["S"])
        elif name not in cells:
            for port, direction in cell["port_directions"].items():
                if direction == "input":
                    todo.extend(ports[port])
        cells[name] = cell

    for name, cell in cells.items():
        if cell["type"] in ("$buf", "$mux"):
            ports = cell["connections"]
            keep = [i for i, b in enumerate(ports["Y"]) if b in seen and b not in boundary]
            cells[name] = dict(cell, parameters={**cell["parameters"], "WIDTH": f"{len(keep):032b}"},
                               connections={p: v if p == "S" else [v[i] for i in keep]
                                            for p, v in ports.items()})
    require(all(seen.intersection(v) for v in pins.values()), "Unused boundary pin")
    return dict(module(cells, pins, outputs), memories=memories)


def extract(top):
    def net(name):
        return top["netnames"][name]["bits"]

    def group(prefix, names):
        return {name: net(prefix + name) for name in names.split()}

    p, c, r, u = "u_pwrmgr_aon.", "u_clkmgr_aon.", "u_rstmgr_aon.", "u_usbdev."
    pins = {
        **group("", "rst_ni scan_rst_ni scanmode_i ast_clk_byp_ack_i clk_usb_i clk_main_i "
                    "clk_io_i clk_aon_i pwrmgr_ast_rsp_i dio_in_i"),
        **group(p, "pwr_otp_i pwr_lc_i pwr_flash_i pwr_cpu_i rom_ctrl_i esc_rst_tx_i wakeups_i rstreqs_i"),
        "cpu_i": net(r + "cpu_i"), "pwr_tl": net(p + "tl_i"), "clk_tl": net(c + "tl_i"),
        "rst_tl": net(r + "tl_i"), "usb_tl": net(u + "tl_i"),
    }
    outputs = {
        "pwrmgr_ast_req_o": net("pwrmgr_ast_req_o"),
        **group(p, "rst_slow_ni slow_req_pwrup req_pwrup pwr_clk_o pwr_lc_o pwr_otp_o "
                   "low_power_o low_power_hint strap_o fetch_en_o"),
        "clk_fast": net(p + "clk_i"), "rst_fast_n": net(p + "rst_ni"),
        "fast_state": net(p + "i_fsm.state_q"), "slow_state": net(p + "i_slow_fsm.state_q"),
        **group(c, "clk_status clk_usb_en clk_io_div4_en clk_usb_peri_sw_en clk_io_div4_peri_sw_en "
                   "clk_main_en clk_io_en clk_io_div2_en"),
        **group(r, "rst_lc_src_n rst_sys_src_n"),
        "clk_sys": net(u + "clk_i"), "clk_usb": net(u + "clk_usb_48mhz_i"),
        "rst_sys_n": net(u + "rst_ni"), "rst_usb_n": net(u + "rst_usb_48mhz_ni"),
        "usb_we": net(u + "u_reg.reg_we"), "pwr_we": net(p + "u_reg.reg_we"),
        "clk_we": net(c + "u_reg.reg_we"), "link_reset": net(u + "usbdev_impl.link_reset_o"),
        "sof": net(u + "usbdev_impl.sof_valid"), "usb_mem_req": net(u + "u_memory_2p.u_mem.b_req_i"),
        "power": net(u + LINK + "filter_pwr_sense.stored_value_q"), "link_q": net(u + LINK + "link_state_q"),
        "first_q": net(u + STATUS)[11:14], "second_q": net(u + STAGE2)[11:14],
    }
    return cone(top, pins, outputs)


def compile_rtl(out):
    filelist = FILELIST.read_text()
    check_sources(filelist)
    with tempfile.TemporaryDirectory(dir=out) as temp:
        work = Path(temp)
        (work / "top.f").write_text(filelist)
        try:
            yosys(work, "elab", f"read_slang --top {TOP} --single-unit --ignore-assertions -F top.f\n"
                  "flatten\nwrite_json -noscopeinfo net.json\n")
            dut = extract(json.loads((work / "net.json").read_bytes())["modules"][TOP])
            (work / "dut.json").write_text(json.dumps({"modules": {"dut": dut}}))
            yosys(work, "reduce", "read_json dut.json\nhierarchy -top dut\nproc\nopt_clean\n"
                  "techmap t:$bwmux\ncheck -assert\nwrite_verilog -noattr dut.v\n")
        finally:
            for log in work.glob("*.log"):
                log.replace(out / log.name)
        (work / "dut.v").replace(out / "dut.v")
    subprocess.run(["iverilog", "-g2012", "-s", "replay", "-o", "sim.vvp", "dut.v", HERE / "replay.sv"],
                   cwd=out, check=True, timeout=30)
    print(f"Extracted {len(dut['cells'])} cells, {len(dut['memories'])} USB memories")


def check_boot(row, releases):
    expected = []
    if row["reset_n"] == "11":
        require(releases, "Missing reset release")
        base = releases[0][1]
        delay = (100 + int(row["phase"]) - base) % 200
        require(base % 400 == SYS_PHASE and delay, "Unexpected reset phase")
        expected = [("P", base), ("RU", base + delay + 200), ("RS", base + 800)]
    require(releases == expected, f"Wrong reset release sequence {releases}")


def edge_times(row, kind):
    name = row["name"]
    if name in ("wait_main", "wait_valid"):
        return []
    if kind == "U":
        if name in ("no_usb_edges", "stop_usb"):
            return []
        return list(range((100 + int(row["phase"]) - START) % 200, WINDOW, 200))
    if name == "stop_io":
        return []
    return [t for t in range((SYS_PHASE - START) % 400, WINDOW, 400)
            if name != "pause_io" or not 2600 < t < 4200]


def score(row, events):
    """Recompute data-hold history from post-edge observations on both clocks."""
    require(events == sorted(events), "Disordered clock edges")
    for kind in ("U", "S"):
        require([e[0] for e in events if e[1] == kind] == edge_times(row, kind), f"Wrong {kind} schedule")
    u = s = link = first = transitions = capture = late = changed = 0
    dirty = False
    active = row["reset_n"] == "11"
    high = int(row["high"])
    for t, kind, *data in events:
        if kind == "U":
            u += 1
            vbus, power, new = data
            require(vbus == (6 < u <= 6 + high), f"Wrong VBUS at U{u}")
            require(power == (active and high == 6 and 14 <= u <= 19), f"Wrong filter at U{u}")
            require(new == (active and high == 6 and 15 <= u <= 20), f"Wrong link at U{u}")
            if new != link:
                transitions += 1
                dirty = True
            link = new
        else:
            require(kind == "S" and data == [link, first], f"Wrong receiver FFs at time {t}")
            if active and s:
                late += dirty
                changed += first != link
                if first != link and not capture:
                    capture = u
            s += 1
            first = link
            dirty = False
    return u, s, transitions, capture, late, changed


def check_vcd(path, row):
    events, windows = decode(path, row, START, WINDOW, SYS_PHASE)
    counts = score(row, events)
    require(counts == tuple(int(row[k]) for k in COUNTS), f"Wrong VCD counts in {path}")
    with (HERE / "expected_windows.csv").open() as f:
        reader = csv.reader(f)
        next(reader)
        expected = [fields for name, *fields in reader if name == row["name"]]
    require([list(map(str, w)) for w in windows] == expected, f"Wrong VCD capture windows in {path}: {windows}")
    return events


def replay(out, row):
    name = row["name"]
    cmd = ["vvp", "sim.vvp", f"+mode={name}", f"+phase={row['phase']}", f"+high={row['high']}"]
    with (out / f"{name}.log").open("w") as log:
        subprocess.run(cmd, cwd=out, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=30)
    waveform = check_vcd(out / f"{name}.vcd", row)
    loglines = (out / f"{name}.log").read_text().splitlines()
    boot = [line.split() for line in loglines if line.startswith(("P ", "RU ", "RS "))]
    check_boot(row, [(k, int(t)) for k, t in boot])
    lines = [line.split() for line in loglines if line.startswith(("START ", "U ", "S ", "END "))]
    require(lines[0][:2] == ["START", str(START)] and lines[-1] == ["END", str(START + WINDOW)], name)
    require(lines[0][-1] == str(int(row["reset_n"] == "11")), f"Unexpected strap count for {name}")
    controls = lines[0][2:-1]
    events = [(int(t) - START, k, *map(int, data)) for k, t, *data in lines[1:-1]]
    require(events == waveform, f"Strobe samples disagree with VCD in {name}")
    counts = score(row, events)
    observed = dict(zip((*CONTROLS, *COUNTS), (*controls, *map(str, counts)), strict=True))
    for key, value in observed.items():
        require(row[key] == value, f"{name} {key} expected {row[key]}, observed {value}")
    return {**row, **observed}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--output", type=Path, help="new directory for RTL, logs, VCD and CSV")
    mode.add_argument("--check-vcd", type=Path, help="verify existing VCDs only, without logs or simulation")
    args = parser.parse_args()
    if args.check_vcd:
        profiles = list(labels())
        edges = [e[1] for row in profiles for e in check_vcd(args.check_vcd / (row["name"] + ".vcd"), row)]
        print(f"PASS {len(profiles)} VCD profiles, {edges.count('U')} USB and {edges.count('S')} system rising edges")
        return
    out = args.output
    out.mkdir(parents=True)
    compile_rtl(out)
    rows = [replay(out, row) for row in labels()]
    with (out / "observed.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, rows[0].keys(), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    print(f"PASS {len(rows)} conditional POR and USB data-hold profiles")


if __name__ == "__main__":
    main()
