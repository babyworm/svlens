"""Check which launch FFs feed dynamic data and address pins on a scalar receiver."""

import csv
import json
import sys
import tempfile
from collections import Counter
from itertools import product
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate, yosys


def examples():
    names = set()
    with (HERE / "labels.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["name"]
            if not name or name in names or None in row or None in row.values():
                raise ValueError(f"Invalid selector row {row}")
            names.add(name)
            offsets = tuple(map(int, row["offsets"].split()))
            if len(offsets) != 4 or not set(offsets) <= set(range(4)):
                raise ValueError(f"{name}: expected four launch offsets")
            addr = {i for i in range(2) if any(offsets[j] != offsets[j ^ (1 << i)] for j in range(4))}
            if addr != set(map(int, row["addr"].split())):
                raise ValueError(f"{name}: wrong address influence")
            labels = {"settled": {"data": set(offsets), "addr": addr}}
            for stage in ("mapped", "proc"):
                data = set(map(int, row[stage + "_data"].split()))
                if not set(offsets) <= data <= set(range(4)):
                    raise ValueError(f"{name}: wrong {stage} data offsets")
                labels[stage] = {"data": data, "addr": addr}
            yield name, row["range"], row["index"], offsets, labels


def design(declaration, index, split):
    if split:
        launch = f"""    logic d0, d1, d2, d3, a0, a1;
    always_ff @(posedge src_clk) begin
        d0 <= din[0]; d1 <= din[1]; d2 <= din[2]; d3 <= din[3];
        a0 <= ain[0]; a1 <= ain[1];
    end
    wire [{declaration}] data = {{d3, d2, d1, d0}};
    wire [1:0] addr = {{a1, a0}};"""
    else:
        launch = f"""    logic [{declaration}] data;
    logic [1:0] addr;
    always_ff @(posedge src_clk) begin
        data <= din;
        addr <= ain;
    end"""
    return f"""module top(input logic src_clk, dst_clk, input logic [3:0] din, input logic [1:0] ain, output logic q);
{launch}
    always_ff @(posedge dst_clk) q <= data[{index}];
endmodule
"""


def cases(*, split=False, view="mapped"):
    """Yield a case name, standalone RTL and per-source Q offsets reaching q.D."""
    for name, declaration, index, _, labels in examples():
        pins = labels[view]
        if split:
            pins = {
                f"{source[0]}{i}": {0} if i in pins[source] else set()
                for source, width in (("data", 4), ("addr", 2))
                for i in range(width)
            }
        yield name, design(declaration, index, split), pins


def trace(module):
    # A mapped design may drop dead FFs. Identify every surviving Q from its D port.
    bits = {n: p["bits"] for n, p in module["ports"].items()}
    sources = {
        bit: (name, i)
        for port, name in (("din", "data"), ("ain", "addr"))
        for i, bit in enumerate(bits[port])
    }
    drivers = {}
    for cell in module["cells"].values():
        kind, ports = cell["type"], cell["connections"]
        if kind == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2) != 1:
            raise ValueError("Expected positive-edge registers")
        for i, wire in enumerate(ports["Q"] if "Q" in ports else ports["Y"]):
            if wire in drivers:
                raise ValueError("Duplicate driver")
            drivers[wire] = kind, ports, i

    def d_input(wire, clk):
        kind, ports, i = drivers[wire]
        if kind not in ("$dff", "$_DFF_P_") or ports.get("C", ports.get("CLK")) != bits[clk]:
            raise ValueError(f"Expected FF clocked by {clk}")
        return ports["D"][i]

    (q,) = bits["q"]
    stack = [(d_input(q, "dst_clk"), False)]
    found = {"data": set(), "addr": set()}
    seen = set()
    while stack:
        wire, control = stack.pop()
        if wire in ("0", "1") or (wire, control) in seen:
            continue
        seen.add((wire, control))
        kind, ports, i = drivers[wire]
        if "Q" in ports:
            name, lane = sources[d_input(wire, "src_clk")]
            if control != (name == "addr"):
                raise ValueError(f"Wrong receiver pin for {name}[{lane}]")
            found[name].add(lane)
        elif kind == "$shiftx":
            # Count all attached A pins here, including unreachable data lanes.
            stack.extend((v, control) for v in ports["A"])
            stack.extend((v, True) for v in ports["B"])
        elif kind == "$_MUX_":
            stack.extend((ports[k][0], control or k == "S") for k in ("A", "B", "S"))
        elif kind == "$not":
            stack.append((ports["A"][i], control))
        elif kind == "$sub" and control:
            # Yosys reverses the numeric index for an ascending declaration.
            stack.extend((v, True) for k in ("A", "B") for v in ports[k][: i + 1])
        else:
            raise ValueError(f"Unexpected selector gate {kind}")
    return found


