"""Derive bounded progress labels from the public mailbox RTL with Yosys and ABC."""

import argparse
import json
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
DESIGNS = ("birch", "cedar", "dune", "birch_drop_zero")


def edit(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"expected one occurrence of {old!r}")
    return text.replace(old, new)


def design(name):
    """Return the two-clock RTL for a named reference case."""
    if name not in DESIGNS:
        raise ValueError(name)
    top = name.split("_")[0]
    rtl = (HERE.parent / "rtl" / f"{top}.sv").read_text()
    if top == "birch":
        rtl = edit(rtl, "if (offer) payload", "if (accept) payload")
        if name == "birch_drop_zero":
            rtl = edit(rtl, "take = allow &&", "take = allow && payload[0] &&")
    elif top == "dune":
        rtl = edit(rtl, "published <= msg;", "published <= stage;")
    return rtl


def harness(name, free):
    # These designs use src and dst only as posedge triggers. Replace
    # both triggers with a single step and separate FF update enables.
    rtl = edit(design(name), "input logic src, dst,", "input logic clk, src, dst,")
    for clk in ("src", "dst"):
        rtl = edit(rtl, f"always_ff @(posedge {clk}) begin",
                   f"always_ff @(posedge clk) if (!rst_n || {clk}) begin")
    # Merge edge times over one common period in half-nanosecond ticks.
    times = [(t, "1") for t in range(0, 260, 20)] + [(t, "0") for t in range(1, 260, 26)]
    order = "".join(bit for _, bit in sorted(times, reverse=True))
    monitor = (HERE / "monitor.sv.in").read_text()
    return rtl + monitor.replace("DUT", name.split("_")[0]).replace("PERIODIC", order).replace(
        "FREE_CLOCKS", str(int(free)))


def verify(work, name, model):
    folder = work / f"{name}-{model}"
    folder.mkdir()
    (folder / "design.sv").write_text(design(name))
    (folder / "check.sv").write_text(harness(name, model == "free"))

    def run(label, command):
        proc = subprocess.run(command, cwd=folder, timeout=60, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (folder / f"{label}.log").write_text(proc.stdout)
        if proc.returncode:
            raise RuntimeError(proc.stdout[-500:])
        return proc.stdout

    def yosys(label, script):
        prefix = "read_verilog -sv check.sv; prep -top monitor -flatten; check -assert; "
        return run(label, ["yosys", "-p", prefix + script])

    # Require a legal acceptance on the first post-reset source edge.
    cover = yosys("cover", "sat -seq 2 -set-at 2 src 1 -set-at 2 allow 1 -set-at 2 accept 1 -show accept")
    if "SAT solving finished - model found" not in cover:
        raise RuntimeError(f"No eligible acceptance for {folder.name}")
    yosys("aig", "techmap; opt; dffunmap; aigmap; opt_clean; setundef -zero; "
          "write_aiger -zinit -symbols check.aig")
    proof = run("pdr", ["yosys-abc", "-c", "read_aiger check.aig; pdr"])
    first = None
    if "Property proved" not in proof:
        if "asserted in frame" not in proof:
            raise RuntimeError(proof[-500:])
        # PDR need not return a shortest witness. Search from the earliest
        # possible deadline, including one extra step for the reset.
        for edges in range(11, 24):
            result = yosys(f"sat-{edges}", f"sat -prove bad 0 -seq {edges + 1} "
                           "-show src,allow,offer,msg,accept,take,pending,rst_n,s,d,bad -dump_vcd trace.vcd")
            if "model found: FAIL!" in result:
                first = edges
                break
            if "no model found: SUCCESS!" not in result:
                raise RuntimeError(result[-500:])
        if first is None:
            raise RuntimeError(f"No short SAT witness for {folder.name}")
    return dict(design=name, clock_model=model, status="proven" if first is None else "violated",
                first_failure_edges=first)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts", type=Path, help="new output directory for RTL, logs, AIGs and traces")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work = args.artifacts or Path(tmp)
        if args.artifacts:
            work.mkdir()
        rows = [verify(work, name, model) for model in ("free", "periodic") for name in DESIGNS]
    print(json.dumps(dict(progress=dict(progress_allow="allow", progress_source_edges=4, progress_dest_edges=6),
                          periods_ns=dict(src=10, dst=13), cases=rows), indent=2))


if __name__ == "__main__":
    main()
