"""Replay the ABC control and hold witnesses against the original two-clock reduction."""

import argparse
import csv
import re
import subprocess
from pathlib import Path


def load_results(path):
    if path.read_text() != Path(__file__).with_name("expected.csv").read_text():
        raise ValueError("Formal results are incomplete or changed")
    with path.open() as f:
        return list(csv.DictReader(f))


def vectors(text):
    (length_text,) = re.findall(r"^# COUNTEREXAMPLE LENGTH: (\d+)$", text, re.MULTILINE)
    length = int(length_text)
    if length < 2:
        raise ValueError("Expected reset followed by a capture")
    pins = {
        (pin, int(frame)): int(value)
        for pin, frame, value in re.findall(r"^(\w+(?:\[\d+\])?)@(\d+)=([01])$", text, re.MULTILINE)
    }

    def bus(name, width, frame):
        return sum(pins[f"{name}[{i}]", frame] << i for i in range(width))

    # The first PDR frame resets both domains. Only the remaining frames tick.
    return [(pins["clk_i", t], bus("write_slot", 4, t), bus("reg_wdata", 9, t)) for t in range(1, length)]


def bench(out, rows, query):
    test = [
        """module tb;
  logic clk_i = 0, clk_slow_i = 0, rst_ni = 1;
  logic [3:0] write_slot;
  logic [8:0] reg_wdata;
  logic prev, valid, before_load, incoming;
  dut u(.clk_i, .clk_slow_i, .rst_ni, .write_slot, .reg_wdata);
  initial begin"""
    ]
    for row in rows:
        reg, dest = row["register"], row["capture"]
        if dest in ("slow_wakeup_en_o", "slow_reset_en_o"):
            dest += "[" + row["bit"] + "]"
        path = out / "pdr" / query / reg / "witness.txt"
        steps = vectors(path.read_text())
        test.append("    #1; rst_ni = 0; valid = 0; #1; rst_ni = 1;")
        for k, (fast, slot, data) in enumerate(steps):
            test.append(f"    write_slot = {slot}; reg_wdata = {data}; #1;")
            if k == len(steps) - 1:
                if fast:
                    raise ValueError("A capture needs a slow edge")
                changed = int(query == "open")
                test.append(f"""    before_load = u.{dest};
    incoming = u.{reg}.q;
    if (!valid || !u.slow_cdc_sync || (prev ^ incoming) != 1'b{changed})
      $fatal(1, "Bad capture condition for {reg}");""")
            elif not fast:
                test.append(f"    prev = u.{reg}.q; valid = 1;")
            clk = "clk_i" if fast else "clk_slow_i"
            test.append(f"    {clk} = 1; #1; {clk} = 0;")
        test.append(f"""    if (u.{dest} == before_load || u.{dest} != incoming)
      $fatal(1, "No changed capture for {reg}");
    $display("PASS {query} {reg}");""")
    return "\n".join(test) + "\n    $finish;\n  end\nendmodule\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    rows = load_results(args.out / "pdr/formal.csv")
    for query, design in (("open", "open"), ("cover", "locked")):
        tmp = args.out / ("replay-" + query)
        tmp.mkdir(exist_ok=True)
        (tmp / "tb.sv").write_text(bench(args.out, rows, query))
        cmd = [
            "verilator",
            "--binary",
            "-j",
            "4",
            "--timing",
            "--top-module",
            "tb",
            "-Wno-PINMISSING",
            f"../{design}.sv",
            "tb.sv",
        ]
        with (tmp / "build.log").open("w") as f:
            subprocess.run(cmd, cwd=tmp, check=True, stdout=f, stderr=subprocess.STDOUT)
        subprocess.run(["obj_dir/Vtb"], cwd=tmp, check=True)


if __name__ == "__main__":
    main()