BENCH = """
module tb;
    logic src_clk=0, dst_clk=0;
    logic [3:0] din;
    logic [1:0] ain;
    logic [5:0] word;
    wire q;
    top dut(.*);
    initial for (int state=0; state<4096; ++state) begin
        for (int i=0; i<6; ++i)
            case (state[i*2 +: 2])
                0: word[i] = 1'b0;
                1: word[i] = 1'b1;
                2: word[i] = 1'bx;
                3: word[i] = 1'bz;
            endcase
        {ain, din} = word;
        #1 src_clk=1; #1 src_clk=0;
        #1 dst_clk=1; #1 dst_clk=0;
        $display("%b %b", word, q);
    end
endmodule
"""


def expected_table(offsets):
    table = {}
    for addr in product("01xz", repeat=2):
        # In this corpus an unknown effective selector bit makes the RTL select X.
        choices = {offsets[int(a + b, 2)] for a, b in product(*("01" if c in "xz" else c for c in addr))}
        for data in product("01xz", repeat=4):
            table["".join(addr + data)] = data[3 - next(iter(choices))] if len(choices) == 1 else "x"
    return table


def verify(name, rtl, offsets, labels, tmp, counts):
    (tmp / "top.sv").write_text(rtl)
    commands = ["read_verilog -sv top.sv", "hierarchy -check -top top", "flatten -noscopeinfo", "proc"]
    for stage in ("proc", "mapped"):
        if stage == "mapped":
            commands += ["techmap", "opt_expr", "opt_clean"]
        commands += ["check -assert", f"write_json {stage}.json", f"write_verilog -noattr {stage}.sv"]
        if stage == "proc":
            # The first transition loads the launch FFs. The next samples their Qs.
            for addr, offset in enumerate(offsets):
                for data in range(16):
                    value = (data >> offset) & 1
                    commands.append(
                        f"sat -seq 3 -set-at 1 ain {addr} -set-at 1 din {data} "
                        f"-prove-skip 2 -prove q {value} -verify"
                    )
    yosys(tmp, "; ".join(commands))
    counts["sat"] += 64
    reference = expected_table(offsets)
    for stage in ("top", "proc", "mapped"):
        if stage != "top":
            actual = trace(json.loads((tmp / f"{stage}.json").read_text())["modules"]["top"])
            if actual != labels[stage]:
                raise ValueError(f"{name} {stage}: wrong FF pins {actual}, expected {labels[stage]}")
        lines = simulate(tmp, f"{stage}.sv", BENCH)
        table = dict(line.split() for line in lines)
        if len(lines) != len(reference) or table.keys() != reference.keys():
            raise ValueError(f"{name} {stage}: incomplete replay")
        for state, q in table.items():
            if q == reference[state]:
                continue
            if stage == "top" or set(state) <= {"0", "1"}:
                raise ValueError(f"{name} {stage} {state}: expected {reference[state]}, got {q}")
            counts[stage + "_xz_differences"] += 1
        # Compare output changes from flipping just one launch bit.
        binary = [table[f"{v:06b}"] for v in range(64)]
        for key, width, base in (("data", 4, 0), ("addr", 2, 4)):
            active = {
                i for i in range(width) if any(binary[v] != binary[v ^ (1 << (i + base))] for v in range(64))
            }
            if active != labels["settled"][key]:
                raise ValueError(f"{name} {stage}: wrong influence of {key}")
        counts[stage + "_vectors"] += len(table)
    counts["designs"] += 1


if __name__ == "__main__":
    totals = Counter()
    with tempfile.TemporaryDirectory() as folder:
        for key, order, selector, columns, roles in examples():
            for split in (False, True):
                verify(key, design(order, selector, split), columns, roles, Path(folder), totals)
    print(dict(totals))
