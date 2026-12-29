"""Check SDA selection and interrupt support in a reduction and optional original RTL."""

import argparse
import csv
import hashlib
import json
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCES = {"bit_idx": 4, "bit_index": 3}
SINKS = ("intr_q", "mio_oe_retreg_q", "acq_q")


def cases():
    """Yield name, standalone RTL and active Q offsets by (source, destination)."""
    shared = (HERE / "selector.sv").read_text()
    variants = {
        "shared": shared,
        "direct": shared.replace("if (sda_temp &&", "if (fmt_byte_i[bit_index] &&"),
        "target": shared.replace("fmt_byte_i[bit_index]", "fmt_byte_i[3'(bit_idx)]"),
    }
    labels = {name: {} for name in variants}
    with (HERE / "expected.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            pins = labels[row["name"]]
            src = row["source"]
            for sink in SINKS:
                active = set() if row[sink] == "-" else set(map(int, row[sink].split()))
                if (src, sink) in pins or not active <= set(range(SOURCES[src])):
                    raise ValueError(f"Invalid labels for {src} and {sink}")
                pins[src, sink] = active
    for name, rtl in variants.items():
        if len(labels[name]) != len(SOURCES) * len(SINKS) or list(variants.values()).count(rtl) != 1:
            raise ValueError(f"Missing labels or duplicate RTL for {name}")
        yield name, rtl, labels[name]


def top_pairs():
    """Yield fully qualified sources, destinations and live (Q, D) offset pairs."""
    for bank in range(3):
        instance = f"top_earlgrey.u_i2c{bank}."
        for src in SOURCES:
            source = instance + "i2c_core.u_i2c_fsm." + src
            for peer in range(3):
                dest = f"top_earlgrey.u_i2c{peer}.u_reg.u_intr_state_sda_interference.q"
                live = src == "bit_index" and bank == peer
                yield source, dest, {(i, 0) for i in range(3)} if live else set()
            yield (
                source,
                "top_earlgrey.u_pinmux_aon.mio_oe_retreg_q",
                {(i, j) for i in range(3) for j in range(47)},
            )


# Select every host and target offset independently with a walking one in each byte.
BENCH = """
module tb;
    logic clk_i = 0, pad_clk_i = 0, clear_i, sda_i;
    logic [3:0] target_i;
    logic [2:0] host_i;
    logic [5:0] state_i;
    logic [7:0] tx_fifo_rdata_i, fmt_byte_i;
    wire intr_q, mio_oe_retreg_q, acq_q;
    DUT
    initial begin
        for (int mode = 0; mode < 7; mode++) begin
            state_i = mode < 3 ? mode+7 : mode < 6 ? mode+29 : 36;
            for (int x = 0; x < 16384; x++) begin
                {sda_i, host_i, target_i} = x[7:0];
                tx_fifo_rdata_i = 8'b1 << x[10:8];
                fmt_byte_i = 8'b1 << x[13:11];
                SAMPLE
                $display("%h", {intr_q, mio_oe_retreg_q, acq_q});
            end
        end
    end
endmodule
"""
CAPTURE = """
    clear_i = 1;
    #1 clk_i = 1; #1 clk_i = 0;
    clear_i = 0;
    #1 clk_i = 1; pad_clk_i = 1;
    #1 clk_i = 0; pad_clk_i = 0;
"""
ORIGINAL = """
    wire sda_o;
    i2c_fsm dut (.clk_i(1'b0), .rst_ni(1'b1), .tx_fifo_rdata_i, .fmt_byte_i, .sda_i,
                 .sda_o, .event_sda_interference_o(intr_q), .acq_fifo_wvalid_o(acq_q));
    assign mio_oe_retreg_q = ~sda_o;
"""
SET_STATE = """
    $deposit(dut.state_q, state_i);
    $deposit(dut.bit_idx, target_i);
    $deposit(dut.bit_index, host_i);
    $deposit(dut.start_det, 1'b0);
    #1;
    if ({dut.state_q, dut.bit_index, dut.bit_idx} !== {state_i, host_i, target_i})
        $fatal(1, "Could not set the FSM state");
"""


def expected(sample, target):
    mode, x = divmod(sample, 16384)
    tx = x & 15
    host = (tx if target else x >> 4) & 7
    if mode < 3:
        one = host == x >> 11
        return (4 if one and not (x & 128) else 0) | (0 if one else 2)
    if mode < 6:
        return 0 if (tx & 7) == ((x >> 8) & 7) else 2
    return int(tx == 9)


def simulate(tmp, name, original):
    dut, capture = (ORIGINAL, SET_STATE) if original else ("top dut(.*);", CAPTURE)
    (tmp / "tb.sv").write_text(BENCH.replace("DUT", dut).replace("SAMPLE", capture))
    command = ["iverilog", "-g2012", "-s", "tb", "-o", "sim", "dut.sv", "tb.sv"]
    subprocess.run(command, cwd=tmp, check=True, timeout=20)
    raw = subprocess.check_output(["vvp", "sim"], cwd=tmp, timeout=30)
    words = bytes(int(x, 16) for x in raw.splitlines())
    if len(words) != 7 * 16384:
        raise ValueError(f"{name}: incomplete sample set")
    for sample, word in enumerate(words):
        if word != expected(sample, name == "target"):
            raise ValueError(f"{name}: unexpected sample {sample} = {word:03b}")
    active = {(src, dst): set() for src in SOURCES for dst in SINKS}
    for src, shift in (("bit_idx", 0), ("bit_index", 4)):
        for i in range(SOURCES[src]):
            delta = 0
            for sample, word in enumerate(words):
                delta |= word ^ words[sample ^ (1 << (i + shift))]
            for bit, dst in enumerate(reversed(SINKS)):
                if delta & (1 << bit):
                    active[src, dst].add(i)
    return active


def mapped(tmp, original):
    top = "i2c_fsm" if original else "top"
    cmd = f"read_slang --top {top} dut.sv; proc; techmap; opt_expr; opt_clean; check -assert; write_json net.json"
    subprocess.run(["yosys", "-q", "-m", "slang", "-p", cmd], cwd=tmp, check=True, timeout=30)
    mod = json.loads((tmp / "net.json").read_bytes())["modules"][top]
    wires = {name: net["bits"] for name, net in mod["netnames"].items()}
    cells = {}
    for cell in mod["cells"].values():
        pins = cell["connections"]
        if any(len(word) != 1 for word in pins.values()):
            raise ValueError("Expected single-bit cells")
        bit = pins["Q" if "Q" in pins else "Y"][0]
        if bit in cells:
            raise ValueError("Multiple drivers")
        cells[bit] = cell

    def ff(bit, clk):
        cell = cells[bit]
        if "DFF" not in cell["type"] or cell["connections"]["C"] != wires[clk]:
            raise ValueError(f"Expected FF on {clk}")
        return cell["connections"]["D"][0]

    for src, width in SOURCES.items():
        if src in wires:
            if len(wires[src]) != width:
                raise ValueError(f"Unexpected width of {src}")
            for wire in wires[src]:
                ff(wire, "clk_i")
    observed = {}
    outputs = ("event_sda_interference_o", "sda_o", "acq_fifo_wvalid_o") if original else SINKS
    for dst, name in zip(SINKS, outputs, strict=True):
        (bit,) = wires[name]
        stack = [bit if original else ff(bit, "pad_clk_i" if dst == "mio_oe_retreg_q" else "clk_i")]
        seen = set()
        while stack:
            wire = stack.pop()
            if wire in seen:
                continue
            seen.add(wire)
            if wire not in cells or "DFF" in cells[wire]["type"]:
                continue
            cell = cells[wire]
            stack.extend(
                v[0] for pin, v in cell["connections"].items() if cell["port_directions"][pin] == "input"
            )
        for src in SOURCES:
            observed[src, dst] = {i for i, b in enumerate(wires.get(src, [])) if b in seen}
    return observed


def check_sources(checkout):
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, path = line.split()
        if hashlib.sha256((checkout / path).read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected source revision for {path}")


def check(name, rtl, labels, original=False):
    with tempfile.TemporaryDirectory(prefix="i2c_") as folder:
        tmp = Path(folder)
        (tmp / "dut.sv").write_text(rtl)
        for method, seen in (("Icarus", simulate(tmp, name, original)), ("Yosys", mapped(tmp, original))):
            if seen != labels:
                raise ValueError(f"{name}: unexpected {method} support {seen}")
    print(f"{name}: 114688 samples and all 21 index-to-output pairs matched")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkout", type=Path, help="Also check the pinned OpenTitan FSM")
    args = parser.parse_args()
    for variant, source, pins in cases():
        check(variant, source, pins)
    if args.checkout:
        check_sources(args.checkout)
        check("i2c_fsm", (args.checkout / "hw/ip/i2c/rtl/i2c_fsm.sv").read_text(), next(cases())[2], True)
