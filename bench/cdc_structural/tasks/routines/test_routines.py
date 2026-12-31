"""Replay every launch value in Verilator and compare each register's dependencies."""

import re
import subprocess
import sys
import unittest
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from bench.cdc_structural.tasks.routines.designs import Sample, cases, state_cases

BENCH = """module tb;
    logic s = 0, d = 0, p, t;
    logic [{last}:0] q, r;
{duts}
    task automatic load(input logic [1:0] v); {{p, t}} = v; #1 s = 1; #1 s = 0; endtask
    task automatic sample; #1 d = 1; #1 d = 0; #1; endtask
    initial for (int from = 0; from < 4; from++) for (int v = 0; v < 4; v++) begin
        // Reach the same state, apply the value, then sample a common value.
        load(2'b11); sample(); load(2'(from)); sample(); load(2'(v)); sample();
        $display("%b %b 0 %b %b", 2'(from), 2'(v), q, r);
        load(2'b00); sample();
        $display("%b %b 1 %b %b", 2'(from), 2'(v), q, r);
    end
endmodule
"""


def dependencies(modules, edges="0"):
    """The launch FFs that change q or r at these edges after the launch."""
    duts = "\n".join(f"    dut{i} u{i}(s, d, p, t, q[{i}], r[{i}]);" for i in range(len(modules)))
    with TemporaryDirectory() as tmp:
        source = Path(tmp, "top.sv")
        source.write_text("\n".join(modules) + BENCH.format(last=len(modules) - 1, duts=duts))
        built = subprocess.run(["verilator", "--binary", "--timing", "-j", "4", "-Wno-fatal", "-Wno-lint",
                                "-Wno-MULTIDRIVEN", "--top-module", "tb", "-CFLAGS", "-O0", "--Mdir", tmp + "/obj",
                                source], check=False, capture_output=True, text=True)
        if built.returncode:
            raise RuntimeError(built.stderr[-3000:])
        out = subprocess.run([tmp + "/obj/Vtb"], check=True, capture_output=True, text=True).stdout
    rows = {m.group(1, 2, 3): (m[4][::-1], m[5][::-1])
            for m in re.finditer(r"^([01]{2}) ([01]{2}) ([01]) ([01]+) ([01]+)$", out, re.MULTILINE)}
    if len(rows) != 32:
        raise ValueError(out)
    found = [set() for _ in modules]
    for start, step in product(("00", "01", "10", "11"), edges):
        for value in ("00", "01", "10", "11"):
            for i, src in enumerate("pt"):
                other = value[:i] + str(1 - int(value[i])) + value[i + 1:]
                for d, dst in enumerate("qr"):
                    a, b = rows[start, value, step][d], rows[start, other, step][d]
                    for n, pairs in enumerate(found):
                        if a[n] != b[n]:
                            pairs.add((src, dst))
    return found


class Routines(unittest.TestCase):
    def test_labels_match_the_simulated_registers(self):
        # A value kept by the routine reaches a register one call later. Elsewhere
        # that edge would only show the path from q to r inside dst_clk.
        for group, edges in ((cases(), "0"), (state_cases(), "01")):
            found = dependencies([case.module(f"dut{i}") for i, case in enumerate(group)], edges)
            for case, pairs in zip(group, found, strict=True):
                with self.subTest(case.name):
                    self.assertEqual(pairs, case.expected)

    def test_a_static_local_keeps_the_value_of_the_previous_call(self):
        static, automatic = dependencies([Sample("delay", form).module(f"dut{i}")
                                          for i, form in enumerate(("task_static", "task_automatic"))], "01")
        self.assertEqual(static, {("p", "q")})
        self.assertEqual(automatic, set())


if __name__ == "__main__":
    unittest.main()
