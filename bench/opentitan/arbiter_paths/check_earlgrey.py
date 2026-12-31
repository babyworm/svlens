"""Check the 41-device arbitration inventory against pinned RTL and Yosys SAT."""

import argparse
import hashlib
import re
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

from check_oracle import executable, stage
from earlgrey_score import slots

HERE = Path(__file__).resolve().parent


def crossbar(checkout):
    files = {}
    for line in (HERE.parent / "array_paths/sources.sha256").read_text().splitlines():
        digest, path = line.split()
        name = Path(path).stem
        if name in ("xbar_main", "tlul_socket_1n"):
            data = (checkout / path).read_bytes()
            if hashlib.sha256(data).hexdigest() != digest:
                raise ValueError(f"Unexpected source revision for {path}")
            files[name] = data.decode()
    fanout = re.sub(r"\s+", "", files["tlul_socket_1n"])
    if not all(
        token in fanout for token in ("begin:gen_dfifo", ")fifo_d(", ".tl_d_o(tl_d_o[i])", ".tl_d_i(tl_d_i[i])")
    ):
        raise ValueError("Unexpected device FIFO binding")
    return files["xbar_main"]


def cut(rtl, ports):
    # Keep the actual request/response wiring, M:1 parameters and instances.
    declarations = re.findall(
        r"^  tl_[hd]2[hd]_t tl_(?:sm1_\d+_(?:ds|us)|s1n_\d+_ds)_[dh]2[dh] .*?;", rtl, re.MULTILINE
    )
    wires = rtl.splitlines()[334:456]
    instances = re.findall(r"  tlul_socket_m1 #\([^;]+;", rtl)
    if (len(declarations), len(instances)) != (82, 19):
        raise ValueError("Incomplete crossbar cut")

    branch = [
        "module branch(input wire clk_main_i, rst_main_ni, input wire [40:0] valid, output wire [40:0] ready);",
        "import tlul_pkg::*;",
        *declarations,
        *wires,
        *instances,
    ]
    for index in {p.s1n for p in ports}:
        base = f"tl_s1n_{index}_ds"
        body = rtl.split(f") u_s1n_{index} (")[-1].split(");", 1)[0]
        if not all(
            f".tl_d_{pin}({base}_{bus})" in re.sub(r"\s+", "", body)
            for pin, bus in (("o", "h2d"), ("i", "d2h"))
        ):
            raise ValueError(f"Unexpected device array for u_s1n_{index}")
    for instance in instances:
        socket = int(re.findall(r"u_sm1_(\d+) \(", instance)[0])
        pins = [p for p in ports if p.sm1 == socket]
        config = dict(re.findall(r"\.(\w+)\s+\(([^)]+)\)", instance.split(") u_sm1_")[0]))
        expected = {"M": str(len(pins)), "HReqDepth": f"{4 * len(pins)}'h0", "HRspDepth": f"{4 * len(pins)}'h0"}
        if pins[0].device_depth == 0:
            expected.update(DReqDepth="4'h0", DRspDepth="4'h0")
        else:
            # The pinned tlul_socket_m1 defaults both device depths to two.
            expected.update(DReqPass="1'b0", DRspPass="1'b0")
        if config != expected:
            raise ValueError(f"Unexpected u_sm1_{socket} parameters")
        branch.append(f"assign tl_sm1_{socket}_ds_d2h = 66'd1;")
    for i, p in enumerate(ports):
        link = f"tl_s1n_{p.s1n}_ds"
        host = f"tl_sm1_{p.sm1}_us"
        if (
            f"  assign {host}_h2d[{p.host}] = {link}_h2d[{p.device}];" not in wires
            or f"  assign {link}_d2h[{p.device}] = {host}_d2h[{p.host}];" not in wires
        ):
            raise ValueError(f"Unexpected request/response wiring for {p.path}")
        branch.append(f"assign {link}_h2d[{p.device}] = {{valid[{i}],106'b0}};")
        branch.append(f"assign ready[{i}] = {link}_d2h[{p.device}].a_ready;")

    compare = [
        """endmodule
module changed(input wire clk_i, rst_ni, input wire [40:0] valid, flip,
               output wire [40:0] delta, output wire foreign_any);
    wire [40:0] orig, alt, outside;
    branch u(clk_i, rst_ni, valid, orig);
    branch v(clk_i, rst_ni, valid ^ flip, alt);
    assign delta = orig ^ alt;
    assign foreign_any = |outside;"""
    ]
    for i, p in enumerate(ports):
        group = sum(1 << j for j, q in enumerate(ports) if q.sm1 == p.sm1)
        compare.append(f"    assign outside[{i}] = delta[{i}] & ~(|(flip & 41'h{group:x}));")
    return "\n".join([*branch, *compare, "endmodule"])


def questions(ports):
    # Depth-two device FIFOs keep under_rst high on the first released step.
    sat = (
        "sat -seq 4 -set-at 1 rst_ni 0 -set-at 2 rst_ni 1 -set-at 3 rst_ni 1 -set-at 4 rst_ni 1 "
        "-set-at 1 valid 0 -set-at 2 valid 0 -set-at 1 flip 0 -set-at 2 flip 0 -set-at 3 flip 0 -prove-skip 3"
    )
    # Any combination of outside toggles must leave this socket unchanged.
    yield f"{sat} -prove foreign_any 0 -verify"
    by_host = {(s.sm1, s.host): i for i, s in enumerate(ports)}
    for i, p in enumerate(ports):
        for j, q in enumerate(ports):
            if p.sm1 != q.sm1:
                continue
            warm = 0 if p.host <= q.host else 1 << by_host[p.sm1, p.host - 1]
            yield (
                f"{sat} -set-at 3 valid 41'h{warm:x} -set-at 4 valid 41'h{1 << j:x} "
                f"-set-at 4 flip 41'h{1 << i:x} -prove delta[{j}] 1 -verify"
            )


def prove(checkout, yosys):
    ports = slots()
    rtl = cut(crossbar(checkout), ports)
    checks = list(questions(ports))
    if len(checks) != 92:
        raise ValueError("Expected one isolation check and 91 witnesses")
    with TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        sources = stage(checkout, tmp)
        sources.remove("probe.sv")
        prefix = f"read_slang --top changed {' '.join(sources)} cut.sv\nprep -top changed -flatten\nasync2sync\nopt\n"

        def run(design, commands):
            (tmp / "cut.sv").write_text(design)
            (tmp / "proof.ys").write_text(prefix + "\n".join(commands) + "\n")
            subprocess.run([yosys, "-q", "-m", "slang", "-s", "proof.ys"], cwd=tmp, check=True, timeout=120)

        run(rtl, checks)
        # Inject an extra toggle into a different socket. The isolation check must reject it.
        leaked = rtl.replace("valid ^ flip,", "valid ^ flip ^ (flip << 1),")
        run(leaked, [checks[0].replace("-verify", "-falsify")])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, help="Root of the pinned OpenTitan tree")
    parser.add_argument("--yosys", default="yosys")
    args = parser.parse_args()
    prove(args.checkout, executable(args.yosys))
    print("Verified 41 slots, 91 witnesses, 1,590 isolation controls and one RTL mutation")
