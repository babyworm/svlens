"""Independently check a capture at every fast/slow edge interleaving with ABC PDR."""

import argparse
import csv
import re
import subprocess
from pathlib import Path

from extract import HERE, extract, render

YOSYS = (
    "read_verilog -sv -formal model.sv; prep -top dut -flatten; opt; techmap; opt; "
    "dffunmap; simplemap; aigmap; opt_clean; check -assert; write_aiger -zinit -symbols check.aig"
)


def instrument(design, dest, bit, query):
    # Each formal tick selects one complete domain. Both domains reset
    # together in the first frame, before the monitor gets a valid sample.
    rtl, count = re.subn(
        r"always_ff @\(posedge (\w+) or negedge (\w+)\)", r"always @($global_clock) if (!\2 || \1)", design
    )
    if count != 6 or "always_ff" in rtl:
        raise ValueError("Unrecognized sequential logic")
    cells, dut = rtl.split("module dut(")
    ports, body = dut.split(");", 1)
    _, outputs = ports.split("output logic ", 1)
    outputs = ("logic " + outputs.replace("output logic ", "logic ")).replace(",", ";")
    (pin,) = re.findall(rf"{dest} <= (\w+_i|main_pd_ni);", body)
    index = f"[{bit}]" if f"{pin}[" in body else ""
    # The challenge additionally requires a real change of the receiving
    # flop. The proof has no such exemption. The cover rules out vacuity.
    condition = {
        "open": "prev != data && stored != data",
        "locked": "prev != data",
        "cover": "stored != data",
    }[query]
    return (
        cells
        + f"""module dut(input logic clk_i, input logic [3:0] write_slot,
  input logic [8:0] reg_wdata, output wire bad);
  wire clk_slow_i = !clk_i;
  logic rst_ni = 0;
  always @($global_clock) rst_ni <= 1;
  {outputs};
  {body.rsplit("endmodule", 1)[0]}
  wire data = {pin}{index};
  wire stored = {dest}{index};
  logic valid, prev;
  always @($global_clock) begin
    if (!rst_ni) valid <= 0;
    else if (clk_slow_i) begin
      prev <= data;
      valid <= 1;
    end
  end
  assign bad = rst_ni && clk_slow_i && valid && slow_cdc_sync && ({condition});
endmodule
"""
    )


def check(folder, model):
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "model.sv").write_text(model)
    with (folder / "yosys.log").open("w") as f:
        subprocess.run(
            ["yosys", "-Q", "-p", YOSYS],
            cwd=folder,
            stdout=f,
            stderr=subprocess.STDOUT,
            check=True,
            timeout=60,
        )
    command = "read_aiger check.aig; pdr -T 30; write_cex -n witness.txt"
    (folder / "witness.txt").unlink(missing_ok=True)
    p = subprocess.run(
        ["yosys-abc", "-c", command],
        cwd=folder,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        check=True,
        timeout=45,
    )
    (folder / "pdr.log").write_text(p.stdout)
    if "Property proved" in p.stdout:
        return "proved"
    if "was asserted in frame" in p.stdout and (folder / "witness.txt").is_file():
        return "witness"
    raise RuntimeError(f"No result from ABC in {folder}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--rtl", type=Path, default=HERE.parent / ".ot-src")
    args = parser.parse_args()
    (args.out / "formal.csv").unlink(missing_ok=True)
    endpoints, design = extract(args.rtl)
    result = []
    for name, dest, bit in endpoints:
        row = [name, dest, str(bit)]
        for query in ("open", "locked", "cover"):
            dut = render(design, "open" if query == "open" else "locked")
            row.append(check(args.out / query / name, instrument(dut, dest, bit, query)))
        print(*row, flush=True)
        result.append(row)
    with (args.out / "formal.csv").open("w") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["register", "capture", "bit", "open", "locked", "cover"])
        writer.writerows(result)
    with (HERE / "expected.csv").open() as f:
        if result != list(csv.reader(f))[1:]:
            raise SystemExit("Results differ from expected.csv")


if __name__ == "__main__":
    main()
