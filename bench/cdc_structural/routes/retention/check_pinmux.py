"""Compare Earlgrey's 376 local retention controls with fixed lane labels."""

import argparse
import hashlib
import json
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]))
from repeat.compare import Network
from routes.retention.check_retention import PADS, footprint, lower

PREFIX = "top_earlgrey.u_pinmux_aon."
TARGETS = ("mio_out_retreg_q", "mio_oe_retreg_q")
FIELDS = {
    "mode": ("mio_pad_sleep_mode", 2),
    "status": ("mio_pad_sleep_status", 1),
    "sel": ("mio_outsel", 7),
    "en": ("mio_pad_sleep_en", 1),
}


def controls():
    for k in PADS:
        for role, (name, width) in FIELDS.items():
            suffix = f"{k // 32}_en_{k}" if role == "status" else str(k)
            yield f"u_{name}_{suffix}", role, width, k


def labels():
    return {
        (PREFIX + f"u_reg.{cell}.q", PREFIX + target): (width, k)
        for cell, _, width, k in controls() for target in TARGETS
    }


def pinned(path, digest):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"Unexpected RTL revision in {path}")
    return data.decode()


def check_source(root):
    # Bind the generated Earlgrey register names to their exact reg2hw indices.
    rtl = pinned(root / "hw/ip/pinmux/rtl/pinmux.sv",
                 "725fb2eaf4f24e069c3cfa540e25d640860aa7574f08f56f0ccd3839ddbd68ce")
    regs = pinned(root / "hw/top_earlgrey/ip/pinmux/rtl/autogen/pinmux_reg_top.sv",
                  "65bbb8b822ef2af0f8ee75cc0ff14416d8161a22c68b9dbd12673d7e3ab167d2")
    regs = re.sub(r"\s+", "", regs)
    for cell, role, _, k in controls():
        suffix = regs.split(f"){cell}(")
        if len(suffix) != 2 or f".q(reg2hw.{FIELDS[role][0]}[{k}].q)" not in suffix[1].split(");", 1)[0]:
            raise ValueError(f"Unexpected register binding for {cell}")

    # The source digest fixes these line numbers. Use the original MIO logic
    # with local FFs standing in for reg2hw and a free, padded peripheral bus.
    lines = rtl.splitlines()
    logic = "\n".join(lines[333:356])
    for role, (field, _) in FIELDS.items():
        logic = logic.replace(f"reg2hw.{field}[k].q", role)
    loop = "\n".join(lines[287:293])
    prefix = (HERE / "retention.sv").read_text().split("        assign trig[k]", 1)[0]
    prefix = prefix.replace("output logic [P-1:0] q", "output logic [P-1:0] mio_out_retreg_q, mio_oe_retreg_q")
    prefix = prefix.replace("wire [P-1:0] d, pad, trig;", """
    localparam int NMioPads = P;
    wire [P-1:0] mio_out, mio_oe, mio_sleep_trig, mio_out_retreg_d, mio_oe_retreg_d;
    wire [127:0] periph_data_mux = bus;
    wire [127:0] periph_oe_mux = bus;
    wire sleep_trig;
    assign sleep_trig = sleep_i & ~sleep_q;""")
    cut = prefix + logic + """
    end
    always_ff @(posedge dst_clk or negedge rst_ni) begin
        if (!rst_ni) begin
            mio_out_retreg_q <= '0;
            mio_oe_retreg_q <= '0;
        end else begin
    """ + loop + """
        end
    end
endmodule
"""
    net = lower(cut)
    for target in TARGETS:
        support = footprint(net, target)
        for _, role, _, k in controls():
            name = f"g_pad[{k}].{role}"
            if support[name] != ("control", (k,)):
                raise ValueError(f"Unexpected {name} footprint at {target}: {support[name]}")
    print("Yosys verified 376 local controls from the pinned Earlgrey MIO logic")


def score(report):
    net = Network(report)
    if net.edges is None or len(net.edges) % 6:
        raise ValueError("Incomplete network edge table")
    expected = labels()
    frequencies = Counter(net.names)
    matched = defaultdict(list)
    for i in range(0, len(net.edges), 6):
        a, b = net.edges[i:i + 2]
        pair = net.names[a], net.names[b]
        if pair in expected:
            matched[pair].append(i)
    counts = Counter(total=len(expected))
    for pair, (width, k) in expected.items():
        if any(frequencies[name] > 1 for name in pair):
            counts["duplicate"] += 1
            continue
        if len(matched[pair]) != 1:
            counts["duplicate" if matched[pair] else "missing"] += 1
            continue
        ends, flags, bits, path, _ = net.evidence(matched[pair][0])
        src, dest = map(json.loads, ends)
        if src["width"] != width or dest["width"] != len(PADS) or src["domain"] != dest["domain"]:
            counts["wrong_endpoint"] += 1
            continue
        wanted = {"source": [0, width], "dest": [k, k + 1], "kind": "control"}
        control_only = (flags & 48) == 16
        exact = control_only and bool(bits) and json.loads(bits) == {"count": 1, "primary": wanted}
        counts["exact" if exact else "wrong_map"] += 1
        if flags & 64:
            counts["partial"] += 1
        if not path:
            counts["missing_example"] += 1
    return counts


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--opentitan", type=Path, help="root of the pinned source checkout")
    parser.add_argument("--report", type=Path, help="Earlgrey svlens CDC HTML report")
    args = parser.parse_args()
    if not args.opentitan and not args.report:
        parser.error("provide --opentitan or --report")
    if args.opentitan:
        check_source(args.opentitan)
    if args.report:
        counts = score(args.report)
        print(json.dumps(counts, sort_keys=True))
        if counts["exact"] != 376 or counts["partial"] or counts["missing_example"]:
            raise SystemExit(1)
