"""Verify timer and Ibex port mappings with pinned OpenTitan RTL and optional svlens reports."""

import argparse
import csv
import hashlib
import json
import re
import shutil
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path
from tempfile import TemporaryDirectory

if __package__:
    from .check_patterns import HERE, roots
else:
    from check_patterns import HERE, roots

INSTANCES = {
    "u_rv_timer": "timer",
    "u_rv_core_ibex.u_core.u_ibex_core": "ibex",
    "u_rv_core_ibex.u_core.gen_lockstep.u_ibex_lockstep.u_shadow_core": "ibex",
}


def labels():
    result = defaultdict(lambda: defaultdict(list))
    with (HERE / "sites.csv").open(newline="") as rows:
        for site, src, low, dst, start, width in list(csv.reader(rows))[1:]:
            bits = result[site][src, dst]
            if len(bits) != int(start):
                raise ValueError(f"Noncontiguous label for {dst}")
            bits.extend(range(int(low), int(low) + int(width)))
    return result


def timer_cut(rtl):
    # Preserve the original declarations, assignments and timer_core binding.
    lines = rtl.splitlines()
    wiring = "\n".join(
        "\n".join(lines[i - 1 : j]) for i, j in ((19, 39), (55, 57), (63, 64), (76, 76), (94, 112))
    )
    return (
        """module producer(input wire [154:0] bus, output rv_timer_reg_pkg::rv_timer_reg2hw_t reg2hw);
    assign reg2hw = rv_timer_reg_pkg::rv_timer_reg2hw_t'(bus);
endmodule
module top(input wire clk_i, rst_ni, input wire [154:0] bus,
           output wire tick_o, intr_o, output wire [63:0] sum);
"""
        + wiring
        + """
    producer u_reg(bus, reg2hw);
    assign tick_o = tick[0];
    assign intr_o = intr_timer_set[0];
    assign sum = mtime_d[0];
endmodule
"""
    )


def stage(checkout, tmp):
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        data = (checkout / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Unexpected OpenTitan revision for {name}")
        (tmp / Path(name).name).write_bytes(data)
    (tmp / "timer_cut.sv").write_text(timer_cut((tmp / "rv_timer.sv").read_text()))
    shutil.copy(HERE / "ibex_probe.sv", tmp)
    return {
        "timer": ["rv_timer_reg_pkg.sv", "timer_core.sv", "timer_cut.sv"],
        "ibex": ["ibex_pkg.sv", "ibex_alu.sv", "ibex_multdiv_fast.sv", "ibex_ex_block.sv", "ibex_probe.sv"],
    }


def verify(tmp, yosys, files, expected):
    script = f"read_slang --top top -DSYNTHESIS -I. {' '.join(files)}; proc; flatten; write_json nets.json"
    subprocess.run([yosys, "-q", "-m", "slang", "-p", script], cwd=tmp, check=True, timeout=45)
    module = json.loads((tmp / "nets.json").read_text())["modules"]["top"]
    nets = roots(module, allow_logic=True)
    bus = nets["bus"]
    if len(set(bus)) != len(bus) or not all(isinstance(bit, int) for bit in bus):
        raise ValueError("Expected independent inputs")
    for (src, dst), offsets in expected.items():
        if nets[src] != bus or nets[dst] != [bus[i] for i in offsets]:
            raise ValueError(f"Yosys disagrees at {src} -> {dst}")


def compare(rows, scopes, expected):
    gold = {
        (prefix + "." + src, prefix + "." + dst): offsets
        for prefix, site in scopes.items()
        for (src, dst), offsets in expected[site].items()
    }
    actual = defaultdict(Counter)
    for row in rows:
        key = tuple(re.sub(r"\[\d+:\d+\]$", "", row[k]) for k in ("source", "dest"))
        if key not in gold or row["kind"] != "direct":
            continue
        if "source_bits" not in row or "dest_bits" not in row:
            continue
        src, dst = row["source_bits"], row["dest_bits"]
        a, b = src["low"], dst["low"]
        length = src["high"] - a + 1
        if not 0 < length <= 155 or length != dst["high"] - b + 1:
            raise ValueError("Invalid direct range")
        actual[key].update((b + i, a + i) for i in range(length))
    matched = 0
    wrong = []
    for pair, offsets in gold.items():
        want = Counter(enumerate(offsets))
        matched += sum((want & actual[pair]).values())
        if want != actual[pair]:
            wrong.append(pair[1])
    print(
        f"{len(gold) - len(wrong)}/{len(gold)} exact port pairs, {matched}/{sum(map(len, gold.values()))} matching bits"
    )
    for dest in wrong:
        print(f"  Missing or inexact: {dest}")
    return not wrong


def run_svlens(tmp, binary, files, site):
    cmd = [
        binary,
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
        site,
    ]
    proc = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True, check=False, timeout=45)
    if proc.returncode not in range(255):
        raise RuntimeError(proc.stderr)
    return json.loads((tmp / site / "connect_report.json").read_text())["connections"]


def executable(name):
    path = shutil.which(name)
    if not path:
        raise FileNotFoundError(name)
    return Path(path).absolute()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path)
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--svlens", help="Run only the two small RTL cuts")
    parser.add_argument("--report", type=Path, help="Existing top_earlgrey connect_report.json")
    parser.add_argument(
        "--strict", action="store_true", help="Fail if any svlens bit correspondence is missing or wrong"
    )
    args = parser.parse_args()
    expected = labels()
    ok = True
    with TemporaryDirectory() as d:
        tmp = Path(d)
        for site, files in stage(args.checkout, tmp).items():
            verify(tmp, executable(args.yosys), files, expected[site])
            print(f"Verified {site} RTL with Yosys")
            if args.svlens:
                ok &= compare(run_svlens(tmp, executable(args.svlens), files, site), {"top": site}, expected)
    if args.report:
        sys.path.insert(0, str(HERE.parents[2]))
        from bench.opentitan.array_paths.grade import read_report

        scopes = {f"top_earlgrey.{instance}": site for instance, site in INSTANCES.items()}
        ok &= compare(read_report(args.report), scopes, expected)
    if args.strict and not ok:
        raise SystemExit(1)
