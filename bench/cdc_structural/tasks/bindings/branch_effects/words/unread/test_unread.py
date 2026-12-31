"""Replay every launch value in Icarus and compare each word's dependencies."""

import re
import subprocess
import sys
import unittest
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.tasks.bindings.branch_effects.words.unread.designs import (
    cases,
)

BENCH = """module tb;
    logic s = 0, d = 0, p, t, u;
    top dut(s, d, p, t, u);
    initial for (int i = 0; i < 8; i++) begin
        // Start from the same Q each time, so a bit no arm writes stays equal.
        dut.a = 0; dut.b = 0; {p, t, u} = 3'(i);
        #1 s = 1; #1 s = 0; #1 d = 1; #1 d = 0;
        #1 $display("%b %b %b", 3'(i), dut.a, dut.b);
    end
endmodule
"""


def dependencies(rtl):
    with TemporaryDirectory() as tmp:
        source, image = Path(tmp, "top.sv"), Path(tmp, "sim")
        source.write_text(rtl + BENCH)
        subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", image, source], check=True)
        out = subprocess.run(["vvp", "-n", image], check=True, capture_output=True, text=True).stdout
    rows = {m[1]: {"a": m[2], "b": m[3]} for m in re.finditer(r"^([01]{3}) ([01]+) ([01]+)$", out, re.MULTILINE)}
    if len(rows) != 8:
        raise ValueError(out)
    found = set()
    for bits in map("".join, product("01", repeat=3)):
        for i, source in enumerate("ptu"):
            other = bits[:i] + str(1 - int(bits[i])) + bits[i + 1:]
            found.update((source, dst) for dst in "ab" if rows[bits][dst] != rows[other][dst])
    return found


class Unread(unittest.TestCase):
    def test_labels_match_the_simulated_words(self):
        for case in cases():
            with self.subTest(case.name):
                found = dependencies(case.rtl)
                if case.site.startswith("read"):
                    self.assertIn("a", {dst for _, dst in found})
                    found = {pair for pair in found if pair[1] != "a"}
                self.assertEqual(found, case.expected)

    def test_a_removed_guard_changes_the_oracle(self):
        case = next(c for c in cases() if c.site == "seeded")
        self.assertNotEqual(dependencies(case.rtl.replace("if (c)", "if (x)")), case.expected)


if __name__ == "__main__":
    unittest.main()
