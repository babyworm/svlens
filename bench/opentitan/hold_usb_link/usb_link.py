"""Prove USB link and address retention at actual Earlgrey sender lanes."""

import argparse
import csv
import hashlib
import itertools
import json
import re
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_boot_done.boot import control_distances, projected_codes
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys
from bench.opentitan.hold_usb_idle import usb_idle
from bench.opentitan.hold_usb_idle.usb_idle import ROOT, require

SCOPES = (("free", ""), ("j", " -set detector_q 0"))
LINK = "usbdev_impl.u_usbdev_linkstate."
SYNC = "syncevent.prim_flop_2sync."
ADDRESS = "u_reg.u_usbctrl_device_address.q"
FRAME = "usbdev_impl.frame_o"
STATUS = "cdc_usb_to_sys.u_sync_1.q_o"
STAGE2 = "cdc_usb_to_sys.u_sync_2.q_o"
FIELDS = ((FRAME, "u_reg.usbstat_frame_qs", 11), (LINK + "link_state_q", "u_reg.usbstat_link_state_qs", 3))
CONFIG = "cdc_sys_to_usb.u_sync_1.q_o"
EVENT = "event_link_reset_q"
BANKS = {
    "address": (ADDRESS, 7, True),
    "override_en": ("u_reg.u_phy_config_override_pwr_sense_en.q", 1, True),
    "first": ("i_usbdev_iomux.cdc_io_to_usb.u_sync_1.q_o", 4, False),
    "second": ("i_usbdev_iomux.cdc_io_to_usb.u_sync_2.q_o", 4, False),
    "history": (LINK + "filter_pwr_sense.stored_vector_q", 6, False),
    "power": (LINK + "filter_pwr_sense.stored_value_q", 1, False),
    "link": (LINK + "link_state_q", 3, False),
    "sync1": (SYNC + "u_sync_1.q_o", 5, True),
    "sync2": (SYNC + "u_sync_2.q_o", 5, True),
    "delay": ("syncevent.d_sync_q", 5, True),
}


def check_status(source, first_d, first_q, second_d, second_q, fields):
    # A duplicated stage or a bypass must not look like two independent FFs.
    pins = source + first_q + second_q
    require(len(set(pins)) == 42 and all(isinstance(bit, int) for bit in pins), "Aliased USB status lanes")
    require(source == first_d and first_q == second_d and second_q == fields, "USB status lane mapping")


