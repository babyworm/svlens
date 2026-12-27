"""Extract the DM control and response FIFO registers feeding the reset manager."""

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
    for stage in ("1", "2"):
        q = bits(SYNC + stage + ".q_o")[0]
        _, cell, lane = drivers[q]
        if cell["type"] != "$aldff" or root(cell["connections"]["D"][lane]) != previous:
            raise ValueError(f"Unexpected synchronizer input at stage {stage}")
        previous = q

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
    return {"bank": bank, "request_path": fifo}, rows, ptrs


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
