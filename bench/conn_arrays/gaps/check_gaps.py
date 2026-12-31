"""Check bit dependencies with one-bit differences between two copies of an RTL design."""

import argparse
import csv
import json
import re
import shutil
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
SOURCE = "top.tx.q"
DESTS = ("top.rx.d", "top.other.d")


def labels():
    with (HERE / "labels.csv").open(newline="") as stream:
        rows = list(csv.reader(stream))[1:]
    if [row[0] for row in rows] != list(map(str, range(8))):
        raise ValueError("Expected eight configurations")
    for mode, name, rx, other in rows:
        bits = [list(map(int, field.split())) for field in (rx, other)]
        if any(word != sorted(set(word)) or set(word) - set(range(9)) for word in bits):
            raise ValueError(f"Malformed support for {name}")
        yield mode, name, [set(word) for word in bits]


def cases():
    """Yield the mode, name and (source, bit, destination, bit) dependencies."""
    for mode, name, bits in labels():
        yield (
            mode,
            name,
            [(SOURCE, bit, dest, 0) for dest, word in zip(DESTS, bits, strict=True) for bit in sorted(word)],
        )


def executable(name):
    path = shutil.which(name)
    if not path:
        raise FileNotFoundError(name)
    return Path(path).absolute()


def support(yosys, tmp, files, width, outputs, *, setup=""):
    script = [f"read_slang --top changed -DSYNTHESIS -I. {' '.join(files)}", "prep -top changed -flatten"]
    if setup:
        script.extend(["async2sync", "opt"])
    else:
        script.append("sat -verify -prove wired 1")
    for pin in outputs:
        for bit in range(width):
            script.append(f"sat {setup or '-set'} flip {width}'h{1 << bit:x} -prove {pin} 0")
    (tmp / "check.ys").write_text("\n".join(script) + "\n")
    run = subprocess.run(
        [yosys, "-m", "slang", "-s", "check.ys"],
        cwd=tmp,
        stdout=subprocess.PIPE,
        text=True,
        check=True,
        timeout=120,
    )
    # A counterexample to equality witnesses a dependency for that bit.
    outcomes = re.findall(r"SAT proof finished - (?:no )?model found: (FAIL|SUCCESS)!", run.stdout)
    if not setup and (not outcomes or outcomes.pop(0) != "SUCCESS"):
        raise ValueError("Unexpected wiring at the fixture boundary")
    if len(outcomes) != width * len(outputs):
        raise ValueError("Missing or unrecognized Yosys SAT results")
    return [{i for i in range(width) if outcomes[k * width + i] == "FAIL"} for k in range(len(outputs))]


def verify(yosys, rtl, mode):
    wrapper = f"""
module changed(input wire [8:0] bus, flip, output wire main_diff, tag_diff, wired);
  top #(.MODE({mode})) a(bus, , );
  top #(.MODE({mode})) b(bus ^ flip, , );
  top #(.MODE({0 if mode == "1" else mode})) reference(bus, , );
  assign wired = a.tx.q == bus && a.rx.d == reference.rx.d && a.other.d == reference.other.d;
  assign main_diff = a.rx.d ^ b.rx.d;
  assign tag_diff = a.other.d ^ b.other.d;
endmodule
"""
    with TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        (tmp / "gaps.sv").write_text(rtl + wrapper)
        return support(yosys, tmp, ["gaps.sv"], 9, ["main_diff", "tag_diff"])


def run_svlens(tool, tmp, files):
    cmd = [
        tool,
        "conn",
        "--single-unit",
        "-DSYNTHESIS",
        "-I.",
        *files,
        "--top",
        "top",
        "--format",
        "json",
        "-o",
        "out",
    ]
    subprocess.run(cmd, cwd=tmp, check=True, stdout=subprocess.PIPE, timeout=45)
    return json.loads((tmp / "out/connect_report.json").read_text())["connections"]


def compare(rows, source, dests, expected):
    """Count explicitly attributed source bits at the named scalar destinations."""
    found = {dest: set() for dest in dests}
    hits, unspecified = set(), set()
    for row in rows:
        if row["source"] != source or row["dest"] not in found:
            continue
        dest = row["dest"]
        hits.add(dest)
        if "source_bits" in row:
            span = row["source_bits"]
            if row.get("dest_bits") != {"low": 0, "high": 0}:
                raise ValueError("Expected scalar destination")
            found[dest].update(range(span["low"], span["high"] + 1))
        elif not row.get("selector_bits"):
            unspecified.add(dest)
        for sel in row.get("selector_bits", []):
            if sel["dest_bits"] != [{"low": 0, "high": 0}]:
                raise ValueError("Expected scalar selector destination")
            if "source_bit" in sel:
                found[dest].add(sel["source_bit"])
            else:
                unspecified.add(dest)
    ok = True
    for dest, want in zip(dests, expected, strict=True):
        got = found[dest]
        state = "present" if dest in hits else "absent"
        if dest in unspecified:
            state += ", includes unspecified source bits"
        print(
            f"  {dest} ({state}): {len(got & want)}/{len(want)} explicit, "
            f"missing {sorted(want - got)}, extra {sorted(got - want)}"
        )
        ok &= (dest in hits) == bool(want) and got == want
    return ok


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("yosys", nargs="?", default="yosys")
    parser.add_argument("--svlens")
    parser.add_argument("--strict", action="store_true", help="Fail on missing or extra svlens evidence")
    args = parser.parse_args()
    ok = True
    tool = executable(args.yosys)
    text = (HERE / "gaps.sv").read_text()
    mutations = {
        "grouped": ("case (r.size)", "case ({1'b0, r.size[0]})"),
        "guard": ("if (r.valid) pass = &r.mask;", "if (r.valid) pass = &r.mask[2:0];"),
        "both": ("echo = r.tag;", "echo = r.mask[0];"),
        "tied": ("pass = 0;", "pass = r.upper;"),
    }
    for mode, name, expected in labels():
        actual = verify(tool, text, mode)
        if actual != expected:
            raise ValueError((name, expected, actual))
        if name in mutations and verify(tool, text.replace(*mutations[name]), mode) == expected:
            raise ValueError(f"Undetected RTL mutation in {name}")
        if args.svlens:
            with TemporaryDirectory() as scratch:
                rows = run_svlens(
                    executable(args.svlens), Path(scratch), [HERE / "gaps.sv", f"-GMODE={mode}"]
                )
            print(name)
            ok &= compare(rows, "top.tx.q[8:0]", DESTS, expected)
    present = sum(len(items) for _, _, items in cases())
    print(
        f"Verified 8 modes, {present} dependencies, {144 - present} exclusions, rejected four RTL mutations"
    )
    if args.strict and not ok:
        raise SystemExit(1)