def extract(top):
    drivers = index(top)
    nets = {k[len(ROOT):]: v["bits"] for k, v in top["netnames"].items() if k.startswith(ROOT)}

    def stem(bit):
        seen = set()
        while drivers.get(bit):
            _, cell, i = drivers[bit]
            if cell["type"] != "$buf":
                break
            require(bit not in seen, "Buffer loop")
            seen.add(bit)
            bit = cell["connections"]["A"][i]
        return bit

    def net(name):
        return [stem(bit) for bit in nets[name]]

    def ff(name, width, system, reset=0):
        q = net(name)
        _, cell, lane = drivers[q[0]]
        pins, params = cell["connections"], cell["parameters"]
        clk, rst = ("clk_i", "rst_ni") if system else ("clk_usb_48mhz_i", "rst_usb_48mhz_ni")
        require(cell["type"] == "$aldff" and lane == 0 and pins["Q"] == q
                and len(q) == len(pins["D"]) == width and pins["AD"] == list(f"{reset:0{width}b}"[::-1])
                and int(params["CLK_POLARITY"], 2) == 1 and int(params["ALOAD_POLARITY"], 2) == 0
                and [stem(b) for b in pins["CLK"]] == net(clk)
                and [stem(b) for b in pins["ALOAD"]] == net(rst), f"Unexpected USB register {name}")
        return [stem(b) for b in pins["D"]]

    require(net("rst_ni") == [stem(b) for b in top["netnames"]["u_rv_timer.rst_ni"]["bits"]]
            and net("rst_ni") != net("rst_usb_48mhz_ni") and net("clk_i") != net("clk_usb_48mhz_i"),
            "USB clock or reset alias changed")
    source, fields = [], []
    for name, field, width in FIELDS:
        ff(name, width, False)
        require(len(net(field)) == width, "Unexpected USB status field width")
        source.extend(net(name))
        fields.extend(net(field))
    check_status(source, ff(STATUS, 14, True), net(STATUS), ff(STAGE2, 14, True), net(STAGE2), fields)
    require(ff(CONFIG, 8, False)[:7] == net(ADDRESS), "Address lane mapping")
    pins = {"reg_we": nets["u_reg.reg_we"], "cio_sense_i": net("cio_sense_i"),
            "clear": net("usbdev_devclr.dst_pulse_o"), "link_reset_o": net("usbdev_impl.link_reset_o")}
    outputs = {"pulse": ff(EVENT, 1, False)}
    for tag, (name, width, system) in BANKS.items():
        d, q = ff(name, width, system), net(name)
        # The USB I/O synchronizer packs VBUS sense below the data pins.
        if tag in ("first", "second"):
            q, d = q[:1], d[:1]
        pins[tag + "_q"], outputs[tag + "_d"] = q, d
    require(outputs["second_d"] == pins["first_q"]
            and pins["second_q"] == net(LINK + "usb_sense_i"), "VBUS synchronizer lane")
    require(outputs["sync1_d"][3:4] == pins["link_reset_o"]
            and outputs["sync1_d"][4:5] == net(LINK + "link_disconnect_o")
            and outputs["sync2_d"] == pins["sync1_q"] and outputs["delay_d"] == pins["sync2_q"],
            "Event synchronizer lanes")

    # Check physical bit selection as well as the SAT equation. A Boolean
    # equality could otherwise conceal reconvergent paths from other lanes.
    _, gate, lane = drivers[outputs["pulse"][0]]
    require(gate["type"] == "$and" and lane == 3, "Unexpected reset event gate")
    _, inv, neg_lane = drivers[stem(gate["connections"]["B"][lane])]
    require(stem(gate["connections"]["A"][lane]) == pins["sync2_q"][3]
            and inv["type"] == "$not" and neg_lane == 3
            and stem(inv["connections"]["A"][neg_lane]) == pins["delay_q"][3], "Wrong pulse inputs")

    leaves = [bit for bits in pins.values() for bit in bits]
    require(len(set(leaves)) == len(leaves) and all(isinstance(b, int) for b in leaves), "Shared cut input")
    csr = {b for k in ("reg_wdata", "reg_error", "reg_addr") for b in nets["u_reg." + k]}
    require(not csr.intersection(leaves), "Aliased CSR input")
    roots = [bit for bits in outputs.values() for bit in bits]
    cells, other = cone(drivers, csr.union(leaves), roots, None)
    pins["free_bits"] = sorted(other | csr)
    # Keep the reset detector and link word explicit. Every other FF
    # becomes a free input again at each edge in this projection.
    ff(LINK + "link_rst_state_q", 2, False)
    detector = net(LINK + "link_rst_state_q")
    state = pins["link_q"]
    edge_cells, free = cone(drivers, set(state + detector), outputs["link_d"], None)
    graph = module(edge_cells, {"link_q": state, "detector_q": detector, "free_bits": sorted(free)},
                   {"link_edge": outputs["link_d"] + state})
    rx = usb_idle.RX
    timing_in = {"vbus": pins["cio_sense_i"], "dp": net("cio_dp_i"), "dn": net("cio_dn_i"),
                 "pad": net("cio_d_i"), "override_en": pins["override_en_q"], "detector": detector,
                 "pinflip": net("u_reg.u_phy_config_pinflip.q"), "diff": net(rx + "cfg_rx_differential_i"),
                 "tx": net(rx + "tx_en_i"), "rx_reset": net(rx + "link_reset_i")}
    timing_out = {"jjj": net(LINK + "rx_jjj_det_i"), "tick": net(LINK + "us_tick_i")}
    for tag, name, width in (
        ("io1", BANKS["first"][0], 4), ("io2", BANKS["second"][0], 4),
        ("history", BANKS["history"][0], 6), ("power", BANKS["power"][0], 1), ("link", BANKS["link"][0], 3),
        ("line", rx + "line_state_q", 3), ("phase", rx + "bit_phase_q", 2), ("symbols", rx + "line_history_q", 12),
        ("ns", "usbdev_impl.ns_cnt", 6), ("idle", LINK + "link_inac_state_q", 2),
        ("timer", LINK + "link_inac_timer_q", 12),
    ):
        timing_in[tag + "_q"] = net(name)
        timing_out[tag + "_d"] = ff(name, width, False, 0xAAA if tag == "symbols" else 0)
    require(timing_in["rx_reset"] == pins["link_reset_o"], "Unexpected USB link reset net")
    retained = [b for bits in timing_in.values() for b in bits]
    require(len(set(retained)) == len(retained) and all(isinstance(b, int) for b in retained),
            "Aliased USB timing input")
    timing_cells, free = cone(drivers, set(retained), [b for bits in timing_out.values() for b in bits], None)
    timing_in["free_bits"] = sorted(free)
    return module(cells, pins, outputs), graph, module(timing_cells, timing_in, timing_out)


