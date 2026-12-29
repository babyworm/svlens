"""Measure exact source support for an isolated packed request checker."""

import argparse
import csv
import hashlib
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from gaps.check_gaps import compare, executable, run_svlens, support
from gaps.check_gpio import ERROR, WRITE

SOURCE = "top.tx.q"
DEST = "top.rx.d"
DESTS = (DEST,)
COMMAND = set(range(8, 17)) | set(range(54, 90)) | set(range(103, 107))
ORIGINAL = """
module producer(input logic [106:0] d, output tlul_pkg::tl_h2d_t q);
    assign q = tlul_pkg::tl_h2d_t'(d);
endmodule
module sink(input logic d, output logic q);
    assign q = d;
endmodule
module top(input logic [106:0] bus, output logic result);
    tlul_pkg::tl_h2d_t req;
    wire err;
    producer tx(bus, req);
    tlul_cmd_intg_chk u_cmd(.tl_i(req), .err_o(err));
    sink rx(err, result);
endmodule
"""


def cases():
    """Yield MODE, name and directed port-bit labels in the gaps format."""
    with (HERE / "labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if [row["mode"] for row in rows] != list(map(str, range(10))):
        raise ValueError("Expected ten packed request configurations")
    for row in rows:
        bits = list(map(int, row["offsets"].split()))
        if not bits or bits != sorted(set(bits)) or not set(bits) <= set(range(13)):
            raise ValueError(f"Unexpected source offsets for {row['name']}")
        yield row["mode"], row["name"], [(SOURCE, bit, DEST, 0) for bit in bits]


def probe(mode=None):
    # Pin the internal word independently of both the final mask and the
    # producer's packed type. Exchanging two fields can preserve support.
    width = 107 if mode is None else 13
    parameter = "" if mode is None else f"#(.MODE({mode}))"
    reference = ""
    checks = ["a.tx.q == bus"]
    if mode is None:
        checks.append("a.u_cmd.u_chk.data_i == {bus[14:8], 16'b0, bus[16:15], bus[89:58], bus[105:103], bus[57:54]}")
    else:
        pin = {"2": "local_checks.word", "3": "local_checks.word",
               "8": "alias_checks.u_p.d_i", "9": "padded_checks.u_p.d_i"}.get(mode, "port_checks.u_p.d_i")
        checks.extend([
            "a.u_cmd." + pin + " == {bus[2:1], 2'b0, bus[3], bus[8:6], bus[11:10], bus[5:4]}",
            "a.u_cmd.p[0] == ^{bus[1], bus[4], bus[6], bus[8], bus[10]}",
            "a.u_cmd.p[1] == ^{bus[2], bus[3], bus[5], bus[7], bus[11]}",
        ])
        if mode in ("1", "2", "3", "8", "9"):
            reference = "top #(.MODE(0)) baseline(bus, );"
            checks.append("a.rx.d == baseline.rx.d")
    wired = " && ".join(f"({check})" for check in checks)
    return f"""
module changed(input wire [{width-1}:0] bus, flip, output wire diff, wired);
    top {parameter} a(bus, );
    top {parameter} b(bus ^ flip, );
    {reference}
    assign wired = {wired};
    assign diff = a.rx.d ^ b.rx.d;
endmodule
"""


def verify(yosys, rtl, mode):
    with TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        (tmp / "test.sv").write_text(rtl + probe(mode))
        return support(yosys, tmp, ["test.sv"], 13, ["diff"])[0]


def command_files(checkout, tmp):
    # Reuse the GPIO fixture's pinned source list. No register block or SoC
    # elaboration is needed to inspect this one combinational output.
    modules = ["top_pkg.sv", "prim_util_pkg.sv", "prim_secded_pkg.sv", "tlul_pkg.sv",
               "prim_secded_64_57_dec.sv", "tlul_cmd_intg_chk.sv"]
    wanted = set(modules) | {"prim_assert.sv", "prim_assert_dummy_macros.svh"}
    for line in (HERE.parent / "gaps/sources.sha256").read_text().splitlines():
        digest, rel = line.split()
        name = Path(rel).name
        if name not in wanted:
            continue
        data = (checkout / rel).read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Unexpected source revision for {rel}")
        (tmp / name).write_bytes(data)
        wanted.remove(name)
    if wanted:
        raise ValueError(f"Missing source digests for {sorted(wanted)}")
    return modules


def check_original(checkout, yosys, tool=None):
    with TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        files = command_files(checkout, tmp) + ["probe.sv"]
        (tmp / "probe.sv").write_text(ORIGINAL + probe())
        observed, = support(yosys, tmp, files, 107, ["diff"])
        if observed != COMMAND:
            raise ValueError(f"Unexpected command-check dependencies: {sorted(observed ^ COMMAND)}")
        if observed | ERROR != WRITE:
            raise ValueError("The two checker labels no longer cover the GPIO write label")
        print(f"Verified {len(observed)} dependencies and {107 - len(observed)} exclusions at tlul_cmd_intg_chk.err_o")
        if tool:
            # The original checker intentionally leaves two decoder outputs open.
            (tmp / "probe.sv").write_text(ORIGINAL)
            rows = run_svlens(tool, tmp, [*files, "--fail-on", "error"])
            return compare(rows, SOURCE + "[106:0]", DESTS, [COMMAND])
    return True


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--opentitan", type=Path, help="Also check the original command checker")
    parser.add_argument("--svlens", help="Compare connection evidence with the fixed labels")
    parser.add_argument("--strict", action="store_true", help="Fail on missing or extra svlens evidence")
    args = parser.parse_args()
    yosys = executable(args.yosys)
    tool = executable(args.svlens) if args.svlens else None
    ok, total = True, 0
    path = HERE / "check_bits.sv"
    rtl = path.read_text()
    for mode, name, labels in cases():
        expected = {bit for _, bit, _, _ in labels}
        if verify(yosys, rtl, mode) != expected:
            raise ValueError(f"Unexpected dependencies for {name}")
        total += len(expected)
        if tool:
            with TemporaryDirectory() as scratch:
                rows = run_svlens(tool, Path(scratch), [path, f"-GMODE={mode}", "--fail-on", "error"])
            print(name)
            ok &= compare(rows, SOURCE + "[12:0]", DESTS, [expected])
    print(f"Verified ten configurations, {total} dependencies and {130 - total} exclusions")
    if args.opentitan:
        ok &= check_original(args.opentitan, yosys, tool)
    if args.strict and not ok:
        raise SystemExit(1)
