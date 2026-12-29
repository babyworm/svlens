"""Verify the request bits that can change a GPIO-style register select."""

import argparse
import csv
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from gaps.check_gaps import compare, executable, run_svlens, support
from gaps.check_gpio import stage

SOURCE = "top.tx.q"
DEST = "top.rx.d"
GPIO = {60, 61, 62, 63}


def cases():
    """Yield mode string, name and (source, bit, destination, bit) dependencies."""
    with (HERE / "labels.csv").open(newline="") as stream:
        rows = list(csv.reader(stream))[1:]
    if [row[0] for row in rows] != list(map(str, range(8))):
        raise ValueError("Expected eight modes")
    for mode, name, field in rows:
        bits = list(map(int, field.split()))
        if bits != sorted(set(bits)) or set(bits) - set(range(107)):
            raise ValueError(f"Bad bit offsets for {name}")
        yield mode, name, [(SOURCE, bit, DEST, 0) for bit in bits]


def probe(mode):
    param = "" if mode is None else f"#(.MODE({mode}))"
    reference, check = "", ""
    if mode in {"1", "2"}:
        reference = "top #(.MODE(0)) ref0(bus, );"
        check = " && a.rx.d == ref0.rx.d"
    elif mode in {"0", None}:
        check = " && a.rx.d == (bus[63:60] == 4'hf)"
    return f"""
module changed(input wire [106:0] bus, flip, output wire diff, wired);
  top {param} a(bus, );
  top {param} b(bus ^ flip, );
  {reference}
  assign wired = a.tx.q == bus && a.u.addr_o == {{bus[63:60], 2'b00}}{check};
  assign diff = a.rx.d ^ b.rx.d;
endmodule
"""


def gpio_cut(tmp):
    # The shared source hashes pin these lines. Keep only word alignment
    # and the full register decoder, with no parallel transaction checks.
    def lines(name, start, end):
        return "\n".join((tmp / name).read_text().splitlines()[start - 1 : end])

    return f"""
module source(input tlul_pkg::tl_h2d_t d, output tlul_pkg::tl_h2d_t q);
  assign q = d;
endmodule
module word_address(input tlul_pkg::tl_h2d_t tl_i, output logic [5:0] addr_o);
  localparam int RegAw = gpio_reg_pkg::BlockAw;
  {lines("tlul_adapter_reg.sv", 64, 68)}
endmodule
module sink(input logic d, output logic q);
  assign q = d;
endmodule
module top(input tlul_pkg::tl_h2d_t bus, output logic selected);
  import gpio_reg_pkg::*;
  tlul_pkg::tl_h2d_t r;
  logic [5:0] reg_addr;
  source tx(bus, r);
  word_address u(r, reg_addr);
  {lines("gpio_reg_top.sv", 581, 600)}
  sink rx(addr_hit[15], selected);
endmodule
"""


def check(tmp, yosys, files, rtl, mode, name, expected, svlens):
    def measure(text):
        (tmp / "probe.sv").write_text(text + probe(mode))
        return support(yosys, tmp, [*files, "probe.sv"], 107, ["diff"])[0]

    actual = measure(rtl)
    if actual != expected:
        raise ValueError((name, expected, actual))
    mutations = {
        "both": ("r.address[6:5]", "r.address[7:6]"),
        "overwrite": ("hit[15] = 1'b0;", ""),
        "neighbor": ("hit[14] =", "hit[15] ="),
        "split": ("offset[5:4]", "offset[3:2]"),
    }
    if name in mutations and measure(rtl.replace(*mutations[name])) == expected:
        raise ValueError(f"Mutation escaped in {name}")
    if not svlens:
        return True
    (tmp / "probe.sv").write_text(rtl)
    flags = [] if mode is None else [f"-GMODE={mode}"]
    rows = run_svlens(svlens, tmp, [*files, "probe.sv", *flags])
    print(name)
    return compare(rows, SOURCE + "[106:0]", [DEST], [expected])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("yosys", nargs="?", default="yosys")
    parser.add_argument("--checkout", type=Path, help="Also verify the pinned GPIO decoder")
    parser.add_argument("--svlens")
    parser.add_argument("--strict", action="store_true", help="Fail on missing or extra svlens evidence")
    args = parser.parse_args()
    tool = executable(args.yosys)
    binary = executable(args.svlens) if args.svlens else None
    text = (HERE / "decode.sv").read_text()
    ok = True
    for mode, name, items in cases():
        with TemporaryDirectory() as scratch:
            bits = {bit for _, bit, _, _ in items}
            ok &= check(Path(scratch), tool, [], text, mode, name, bits, binary)
    print("Verified eight modes, two equivalences and four wiring mutations with Yosys")
    if args.checkout:
        with TemporaryDirectory() as scratch:
            tmp = Path(scratch)
            files = stage(args.checkout, tmp)
            packages = files[: files.index("tlul_pkg.sv") + 1] + ["gpio_reg_pkg.sv"]
            ok &= check(tmp, tool, packages, gpio_cut(tmp), None, "gpio", GPIO, binary)
        print("Verified four dependencies and 103 exclusions for the original GPIO decoder")
    if args.strict and not ok:
        raise SystemExit(1)
