"""Match every hierarchical pin of unequally sized instance dimensions to a flattened word."""

import subprocess
import tempfile
from pathlib import Path


def cases():
    # Explicit tuples list each dimension from the least significant word.
    shapes = {
        "[5:4][2:0]": ((4, 5), (0, 1, 2)),
        "[1:3][4:3]": ((3, 2, 1), (3, 4)),
        "[2:1][0:2]": ((1, 2), (2, 1, 0)),
    }
    for width in (1, 2):
        word = "[1:0] " if width == 2 else ""
        for idx, left in enumerate(shapes):
            right = tuple(shapes)[(idx + 1) % len(shapes)]
            groups = []
            for port, dims in (("s", left), ("u", right)):
                outer, inner = shapes[dims]
                groups.append([f"{port}[{i}][{j}]" for i in outer for j in inner])
            bits = 6 * width
            rtl = f"""module repeater(input wire {word}d, output wire {word}q);
    assign q = d;
endmodule
module top(input wire [{bits-1}:0] a, output wire [{bits-1}:0] q);
    wire [{bits-1}:0] bus;
    repeater s{left}(.d(a), .q(bus));
    repeater u{right}(.d(bus), .q(q));
endmodule
"""
            yield f"rect{idx}_{width}", rtl, width, list(zip(*groups, strict=True))


def verify():
    modules = []
    instances = []
    checks = []
    count = 0
    for name, rtl, width, pairs in cases():
        n = 6 * width
        modules.append(rtl.replace("module top(", f"module {name}(").replace("repeater", f"{name}_repeater"))
        instances.append(f"wire [{n-1}:0] q_{name}; {name} dut_{name}(a[{n-1}:0], q_{name});")
        checks.append(f'if (q_{name} !== a[{n-1}:0]) $fatal(1, "{name} output");')
        for i, (src, dst) in enumerate(pairs):
            for pin in (src + ".q", dst + ".d"):
                test = f"dut_{name}.{pin} !== a[{i * width} +: {width}]"
                checks.append(f'if ({test}) $fatal(1, "{name} {pin}");')
            count += 1
    rtl = "\n".join(modules)
    refs = "\n    ".join(instances)
    tests = "\n            ".join(checks)
    tb = f"""{rtl}
module tb;
    logic [11:0] a;
    {refs}
    initial begin
        for (int i = 0; i < 4096; ++i) begin
            a = i[11:0];
            #1;
            {tests}
        end
        $display("PASS");
        $finish;
    end
endmodule
"""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "test.sv").write_text(tb)
        subprocess.run(["verilator", "--binary", "--timing", "-Wno-ASCRANGE", "--top-module", "tb", "test.sv"],
                       stdout=subprocess.DEVNULL, cwd=root, check=True)
        result = subprocess.run(["obj_dir/Vtb"], capture_output=True, cwd=root, text=True, check=False)
        if result.returncode or "PASS" not in result.stdout.splitlines():
            raise ValueError(result.stdout + result.stderr)
    print(f"Checked {count} source and destination pairs at all 4096 inputs.")


if __name__ == "__main__":
    verify()
