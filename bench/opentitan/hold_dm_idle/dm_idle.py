"""Extract the DM control and response FIFO registers feeding the reset manager."""

import argparse
import csv
import hashlib
import json
import re
import sys
import tempfile
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_boot_done.boot import projected_codes
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

DM = "u_dm_top.i_dm_csrs."
FIFO = DM + "i_fifo.gen_normal_fifo."
SYNC = "u_rstmgr_aon.u_sync.u_sync_"
REQUEST = "u_dm_top.dap.i_dmi_cdc.i_cdc_req."


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][name]["bits"]

    def root(bit):
        seen = set()
        while drivers.get(bit) and drivers[bit][1]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Cyclic buffer path")
            seen.add(bit)
            _, cell, lane = drivers[bit]
            bit = cell["connections"]["A"][lane]
        return bit

    # Only a shared RTL net lets the DM reset declaration replace
    # both Flash levels. Follow buffers only, never a mux or inversion.
    resets = [bits(pin) for pin in (DM + "rst_ni", "u_flash_ctrl.rst_ni", "u_flash_eflash.rst_ni")]
    if any(len(net) != 1 for net in resets) or len({root(net[0]) for net in resets}) != 1:
        raise ValueError("Expected a shared reset for DM and Flash")

    def register(bit, clk, rst, initial):
        _, cell, lane = drivers[bit]
        ports = cell["connections"]
        if not (
            cell["type"] == "$aldff"
            and ports["Q"][lane] == bit
            and ports["AD"][lane] == initial
            and not int(cell["parameters"]["ALOAD_POLARITY"], 2)
            and int(cell["parameters"]["CLK_POLARITY"], 2)
            and root(ports["ALOAD"][0]) == root(bits(rst)[0])
            and root(ports["CLK"][0]) == root(bits(clk)[0])
        ):
            raise ValueError(f"Unexpected load or clock at bit {bit}")
        return ports["D"][lane], ports["AD"][lane]

    inputs = {
        "state": [],
        "valid": bits(DM + "dmi_req_valid_i"),
        "request": bits(DM + "dmi_req_i"),
        "response_ready": bits(DM + "dmi_resp_ready_i"),
        "resume_ack": bits(DM + "resumeack_i"),
    }
    outputs = {
        "d": [],
        "ad": [],
        "ready": bits(DM + "dmi_req_ready_o"),
        "sampled": bits(SYNC + "1.d_i"),
    }
    rows = []
    for name, width, initial in (
        (DM + "dmcontrol_q", 32, "0"),
        (FIFO + "fifo_wptr", 2, "0"),
        (FIFO + "fifo_rptr", 2, "0"),
        (FIFO + "under_rst", 1, "1"),
    ):
        q = bits(name)
        if len(q) != width:
            raise ValueError(f"Unexpected width for {name}")
        rows.append((TOP + "." + name, len(inputs["state"]), width, initial * width))
        for bit in q:
            d, ad = register(bit, DM + "clk_i", DM + "rst_ni", initial)
            inputs["state"].append(bit)
            outputs["d"].append(d)
            outputs["ad"].append(ad)

    # The reported crossing uses just bit 1 of the packed control word.
    previous = inputs["state"][1]
    for name in (DM + "ndmreset_o", "u_dm_top.ndmreset_o", SYNC + "1.d_i"):
        if root(bits(name)[0]) != previous:
            raise ValueError(f"Unexpected ndmreset alias {name}")
    stages, updates, loads = [], [], []
    for stage in ("1", "2"):
        q, = bits(SYNC + stage + ".q_o")
        update, load = register(q, "u_rstmgr_aon.clk_i", "u_rstmgr_aon.local_rst_n", "0")
        if root(update) != previous:
            raise ValueError(f"Unexpected synchronizer input at stage {stage}")
        previous = q
        stages.append(q)
        updates.append(update)
        loads.append(load)
    observed, = bits("u_rstmgr_aon.ndmreset_req_q")
    word = inputs["state"][:32]
    if root(observed) != previous or len(set(word + stages)) != 34:
        raise ValueError("Aliased or bypassed receiver")
    cells, extra = cone(drivers, set(word + stages), updates + [observed], None)
    if extra:
        raise ValueError("Missing synchronizer state")
    receiver = module(cells, {"word": word, "stages": stages},
                      {"d": updates, "ad": loads, "observed": [observed]})

    cut = [bit for group in inputs.values() for bit in group]
    if len(set(cut)) != len(cut) or not all(isinstance(bit, int) for bit in cut):
        raise ValueError("Aliased input in DM cone")
    cells, other = cone(drivers, set(cut), [b for group in outputs.values() for b in group], None)
    if other:
        raise ValueError("Missing state in DM cone")
    bank = module(cells, inputs, outputs)

    # Close the valid assumption separately while leaving readiness free.
    for pin, bus in (("rvalid_o", "dmi_req_valid_i"), ("rready_i", "dmi_req_ready_o")):
        if root(bits(REQUEST + pin)[0]) != root(bits(DM + bus)[0]):
            raise ValueError(f"Unexpected DMI request port {pin}")
    ptrs = []
    reader, updates = [], []
    writer = bits(REQUEST + "fifo_wptr_gray_q")
    for name in ("fifo_wptr_gray_q", "fifo_rptr_q", "sync_wptr.u_sync_1.q_o", "sync_wptr.u_sync_2.q_o"):
        q = bits(REQUEST + name)
        writing = name == "fifo_wptr_gray_q"
        clk, rst = ("u_dm_top.tck_muxed", "u_dm_top.trst_n_muxed") if writing else (DM + "clk_i", DM + "rst_ni")
        if len(q) != 3:
            raise ValueError(f"Unexpected pointer width at {name}")
        ptrs.append((TOP + "." + REQUEST + name, clk, rst, len(q), "000"))
        for bit in q:
            d, _ = register(bit, clk, rst, "0")
            if not writing:
                reader.append(bit)
                updates.append(d)
    pins = {"ready": bits(REQUEST + "rready_i"), "write_gray": writer, "read_state": reader}
    cut = {bit for group in pins.values() for bit in group}
    if len(cut) != 13 or not all(isinstance(bit, int) for bit in cut):
        raise ValueError("Unexpected request FIFO inputs")
    cells, extra = cone(drivers, cut, updates + inputs["valid"], None)
    if extra:
        raise ValueError("Missing state in request FIFO")
    fifo = module(cells, pins, {"valid": inputs["valid"], "next_read": updates})

    # Keep the return synchronizer and the registered full comparison.
    # Cutting only rready/wready would permit a spurious FIFO launch.
    def port(writing):
        if writing:
            names = ("fifo_wptr_q", "fifo_wptr_gray_q", "sync_rptr.u_sync_1.q_o",
                     "sync_rptr.u_sync_2.q_o", "fifo_rptr_sync_q")
            clk, rst = "u_dm_top.tck_muxed", "u_dm_top.trst_n_muxed"
            incoming, outgoing, peer = "wvalid_i", "wready_o", "fifo_rptr_gray_q"
        else:
            names = ("fifo_rptr_q", "fifo_rptr_gray_q", "sync_wptr.u_sync_1.q_o", "sync_wptr.u_sync_2.q_o")
            clk, rst = DM + "clk_i", DM + "rst_ni"
            incoming, outgoing, peer = "rready_i", "rvalid_o", "fifo_wptr_gray_q"
        state, update = [], []
        for name in names:
            q = bits(REQUEST + name)
            if len(q) != 3:
                raise ValueError(f"Unexpected pointer width at {name}")
            state.extend(q)
            update.extend(register(x, clk, rst, "0")[0] for x in q)
        pins = {"q": state, "peer": bits(REQUEST + peer), "enable": bits(REQUEST + incoming)}
        status = bits(REQUEST + outgoing)
        boundary = {x for group in pins.values() for x in group}
        if len(boundary) != len(state) + 4 or len(status) != 1 or not all(isinstance(x, int) for x in boundary):
            raise ValueError("Invalid pointer cone boundary")
        gates, other = cone(drivers, boundary, update + status, None)
        if other:
            raise ValueError("Unaccounted FIFO pointer registers")
        return module(gates, pins, {"d": update, "status": status})

    return {"bank": bank, "request_path": fifo, "receiver": receiver,
            "wr_port": port(True), "rd_port": port(False)}, rows, ptrs


