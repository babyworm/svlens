"""Replay selected words on the mapped RTL and compare toggles with FF connectivity."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate
from bench.opentitan.hold_flash.flash import index
from bench.opentitan.word_index.check_top import trace_gates
from bench.opentitan.word_index.check_words import ADAPTERS, cases


def layout(name):
    # One data port gets a walking one. Enumerate all remaining controls.
    if name.startswith("flags_"):
        return "code", "value_q", "idx", {"select_q": (0, int(name[-1]))}
    if name.startswith("lookup_"):
        return "data", "words", "idx", {"addr_q": (0, 7)}
    controls = {"mask": (0, 4)}
    if name == "loop_slot":
        controls["slot"] = (8, 1)
    gate = "valid" if name == "loop_valid" else "active"
    return "p", "payload", f"{{slot_i, {gate}, we, options, m}}", controls


def reference(name, word, ctrl):
    if name.startswith("flags_"):
        return word << (8 * ctrl)
    if name.startswith("lookup_"):
        index = (ctrl - 4) % (1 << int(name[-1]))
        return (word >> (32 * index)) & 0xFFFFFFFF
    _, form, _, bit, mask = next(row for row in ADAPTERS if row[0] == name)
    write, active, slot = (ctrl >> 6) & 1, (ctrl >> 7) & 1, ctrl >> 8
    if form == "valid" and not active:
        return (ctrl >> 4) & 1
    if not active or (form == "read" and write):
        return 0
    picked = write & (ctrl >> mask) & (word >> bit)
    if form == "variable" and slot:
        picked = 0
    return (ctrl >> (4 + picked)) & 1


def check_gate_pins(net, expected):
    drivers = index(net)
    ports = {k: v["bits"] for k, v in net["ports"].items()}

    def ff(bit, clock):
        _, cell, _ = drivers[bit]
        pins = cell["connections"]
        if cell["type"] != "$_DFF_P_" or pins["C"] != ports[clock]:
            raise ValueError(f"Expected capture on {clock}")
        return pins["D"][0]

    targets = [ff(bit, "dst") for bit in ports["q"]]
    sources = {name: net["netnames"][name]["bits"] for name in expected}
    for word in sources.values():
        for bit in word:
            if bit in drivers:
                ff(bit, "src")
    inputs = [b for key, word in ports.items() if key != "q" for b in word]
    return trace_gates(drivers, sources, targets, inputs)


def replay(tmp, name, net):
    port, source, controls, selectors = layout(name)
    ports = net["ports"]
    width = len(ports[port]["bits"])
    count = 1 << (len(ports["idx"]["bits"]) if "idx" in ports else 9)
    declarations = "\n".join(
        f"    {'wire' if v['direction'] == 'output' else 'logic'} [{len(v['bits']) - 1}:0] {k};"
        for k, v in ports.items()
    )
    bench = f"""
module tb;
{declarations}
    top dut(.*);
    initial begin
        src=0; dst=0;
        for (int ctrl=0; ctrl<{count}; ctrl++) begin
            {controls} = ctrl;
            for (int n=0; n<{width + 2}; n++) begin
                {port} = n=={width + 1} ? '1 : '0;
                if (n>0 && n<={width}) {port}[n-1]=1'b1;
                #1 src=1; #1 src=0;
                #1 dst=1; #1 dst=0;
                $display("%h",q);
            end
        end
    end
endmodule
"""
    values = [int(s, 16) for s in simulate(tmp, "mapped.sv", bench)]
    if len(values) != count * (width + 2):
        raise ValueError(f"{name}: incomplete captures")
    patterns = [0] + [1 << i for i in range(width)] + [(1 << width) - 1]
    changes = {source: [0] * width} | {src: [0] * bits for src, (_, bits) in selectors.items()}
    for ctrl in range(count):
        base = ctrl * (width + 2)
        for n, word in enumerate(patterns):
            captured = values[base + n]
            if captured != reference(name, word, ctrl):
                raise ValueError(f"{name}: incorrect capture for controls {ctrl} and input {word}")
            if 1 <= n <= width:
                changes[source][n - 1] |= captured ^ values[base]
            for src, (offset, bits) in selectors.items():
                for i in range(bits):
                    other = ctrl ^ (1 << (i + offset))
                    changes[src][i] |= captured ^ values[other * (width + 2) + n]
    return len(values), {
        src: {(i, j) for i, m in enumerate(masks) for j in range(m.bit_length()) if m & (1 << j)}
        for src, masks in changes.items()
    }


def oracle(name, ports):
    inputs = ", ".join(
        f"input [{len(v['bits']) - 1}:0] {k}" for k, v in ports.items() if v["direction"] == "input"
    )
    width = len(ports["q"]["bits"])
    capture = "stage"
    if name.startswith("flags_"):
        launch = "{62'b0, code} << {idx, 3'b000}"
    elif name.startswith("lookup_"):
        choice = "idx[0]" if name.endswith("_1") else "(idx[2:0] ^ 3'd4)"
        launch = f"data >> {{{choice}, 5'b0}}"
    else:
        _, form, _, bit, mask = next(row for row in ADAPTERS if row[0] == name)
        launch = f"p[{bit}] && m[{mask}]"
        if form == "variable":
            launch += " && !slot_i"
        capture = "active && ((stage && we) ? options[1] : options[0])"
        if form == "read":
            capture = "active && !we && options[0]"
        if form == "valid":
            capture = "(valid && stage && we) ? options[1] : options[0]"
    return f"""module oracle({inputs}, output ok);
    wire [{width - 1}:0] q;
    reg [{width - 1}:0] stage, expected;
    top dut(.*);
    always @(posedge src) stage <= {launch};
    always @(posedge dst) expected <= {capture};
    assign ok = q == expected;
endmodule
"""


def check(name, rtl, mapped, settled):
    with tempfile.TemporaryDirectory(prefix="word_case_") as folder:
        tmp = Path(folder)
        (tmp / "top.sv").write_text(rtl)
        cmds = (
            "read_slang --top top top.sv; proc; techmap; opt_expr; opt_clean; check -assert; "
            "write_json mapped.json; write_verilog -noattr mapped.sv"
        )
        subprocess.run(["yosys", "-q", "-m", "slang", "-p", cmds], cwd=tmp, check=True, timeout=30)
        net = json.loads((tmp / "mapped.json").read_bytes())["modules"]["top"]
        (tmp / "oracle.sv").write_text(oracle(name, net["ports"]))
        # One launch transition and one capture transition from arbitrary FF values.
        proof = (
            "read_json mapped.json; read_verilog -sv oracle.sv; hierarchy -top oracle; "
            "proc; flatten; opt_expr; opt_clean; check -assert; "
            "sat -seq 3 -prove-skip 2 -prove ok 1 -verify"
        )
        subprocess.run(["yosys", "-q", "-p", proof], cwd=tmp, check=True, timeout=30)
        structural = check_gate_pins(net, mapped)
        count, active = replay(tmp, name, net)
    for actual, labels, view in [(structural, mapped, "mapped"), (active, settled, "settled")]:
        want = {src: {(i, j) for i, j, _ in pins} for src, pins in labels.items()}
        if actual != want:
            raise ValueError(f"{name}: {view} pins differ {actual}")
    return count


if __name__ == "__main__":
    settled = {name: pins for name, _, pins in cases(view="settled")}
    total = sum(check(name, rtl, labels, settled[name]) for name, rtl, labels in cases())
    print(f"Verified {len(settled)} cases, {total} mapped captures, SAT equivalence and both pin views")
