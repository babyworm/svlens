"""Enumerate nonempty three-bit read and write masks, then check all word pairs."""

import argparse
import csv
import sys
from dataclasses import dataclass
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
from bench.cdc_structural.tasks.bindings.branch_effects.check_labels import run
from bench.cdc_structural.tasks.temporary_coverage.parts.designs import receiver


@dataclass(frozen=True)
class Mask:
    name: str
    rtl: str
    write: int
    read: int

    @property
    def held(self):
        return self.read & ~self.write

    def expected(self, old, current):
        return ((old & self.held) | (current & self.read & self.write)).bit_count() % 2


def cases():
    for lo, step, write, read in product((0, -2, 5), (-1, 1), range(1, 8), range(1, 8)):
        lanes = [lo + step * j for j in range(3)]
        used = [i for j, i in enumerate(lanes) if read & (1 << j)]
        stores = " ".join(f"a[{i}] = {s};" for j, (i, s) in enumerate(zip(lanes, "utp", strict=True))
                          if write & (1 << j))
        expressions = ["{" + ", ".join(f"a[{i}]" for i in used) + "}"]
        if read in (3, 6):
            expressions += [f"a[{used[-1]}:{used[0]}]", f"a[{min(used)} +: 2]", f"a[{max(used)} -: 2]"]
        for kind, expr in enumerate(expressions):
            name = f"mask_{lo}_{step}_{write}_{read}_{kind}".replace("-", "m")
            yield Mask(name, receiver(lanes[-1], lo, stores, expr), write, read)


def replay(cwd, suite):
    # All designs see the same two launches. The first destination edge
    # installs an arbitrary old word, even for a negative or reversed range.
    units = []
    for case in suite:
        units.append(case.rtl.replace("module top(", f"module {case.name}("))
    count = len(suite)
    units.append(f"""module tb;
    bit src_clk, dst_clk;
    logic [2:0] data;
    wire [{count - 1}:0] q;""")
    for i, case in enumerate(suite):
        units.append(f"    {case.name} inst_{i}(.src_clk, .dst_clk, "
                     f".p_i(data[2]), .t_i(data[1]), .u_i(data[0]), .q(q[{i}]));")
    units.append("""    task automatic update(input logic [2:0] word);
        data = word;
        #1 src_clk = 1; #1 src_clk = 0;
        #1 dst_clk = 1; #1 dst_clk = 0;
    endtask
    initial begin
        for (integer i = 0; i < 64; i++) begin
            update(i[5:3]);
            update(i[2:0]);
            $display("%b", q);
        end
    end
endmodule""")
    (cwd / "sweep.sv").write_text("\n".join(units) + "\n")
    run(cwd, "iverilog", "-g2012", "-s", "tb", "-o", "sim", "sweep.sv")
    lines = run(cwd, "vvp", "sim").splitlines()
    (cwd / "sim").unlink()
    (cwd / "observed.txt").write_text("\n".join(lines) + "\n")
    for (old, current), line in zip(product(range(8), repeat=2), lines, strict=True):
        for case, actual in zip(suite, reversed(line), strict=True):
            if str(case.expected(old, current)) != actual:
                raise ValueError(f"{case.name} old={old} current={current} returned {actual}")
    return len(lines) * count


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Save input RTL, lane masks and binary replay")
    args = parser.parse_args()
    suite = list(cases())
    with TemporaryDirectory() as tmp:
        cwd = args.save or Path(tmp)
        cwd.mkdir(parents=True, exist_ok=True)
        if args.save:
            with (cwd / "labels.csv").open("w", newline="") as stream:
                table = csv.writer(stream)
                table.writerow(("design", "write", "read", "previous", "current"))
                for case in suite:
                    (cwd / f"{case.name}.sv").write_text(case.rtl)
                    table.writerow((case.name, case.write, case.read, case.held, case.write & case.read))
        print(len(suite), "designs,", replay(cwd, suite), "binary captures")


if __name__ == "__main__":
    main()