def settle_reader(edges):
    graph = {}
    for edge in edges:
        key = int(edge[0]), int(edge[1:10], 2)
        if key in graph:
            raise ValueError("Ambiguous reader transition")
        graph[key] = int(edge[10]), int(edge[11:], 2)
    if len(graph) != 1024:
        raise ValueError("Incomplete reader transitions")
    if any(graph[ready, 0] != (0, 0) for ready in (0, 1)):
        raise ValueError("Reader reset state must be absorbing and idle")

    # Zero is the unique fully reset state. Count stale valid samples
    # on the way there, retaining nonzero cycles as unsettled.
    counts = Counter()
    for ready, start in graph:
        current = start
        seen = set()
        pulses = 0
        while current and current not in seen:
            seen.add(current)
            valid, current = graph[ready, current]
            pulses += valid
        key = (ready, -1, -1) if current else (ready, len(seen), pulses)
        counts[key] += 1
    return counts


def prove_settling(out):
    for name in ("drain.vcd", "stall.vcd", "settling.csv"):
        (out / name).unlink(missing_ok=True)
    yosys(out, "settling", (HERE / "settling.ys").read_text())
    if not all((out / f"{name}.vcd").is_file() for name in ("drain", "stall")):
        raise ValueError("Missing reader settling control")
    yosys(out, "reader", """read_json bank.json
read_verilog -sv dm.sv
prep -top reader_edge -flatten
opt -full
check -assert
sat -set-def-inputs -all -max 1025 -show vector
""")
    codes = projected_codes((out / "reader.log").read_text(), "vector", 20)
    counts = settle_reader(codes)
    with (out / "settling.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("constant_ready", "edges_to_zero", "valid_samples", "initial_states"))
        for key, count in sorted(counts.items()):
            writer.writerow((*key, count))


def prove_lane(out):
    # Pin complete words so a change in stale reserved bits cannot fake activation.
    cases = [("clear", 1, 0, 0), ("activate", 0, 3, 1), ("set", 1, 3, 3)]
    commands = [
        "read_json bank.json", "read_verilog -sv dm.sv", "prep -top step_check -flatten",
        "opt -full", "check -assert",
        "sat -set-def-inputs -prove matches_lane 1 -verify",
        "sat -set-def-inputs -set sampled 0 -set raises_reset 0 -prove sampled_d 0 -verify",
    ]
    for name, prior, payload, after in cases:
        (out / f"{name}.vcd").unlink(missing_ok=True)
        write = f"sat -set-def-inputs -set control {prior} -set request[31:0] {payload} -set accepted_write 1"
        commands.append(f"{write} -prove next_control {after} -verify")
        commands.append(
            f"{write} -prove changed 0 -falsify "
            "-show control,request,next_control,sampled,active,accepted_write,data_bit,sampled_d,changed "
            f"-dump_vcd {name}.vcd"
        )
    yosys(out, "lane", "\n".join(commands) + "\n")
    if not all((out / f"{name}.vcd").is_file() for name, *_ in cases):
        raise ValueError("Missing DMCONTROL lane witness")
    with (out / "lane.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("witness", "accepted_write", "prior_dmactive", "prior_ndmreset", "write_bit_1",
                         "next_ndmreset", "word_changed", "prior_control", "write_data", "next_control"))
        for name, prior, payload, after in cases:
            writer.writerow((f"{name}.vcd", 1, prior & 1, prior >> 1 & 1, payload >> 1 & 1, after >> 1 & 1, 1,
                             prior, payload, after))