def powered(out, timing):
    (out / "timing.json").write_text(json.dumps({"modules": {"timing_dut": timing}}))
    (out / "timing.sv").write_bytes((HERE / "timing.sv").read_bytes())
    width = len(timing["ports"]["free_bits"]["bits"])
    setup = ["read_json timing.json", f"read_verilog -sv -D FREE_BITS={width} timing.sv",
             "prep -top timing -flatten", "setundef -anyseq", "opt -full", "check -assert"]
    # The receiver history starts at 0xaaa. Every other retained register resets to zero.
    reset = "sat -set-def-inputs -set-init-zero -set-init symbols_q 2730"
    one = "sat -set-def-inputs -seq 1 -set-init-def"
    commands = setup + [
        one + " -prove divider 1 -verify",
        reset + " -set vbus 1 -seq 21 -prove startup 1 -verify",
        reset + " -set vbus 1 -seq 21 -prove-skip 20 -prove ready 1 -verify",
        one + " -set vbus 1 -set counting 1 -prove advance 1 -verify",
        one + " -set vbus 1 -set suspended 1 -prove hold 1 -verify",
        one + " -set vbus 1 -set counting 1 -set expired 1 -set link_d 2 -show-outputs -dump_json expiry.json",
    ]
    yosys(out, "powered", "\n".join(commands) + "\n")
    log = (out / "powered.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 5
            and log.count("SAT solving finished - model found:") == 1, "Incomplete powered link induction")
    # Starting at (timer_q, ns_q) = (0, 20), the certified counter rank
    # 49 * timer_q + ns_q increases by one until the terminal edge.
    timeout = 49 * 3001
    with (out / "powered.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["link_q", "link_d", "first_edge", "last_edge"])
        writer.writerows([("000", "000", 1, 8), ("000", "001", 9, 9), ("001", "001", 10, timeout - 1),
                          ("001", "010", timeout, timeout), ("010", "010", timeout + 1, "forever")])
    reconnect(out, setup, reset, one)


def reconnect(out, setup, reset, one):
    # Show that the receiver is trained before any possible suspend.
    # Once trained it keeps detecting J even if VBUS changes arbitrarily.
    commands = setup + [
        reset + " -seq 21 -prove pre_suspend 1 -verify",
        reset + " -seq 21 -prove-skip 20 -prove established 1 -verify",
        one + " -set established 1 -prove preserved 1 -verify",
    ]
    # A suspended start is reachable under the continuous-power proof.
    # All omitted state at this cut remains free in the two drop proofs.
    suspend = "sat -set-init-def -set-def-inputs -set-at 1 suspended 1"
    controls = {
        "powered_drop": (reset, [1] * 9 + [0] * 10, [0] * 9 + [1] * 9 + [0]),
        "short_drop": (suspend, [0] * 5 + [1] * 11, [2] * 16),
        "reconnect": (suspend, [0] * 6 + [1] * 10, [2] * 9 + [0] * 6 + [1]),
    }
    proofs = 3
    for tag, (initial, levels, expected) in controls.items():
        for suffix in ("json", "vcd"):
            (out / f"{tag}.{suffix}").unlink(missing_ok=True)
        query = initial
        start = 0
        for i, (vbus, state) in enumerate(zip(levels, expected), 1):
            query += f" -set-at {i} vbus {vbus}"
            if i == len(expected) or state != expected[i]:
                commands.append(query + f" -seq {i} -prove-skip {start} -prove link_q {state} -verify")
                start = i
                proofs += 1
        commands.append(query + f" -seq {len(levels)} -show link_q,vbus -dump_json {tag}.json -dump_vcd {tag}.vcd")
    yosys(out, "vbus", "\n".join(commands) + "\n")
    log = (out / "vbus.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == proofs
            and log.count("SAT solving finished - model found:") == len(controls), "Incomplete USB drop checks")
    with (out / "powered.csv").open() as f:
        labels = {(r["link_q"], r["link_d"]): "powered" for r in csv.DictReader(f)}
    for tag, (_, levels, expected) in controls.items():
        signals = json.loads((out / f"{tag}.json").read_bytes())["signal"]
        trace = {s["name"]: timeline(s) for s in signals if s["name"] in ("link_q", "vbus")}
        require(trace == {"vbus": levels, "link_q": expected}, f"Unexpected {tag} trace")
        for q, d in itertools.pairwise(expected):
            labels.setdefault((f"{q:03b}", f"{d:03b}"), tag)
    # Every edge allowed by the invariant needs an actual witness.
    require(len(labels) == 7, "Missing VBUS transition witness")
    with (out / "vbus.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["link_q", "link_d", "witness", "mixed_status2"])
        for (q, d), tag in sorted(labels.items()):
            writer.writerow([q, d, tag, " ".join(sorted(samples(q, d) - {q, d}))])


def edge_rows(scope, edges):
    distance = control_distances(edges, "000")
    for pair in sorted(edges):
        q, d = pair[:3], pair[3:]
        yield scope, q, d, distance.get(q, "unreachable"), (int(q, 2) ^ int(d, 2)).bit_count()


def project(out, graph):
    (out / "graph.json").write_text(json.dumps({"modules": {"graph": graph}}))
    setup = "read_json graph.json\nprep -top graph\nsetundef -anyseq\nopt -full\ncheck -assert\n"
    # The ingress induction establishes detector_q=00 from external J.
    rows = []
    for scope, premise in SCOPES:
        name = "edges_" + scope
        yosys(out, name, setup + f"sat -set-def-inputs{premise} -show link_edge -all -max 65\n")
        edges = projected_codes((out / f"{name}.log").read_text(), "link_edge", 6)
        rows.extend(edge_rows(scope, edges))
    project_samples(out, graph, rows)
    with (out / "edges.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["scope", "link_q", "link_d", "min_edges_to_q", "changing_bits"])
        writer.writerows(rows)


def samples(q, d):
    return {f"{i:03b}" for i in range(8) if ((i ^ int(q, 2)) & (i ^ int(d, 2))) == 0}


def project_samples(out, graph, rows):
    width = len(graph["ports"]["free_bits"]["bits"])
    (out / "samples.sv").write_bytes((HERE / "samples.sv").read_bytes())
    setup = ["read_json graph.json", f"read_verilog -sv -D FREE_BITS={width} samples.sv",
             "prep -top samples -flatten", "setundef -anyseq", "opt -full", "check -assert"]
    sat = "sat -set-init-zero -set-def-inputs"
    commands = setup + [
        sat + " -seq 3 -prove-skip 2 -prove consistent 1 -verify",
        sat + " -seq 4 -prove-skip 3 -prove caught_up 1 -verify",
    ]
    # Both stages already show Powered before the local 001 -> 010 edge.
    controls = {"mixed_zero": 0, "mixed_active": 3, "intact": 2}
    for tag, code in controls.items():
        for suffix in ("json", "vcd"):
            (out / f"{tag}.{suffix}").unlink(missing_ok=True)
        commands.append(sat + " -seq 4 -set detector_q 0 -set-init status1_q 1 -set-init status2_q 1"
                        f" -set-at 1 link_edge 10 -set-at 3 status2_q {code}"
                        f" -show status1_q,status2_q,pair_q,take_new -dump_json {tag}.json -dump_vcd {tag}.vcd")
    yosys(out, "samples", "\n".join(commands) + "\n")
    log = (out / "samples.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 2
            and log.count("SAT solving finished - model found:") == len(controls), "Missing USB sample control")
    for tag, code in controls.items():
        signals = json.loads((out / f"{tag}.json").read_bytes())["signal"]
        trace = {s["name"]: timeline(s) for s in signals if s["name"] != "seen"}
        require(trace["pair_q"] == [0, 10, 10, 10] and trace["take_new"][0] & 3 == (code ^ 1)
                and trace["status1_q"] == [1, code, 2, 2] and trace["status2_q"] == [1, 1, code, 2],
                "Unexpected two-stage sample " + tag)

    labels = []
    for scope, premise in SCOPES:
        name = "samples_" + scope
        query = sat + " -seq 3" + premise + " -show observed -all -max 513"
        yosys(out, name, "\n".join([*setup, query]) + "\n")
        # Only step 3 shows both the first edge and its propagated sample.
        log = re.sub(r"^[ \t]*3[ \t]+(?=\\observed\s)", "", (out / f"{name}.log").read_text(), flags=re.MULTILINE)
        observed = projected_codes(log, "observed", 9)
        expected = set()
        for mode, q, d, distance, _ in rows:
            if mode != scope:
                continue
            for word in sorted(samples(q, d)):
                expected.add(q + d + word)
                if distance != "unreachable":
                    kind = "steady" if q == d else "old" if word == q else "new" if word == d else "mixed"
                    labels.append((scope, q, d, word, kind))
        require(observed == expected, f"Incomplete two-stage USB projection for {scope}")
    with (out / "samples.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["scope", "link_q", "link_d", "status2", "sample"])
        writer.writerows(labels)


# Yosys emits an initial register column before pre-edge observations.
# A dot repeats the previous sample, including across the first edge.
def timeline(signal):
    data = iter(signal.get("data", ()))
    values = []
    for i, marker in enumerate(signal["wave"]):
        if marker == "=":
            value = int(next(data), 2)
        elif marker == "." and i:
            value = values[-1]
        elif marker == "4" and not i:
            if "data" in signal:
                require(next(data) == "", "Missing initial WaveJSON placeholder")
            value = None
        else:
            require(marker in ("0", "1"), f"Unexpected WaveJSON marker {marker}")
            value = int(marker)
        values.append(value)
    return values[1:]


def check_capture(tag, signals):
    # List the steps where each signal is one. All remaining samples are zero.
    high: dict[str, range | tuple[int, ...]]
    if tag == "coincident":
        steps = range(1, 11)
        high = {"cio_sense_i": steps, "usb_tick": steps, "sys_tick": (1, 9), "link_q": (10,),
                "status1_q": (), "status2_q": (), "late_capture": (9,), "changed_capture": ()}
    else:
        steps = range(1, 14)
        high = {"cio_sense_i": range(2, 7), "usb_tick": range(1, 11), "sys_tick": (9, 11, 12),
                "link_q": (), "status1_q": (), "status2_q": (), "late_capture": (), "changed_capture": ()}
        if tag == "capture":
            high.update(cio_sense_i=range(2, 8), link_q=(11, 12, 13), status1_q=(12, 13),
                        status2_q=(13,), late_capture=(11,), changed_capture=(11,))

    high.update(reg_we=(), link_reset_o=())
    by_name = {s["name"]: s for s in signals}
    for name, indices in high.items():
        expected = [int(step in indices) for step in steps]
        require(timeline(by_name[name]) == expected, f"Unexpected {tag} waveform for {name}")


def prove(out, dut):
    (out / "dut.json").write_text(json.dumps({"modules": {"link_dut": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    width = len(dut["ports"]["free_bits"]["bits"])
    one = "sat -seq 1 -set-init-def -set-def-inputs"
    run = "sat -set-init-zero -set-def-inputs -set reg_we 0 -set link_reset_o 0"
    power = run + " -set cio_sense_i 1 -set usb_tick 1"
    disconnect = run + " -set cio_sense_i 0 -set sys_tick 1"
    # Symbolic time 1 is the first pre-edge observation. USB ticks
    # through step 10. Steps 11 and 12 only advance the status pipeline.
    schedule = (run + " -set usb_tick 1 -set sys_tick 0 -set cio_sense_i 0"
                + "".join(f" -set-at {i} usb_tick 0" for i in (11, 12, 13))
                + "".join(f" -set-at {i} sys_tick 1" for i in (9, 11, 12)))

    def pulse(length):
        return schedule + "".join(f" -set-at {i} cio_sense_i 1" for i in range(2, length + 2))

    collision = (power + " -set sys_tick 0 -set-at 1 sys_tick 1 -set-at 9 sys_tick 1")
    controls = {
        "write": one + " -set address_q 0 -set reg_we 1 -set clear 0 -set address_d 127",
        "clear": one + " -set address_q 127 -set reg_we 0 -set clear 1 -set address_d 0",
        "link_reset": one + " -set quiet 1 -set link_reset_o 1 -set quiet_d 0",
        "power": power + " -seq 10 -set-at 9 link_q 0 -set-at 10 link_q 1",
        "five_high": pulse(5) + " -seq 13",
        "capture": (pulse(6) + " -seq 13 -set-at 11 changed_capture 1 -set-at 11 late_capture 1"
                    " -set-at 12 status1_q 1 -set-at 12 status2_q 0 -set-at 13 status2_q 1"),
        "coincident": (collision + " -seq 10 -set-at 9 late_capture 1 -set-at 9 changed_capture 0"
                       " -set-at 10 link_q 1 -set-at 10 status1_q 0 -set-at 10 status2_q 0"),
        "disconnect": disconnect + " -seq 4 -set-at 3 sync2_q 16 -set-at 4 delay_q 16",
    }
    commands = [
        "read_json dut.json", f"read_verilog -sv -D FREE_BITS={width} miter.sv",
        "prep -top miter -flatten", "setundef -anyseq", "opt -full", "check -assert",
        one + " -set address_q 0 -set reg_we 0 -prove address_d 0 -verify",
        one + " -prove exact 1 -verify",
        one + " -set reg_we 0 -set override_en_q 0 -prove override_en_d 0 -verify",
        one + " -set quiet 1 -set link_reset_o 0 -prove quiet_d 1 -prove pulse 0 -verify",
        one + " -set detached 1 -set reg_we 0 -set cio_sense_i 0 -prove detached_d 1 -verify",
        # Both clocks and VBUS are free in the two earliest-capture bounds.
        run + " -seq 8 -prove late_capture 0 -verify",
        run + " -seq 9 -prove link_q 0 -prove changed_capture 0 -verify",
        pulse(5) + " -seq 13 -prove link_q 0 -prove status1_q 0 -prove status2_q 0 -prove late_capture 0 -verify",
        pulse(6) + " -seq 11 -prove-skip 10 -prove late_capture 1 -prove changed_capture 1 -verify",
        pulse(6) + " -seq 13 -prove-skip 12 -prove status2_q 1 -verify",
        power + " -seq 9 -prove link_q 0 -verify",
        power + " -seq 10 -prove-skip 9 -prove link_q 1 -verify",
        disconnect + " -seq 4 -prove-skip 3 -prove disconnect_seen 1 -verify",
    ]
    captures = ("five_high", "capture", "coincident")
    for tag, test in controls.items():
        (out / f"{tag}.json").unlink(missing_ok=True)
        if tag in captures:
            (out / f"{tag}.vcd").unlink(missing_ok=True)
            test += f" -dump_vcd {tag}.vcd"
        commands.append(test + f" -show-inputs -show-outputs -dump_json {tag}.json")
    yosys(out, "prove", "\n".join(commands) + "\n")
    report = (out / "prove.log").read_text()
    require(report.count("SAT proof finished - no model found: SUCCESS!") == 13
            and report.count("SAT solving finished - model found:") == len(controls), "Incomplete USB proofs")
    for tag in captures:
        check_capture(tag, json.loads((out / f"{tag}.json").read_bytes())["signal"])


def write_status(out):
    prefix = TOP + "." + ROOT
    with (out / "status.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["source", "source_bit", "first", "second", "lane", "field", "field_bit"])
        lane = 0
        for source, field, width in FIELDS:
            for i in range(width):
                writer.writerow([prefix + source, i, prefix + STATUS, prefix + STAGE2, lane, prefix + field, i])
                lane += 1


def generate(out):
    out.mkdir(parents=True, exist_ok=True)
    (out / "usb_link.csv").unlink(missing_ok=True)
    (out / "status.csv").unlink(missing_ok=True)
    (out / "capture.csv").unlink(missing_ok=True)
    (out / "edges.csv").unlink(missing_ok=True)
    (out / "samples.csv").unlink(missing_ok=True)
    (out / "powered.csv").unlink(missing_ok=True)
    (out / "vbus.csv").unlink(missing_ok=True)
    # One elaboration for the ingress proof and the dependent link checks.
    files = FILELIST.read_text().splitlines()
    for line in (usb_idle.HERE / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        path, = [Path(f) for f in files if f.endswith("/" + suffix)]
        require(hashlib.sha256(path.read_bytes()).hexdigest() == digest, f"Unexpected RTL {suffix}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        (work / "earlgrey.f").write_text(FILELIST.read_text())
        yosys(work, "elab", f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
              "flatten\nwrite_json -noscopeinfo net.json\n")
        top = json.loads((work / "net.json").read_bytes())["modules"][TOP]
        idle, (dut, graph, timing) = usb_idle.extract(top), extract(top)
        del top
    ingress = out / "ingress"
    ingress.mkdir(exist_ok=True)
    usb_idle.prove(ingress, idle)
    prove(out, dut)
    project(out, graph)
    powered(out, timing)
    write_status(out)
    prefix = TOP + "." + ROOT
    with (out / "capture.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["source", "dest", "source_bits", "dest_bits", "scenario", "scope", "result", "trace"])
        for mode, scope, label, trace in (
            ("arbitrary_vbus", "steps_1_8", "no_late_capture", ""),
            ("five_high_samples", "steps_1_13", "no_late_capture", "five_high.json"),
            ("six_high_samples", "step_11", "late_changed_capture", "capture.json"),
            ("coincident", "step_9", "late_old_sample", "coincident.json"),
        ):
            writer.writerow([prefix + BANKS["link"][0], prefix + STATUS, "2:0", "13:11", mode, scope, label, trace])
    with (out / "usb_link.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["source", "dest", "bits", "mode", "result"])
        for source, dest, bits, mode, result in (
            (FRAME, STATUS, "10:0", "settled", "source_invariant"),
            (ADDRESS, CONFIG, "6:0", "settled", "reset_invariant"),
            (BANKS["sync2"][0], EVENT, "3", "settled", "reset_invariant"),
            (BANKS["delay"][0], EVENT, "3", "settled", "reset_invariant"),
            (BANKS["link"][0], STATUS, "2:0", "settled", "changes"),
            (BANKS["link"][0], STATUS, "2:0", "vbus_low", "reset_invariant"),
        ):
            writer.writerow([prefix + source, prefix + dest, bits, mode, result])


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    directory = cli.parse_args().output
    generate(directory)
    print((directory / "usb_link.csv").read_text(), end="")
