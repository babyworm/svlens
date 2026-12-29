"""Enumerate every nonempty contiguous command window and independently replay both coding styles."""

import itertools
import subprocess
import tempfile
from pathlib import Path

SOURCES = ("a", "b", "c", "d")


def cases():
    for lo, hi in itertools.combinations(range(5), 2):
        for flip, guard in itertools.product((False, True), repeat=2):
            index = "3-i" if flip else "i"
            update = (
                f"if (command[{index}]) hit = 1'b1;"
                if guard
                else f"hit = hit | command[{index}];"
            )
            rtl = f"""module top(input logic ca, cb, input logic [3:0] launch, output logic q);
    logic a, b, c, d;
    always_ff @(posedge ca) begin
        a <= launch[0];
        b <= launch[1];
        c <= launch[2];
        d <= launch[3];
    end
    wire [3:0] command = {{d, c, b, a}};
    logic hit;
    always_comb begin
        hit = 1'b0;
        for (int i = {lo}; i < {hi}; i++) {update}
    end
    always_ff @(posedge cb) q <= hit;
endmodule
"""
            role = "control" if guard else "data"
            active = SOURCES[4 - hi : 4 - lo] if flip else SOURCES[lo:hi]
            labels = {name: role if name in active else "absent" for name in SOURCES}
            yield f"{role}_{lo}_{hi}_{int(flip)}", rtl, labels


def replay():
    designs = list(cases())
    with tempfile.TemporaryDirectory() as tmp:
        text = ["module replay; bit ca, cb; logic [3:0] value;"]
        for name, _, _ in designs:
            text.append(f"wire {name}; top_{name} dut_{name}(ca, cb, value, {name});")
        text.append("initial for (int i = 0; i < 16; i++) begin")
        text.append("value = i[3:0]; #1 ca=1; #1 ca=0; #1 cb=1; #1 cb=0;")
        for name, _, _ in designs:
            text.append(f'$display("{name} %b", {name});')
        text.append("end endmodule")
        for name, rtl, _ in designs:
            text.append(rtl.replace("module top(", f"module top_{name}("))
        Path(tmp, "top.sv").write_text("\n".join(text))
        subprocess.run(
            ["iverilog", "-g2012", "-s", "replay", "-o", "sim", "top.sv"],
            cwd=tmp,
            check=True,
            timeout=30,
        )
        output = subprocess.check_output(["vvp", "sim"], cwd=tmp, text=True, timeout=30)
    observed: dict[str, list[int]] = {name: [] for name, _, _ in designs}
    for line in output.splitlines():
        name, value = line.split()
        observed[name].append(int(value))
    for name, _, expected in designs:
        y = observed[name]
        mask = sum(1 << i for i, src in enumerate(SOURCES) if expected[src] != "absent")
        if y != [int(bool(mask & x)) for x in range(16)]:
            raise ValueError(f"{name}: unexpected capture sequence {y}")
        for i, src in enumerate(SOURCES):
            active = any(y[x] != y[x ^ (1 << i)] for x in range(16))
            if active != (expected[src] != "absent"):
                raise ValueError(f"{name}: incorrect support for {src}")
    print(
        f"Verified {len(designs) * 16} captures and {len(designs) * 4} directed FF pairs"
    )


if __name__ == "__main__":
    replay()