def samples(path, name):
    trace = path.read_text()
    key = re.search(r"\$var wire \d+ (\S+) \\" + name + " ", trace)
    if not key:
        raise ValueError(f"Missing signal {name} in {path}")
    return [
        int(v or single, 2)
        for v, single in re.findall(rf"^(?:b([01]+) |([01])){re.escape(key[1])}$", trace, re.MULTILINE)
    ]


def prove_capture(out):
    # Receiver edge at step 6, and old (0) or new (1) at steps 5 and 6.
    modes = [
        ("pulse", 1, 0, 0), ("miss", 0, 0, 0), ("early", 0, 1, 0),
        ("lost", 1, 0, 1), ("double", 1, 1, 0), ("advanced", 1, 1, 1),
    ]
    for name in ("capture.csv", *(f"{tag}.vcd" for tag, *_ in modes)):
        (out / name).unlink(missing_ok=True)
    commands = [
        "read_json bank.json", "read_verilog -sv dm.sv", "design -save raw",
        "prep -top receiver_check -flatten", "opt -full", "check -assert",
        "sat -set-def-inputs -prove matches 1 -verify",
        "design -load raw", "prep -top transfer -flatten", "opt -full", "check -assert",
    ]
    for tag, tick, rise, fall in modes:
        premise = (
            "sat -set-def-inputs -set-init-def -set rst_n 1 -set-at 1 rst_n 0 "
            "-set valid 0 -set-at 3 valid 1 -set-at 5 valid 1 "
            "-set data 0 -set-at 3 data 1 -set-at 5 data 2 "
            f"-set tick 1 -set-at 1 tick 0 -set-at 2 tick 0 -set-at 6 tick {tick} "
            f"-set take_new 0 -set-at 5 take_new {rise} -set-at 6 take_new {fall}"
        )
        # A missing edge at step 6 keeps the first sample for step 7.
        after_six = rise if tick else 0
        after_seven = 1 - fall if tick else rise
        commands += [
            f"{premise} -seq 7 -prove-skip 6 -prove observed {after_six} -verify",
            f"{premise} -seq 8 -prove-skip 7 -prove observed {after_seven} -verify",
            f"{premise} -seq 9 -set-at 9 tick 0 -show-inputs -show-outputs -dump_vcd {tag}.vcd",
        ]
    yosys(out, "capture", "\n".join(commands) + "\n")
    rows = []
    for tag, *_ in modes:
        path = out / f"{tag}.vcd"
        for signal in ("control", "ready", "take_new", "tick", "first", "observed"):
            values = samples(path, signal)
            if len(values) != 9:
                raise ValueError(f"Incomplete {signal} samples in {path}")
            # Step one is before the common reset load.
            rows.append([tag, signal, *values[1:]])
    with (out / "capture.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("case", "signal", *(f"step_{i}" for i in range(2, 10))))
        writer.writerows(rows)


def replay_fifo(out, tag, top, checks, scenarios):
    (out / f"{tag}.csv").unlink(missing_ok=True)
    (out / "fifo.sv").write_bytes((HERE / "fifo.sv").read_bytes())
    commands = [
        "read_json bank.json", "read_verilog -sv fifo.sv", f"prep -top {top} -flatten",
        "opt -full", "check -assert", *checks,
    ]
    inputs = ["wr_tick", "rd_tick", "offer", "ready", "take_new"]
    if top == "fifo_trace":
        inputs.extend(("wr_rst", "rd_rst"))
    observed = inputs + ["launch", "valid", "consume"]
    for name, n, *events in scenarios:
        (out / f"{name}.vcd").unlink(missing_ok=True)
        cmd = f"sat -seq {n} -set-init-zero -set-def-inputs"
        for pin, ticks in zip(inputs, events, strict=True):
            cmd += f" -set {pin} 0" + "".join(f" -set-at {t} {pin} 1" for t in ticks)
        commands.append(f"{cmd} -show {','.join(observed)} -dump_vcd {name}.vcd")
    yosys(out, tag, "\n".join(commands) + "\n")
    rows = []
    for name, n, *events in scenarios:
        traces = [samples(out / f"{name}.vcd", pin) for pin in observed]
        expected = [[int(t in ticks) for t in range(1, n + 1)] for ticks in events]
        if traces[:len(inputs)] != expected or any(len(values) != n for values in traces):
            raise ValueError(f"Wrong or incomplete FIFO schedule for {name}")
        rows.extend([name, i, *values] for i, values in enumerate(zip(*traces, strict=True), 1))
    with (out / f"{tag}.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("case", "step", *observed))
        writer.writerows(rows)


def prove_latency(out):
    proof = "sat -set-init-zero -set-def-inputs -seq 1 -tempinduct -maxsteps 2 -prove matches 1 -verify"
    ticks = range(1, 6)
    # Steps, writer edges, reader edges, offers, readiness and new samples.
    replay_fifo(out, "latency", "latency", [proof], [
        ("new", 5, (1,), ticks, (1,), ticks, (1,)),
        ("old", 5, (1,), ticks, (1,), ticks, ()),
        ("pause", 10, (1,), (3, 6, 9), (1,), (3, 6, 9), ()),
        ("wait", 7, (1,), range(2, 7), (1,), (6,), ()),
        ("no_launch", 5, (), ticks, (1,), ticks, ()),
        ("no_reader", 5, ticks, (), (1,), ticks, ()),
    ])


def prove_epochs(out):
    # Inductive components for arbitrary initial state and arbitrary gaps
    # between assertions. Check the actual valid level at the next step.
    step = "sat -seq 2 -set-init-def -set-def-inputs -prove-skip 1 -verify"
    empty = "-prove writer[5:0] 0 -prove reader 0 -prove valid 0"
    checks = [
        f"{step} -set-at 1 wr_rst 1 -set-at 1 rd_rst 1 {empty}",
        f"{step} -set-at 1 wr_rst 1 -prove writer[5:0] 0",
        f"{step} -set-at 1 rd_rst 1 -prove reader 0",
        f"{step} -set-at 1 writer[5:0] 0 -set-at 1 launch 0 -prove writer[5:0] 0",
        f"{step} -set-at 1 reader 0 -set-at 1 rd_tick 0 -prove reader 0",
        f"{step} -set-at 1 writer[5:0] 0 -set-at 1 reader 0 -set-at 1 launch 0 {empty}",
    ]
    # Each trace begins with an old launch. Only fresh accepts another.
    reads = (3, 5, 6, 7)
    replay_fifo(out, "epochs", "fifo_trace", checks, [
        ("stale", 8, (1,), reads, (1,), (), (), (4,), (2,)),
        ("accepted", 8, (1,), reads, (1,), (6,), (), (4,), (2,)),
        ("guarded", 8, (1,), (5, 6, 7), (1,), (), (), (4,), (2,)),
        ("overlap", 8, (1,), reads, (1,), (), (), (4,), (2, 3, 4)),
        ("ordered", 8, (1,), reads, (1,), (), (), (2,), (4,)),
        ("fresh", 8, (1, 3), reads, (1, 3), (7,), (), (2,), (2, 3, 4)),
        ("writer_only", 8, (1,), (2, 3, 4, 6, 7), (1,), (4,), (), (5,), ()),
        ("reader_only", 8, (1,), (2, 3, 4, 6, 7), (1,), (4,), (), (), (5,)),
    ])


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    for name in (
        "banks.csv", "request.csv", "lane.csv", "write2.vcd", "write3.vcd", "stale_read.vcd", "stale_write.vcd"
    ):
        (out / name).unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        path = HERE.parent / name
        if str(path) not in files or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Missing or changed pinned RTL: {name}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        if net is None:
            work = Path(tmp)
            (work / "earlgrey.f").write_text(FILELIST.read_text())
            yosys(
                work,
                "elab",
                f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
                "flatten\nwrite_json -noscopeinfo net.json\n",
            )
            net = work / "net.json"
        modules, rows, ptrs = extract(json.loads(net.read_bytes())["modules"][TOP])
    (out / "bank.json").write_text(json.dumps({"modules": modules}))
    (out / "dm.sv").write_bytes((HERE / "dm.sv").read_bytes())
    for name in ("prove", "history", "request"):
        yosys(out, name, (HERE / f"{name}.ys").read_text())
    if not all((out / f"{name}.vcd").is_file() for name in ("write2", "write3", "stale_read", "stale_write")):
        raise ValueError("Missing DMI witness")
    prove_lane(out)
    prove_settling(out)
    prove_capture(out)
    prove_latency(out)
    prove_epochs(out)
    with (out / "request.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("bank", "clock", "reset", "width", "initial"))
        writer.writerows(ptrs)
    with (out / "banks.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("bank", "lsb", "width", "initial"))
        writer.writerows(rows)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted, flattened Slang JSON for the pinned top")
    args = cli.parse_args()
    run(args.output, args.net)
