"""Track data, selectors and ignored arguments of automatic routines."""

import argparse
import json
import subprocess
from collections import Counter, defaultdict
from dataclasses import dataclass
from itertools import chain, product
from pathlib import Path
from tempfile import TemporaryDirectory


@dataclass(frozen=True)
class Sample:
    name: str
    rtl: str
    local: bool
    style: str

    @property
    def roles(self):
        return {"p": "data", "t": "control", "u": "absent"}


def cases():
    for name, body in (
        ("simple", "if (l) choose = r; else choose = ~r;"),
        ("block", "if (l) begin choose = r; end else begin choose = ~r; end"),
        ("named", "if (l) begin : a choose = r; end else begin : b choose = ~r; end"),
        ("returns", "if (l) return r; else return ~r;"),
        ("early", "if (l) return r; return ~r;"),
        ("case", "case (l) 1'b1: choose = r; default: choose = ~r; endcase"),
        ("binary", "case (l) 1'b1: choose = r; 1'b0: choose = ~r; endcase"),
        ("case_return", "case (l) 1'b1: return r; default: return ~r; endcase"),
        ("default", "choose = ~r; if (l) choose = r;"),
        ("ternary", "choose = l ? r : ~r;"),
        ("temp", "logic w; w = ~r; if (l) w = r; choose = w;"),
        ("outer", "begin : outer if (l) choose = r; else choose = ~r; end"),
    ):
        helper = f"""    function automatic logic choose(input logic r, l, z);
        {body}
    endfunction
"""
        arg = "input logic r, l, z"
        sites = [
            ("inner", arg, "q <= choose(r, l, z);", "p, t, u"),
            ("actual", "input logic r", "q <= r;", "choose(p, t, u)"),
        ]
        if "return" not in body and "logic w" not in body:
            sites.append(
                (
                    "task",
                    arg,
                    "logic v; " + body.replace("choose", "v") + " q <= v;",
                    "p, t, u",
                )
            )
        for site, inputs, use, actual in sites:
            for domain in ("src", "dst"):
                rtl = f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i, output logic q, u);
    logic p, t;
    always_ff @(posedge {domain}_clk) begin p <= p_i; t <= t_i; end
    always_ff @(posedge src_clk) u <= u_i;
{helper if site != "task" else ""}    task automatic receive({inputs});
        {use}
    endtask
    always_ff @(posedge dst_clk) receive({actual});
endmodule
"""
                yield Sample(f"{name}_{site}_{domain}", rtl, domain == "dst", name)


def two_state_cases():
    for case in cases():
        if case.style != "binary":
            continue
        task = "_task_" in case.name
        name = "v" if task else "choose"
        selector = case.rtl.replace("case (l)", f"bit k; k = l; {name} = z; case (k)")
        yield Sample(
            case.name.replace("binary", "bit_select"),
            selector,
            case.local,
            "bit_select",
        )
        if task:
            result = case.rtl.replace("logic v;", "bit v;")
        else:
            result = (
                case.rtl.replace("case (l)", "bit v; case (l)")
                .replace(": choose =", ": v =")
                .replace("endcase", "endcase choose = v;")
            )
        yield Sample(
            case.name.replace("binary", "bit_result"), result, case.local, "bit_result"
        )


def loop_cases(
    body="for (int i = 0; i < 2; i++) choose = (i == 0) ? z : (l ? r : ~r);",
    name="loop",
):
    """The original pair reads u first and overwrites it on the second trip."""
    for case in cases():
        if case.name.startswith("ternary_inner_"):
            yield Sample(
                case.name.replace("ternary", name),
                case.rtl.replace("choose = l ? r : ~r;", body),
                case.local,
                case.style,
            )


def counted_cases():
    """Equivalent scalar transfers with static trips and a carried value."""
    for name, body in (
        ("zero", "choose = l ? r : ~r; for (int i = 3; i < 2; i++) choose = z;"),
        ("once", "choose = z; for (int i = 5; i <= 5; ++i) choose = l ? r : ~r;"),
        ("descending", "for (int k = 2; k >= 0; --k) begin choose = k ? z : (l ? r : ~r); end"),
        ("stride", "for (int k = 1; k <= 5; k += 2) choose = (k < 5) ? z : (l ? r : ~r);"),
        ("carried", "logic v; v = z; for (int i = 0; i < 3; i++) v = i ? v : (l ? r : ~r); choose = v;"),
    ):
        yield from loop_cases(body, "counted_" + name)


def dynamic_loop_cases():
    """The trip count depends on the input. Use this to test coverage notices."""
    yield from loop_cases(
        "for (int i = 0; i < (l ? 3 : 2); i++) choose = i ? (l ? r : ~r) : z;",
        "dynamic",
    )


def run(cwd, *args):
    p = subprocess.run(
        args, cwd=cwd, capture_output=True, text=True, timeout=15, check=False
    )
    if p.returncode:
        raise ValueError(f"{args[0]} error {p.stdout[-500:]} {p.stderr[-500:]}")
    return p.stdout


def capture(case, cwd, netlist=False):
    source = "net.sv" if netlist else "top.sv"
    lines = ["module tb; logic a, b, x, y, z; wire q, u; top dut(a,b,x,y,z,q,u);"]
    if case.style == "bit_result":
        lines.append("""
    function automatic logic unmatched(input logic selector);
        bit result;
        case (selector)
            1'b0: result = 1;
            1'b1: result = 1;
        endcase
        unmatched = result;
    endfunction
    if (unmatched(1'bx) !== 0 || unmatched(1'bz) !== 0)
        UnexpectedBitDefault fail();
""")
    lines.append("initial begin a=0; b=0;")
    for p, t, u in product("01xz", repeat=3):
        lines.append(
            f"x=1'b{p}; y=1'b{t}; z=1'b{u}; #1 a=1; #1 a=0; #1 b=1; #1 b=0; #1 b=1; #1 b=0;"
        )
        lines.append(f'$display("{p}{t}{u} %b %b", q,u);')
    lines.append("end endmodule")
    (cwd / "tb.sv").write_text("\n".join(lines))
    if case.style == "bit_result" and not netlist:
        run(cwd, "slang", "--top", "tb", source, "tb.sv")
    run(cwd, "iverilog", "-g2012", "-s", "tb", "-o", "sim", source, "tb.sv")
    rows = {}
    for line in run(cwd, "vvp", "sim").splitlines():
        inputs, q, observed_u = line.split()
        p, t, u = inputs
        if observed_u != u:
            raise ValueError(f"{case.name}: wrong unused FF output {line}")
        inv = {"0": "1", "1": "0"}.get(p, "x")
        expected = p if t == "1" else inv
        if t in "xz" and case.style in ("binary", "ternary"):
            expected = "x"
        if case.style == "bit_result" and (t in "xz" or p in "xz"):
            expected = "0"
        # Some Icarus runtimes return X even though their constant
        # evaluator and Slang both initialize the automatic bit to 0.
        runtime_x = case.style == "bit_result" and t in "xz" and q == "x"
        if (
            q != expected
            and not runtime_x
            and (not netlist or set(inputs) <= set("01"))
        ):
            raise ValueError(f"{case.name} {source}: saw {line}, expected q={expected}")
        rows[inputs] = q
    if len(rows) != 64:
        raise ValueError(f"{case.name}: incomplete stimulus")
    binary = {k: v for k, v in rows.items() if set(k) <= set("01")}
    influencing = {
        s
        for i, s in enumerate("ptu")
        if any(
            v != binary[k[:i] + "1" + k[i + 1 :]]
            for k, v in binary.items()
            if k[i] == "0"
        )
    }
    if influencing != {"p", "t"}:
        raise ValueError(f"{case.name}: unexpected binary influence {influencing}")
    return rows


def check_pins(case, cwd, native=False):
    frontend = (
        ["read_verilog -sv"] if native else ["-m", "slang", "read_slang --top top"]
    )
    script = (
        frontend[-1]
        + " top.sv; hierarchy -top top; proc; check -assert; write_json net.json;"
        " write_verilog -noattr net.sv"
    )
    run(cwd, "yosys", "-q", *frontend[:-1], "-p", script)
    module = json.loads((cwd / "net.json").read_text())["modules"]["top"]
    signals = {
        name: net["bits"][0]
        for name, net in module["netnames"].items()
        if len(net["bits"]) == 1
    }
    drivers = {}
    for cell in module["cells"].values():
        for pin, direction in cell["port_directions"].items():
            if direction == "output":
                for lane, wire in enumerate(cell["connections"][pin]):
                    drivers[wire] = cell, lane

    def ff(name, clock):
        cell, lane = drivers[signals[name]]
        ports = cell["connections"]
        if (
            cell["type"] != "$dff"
            or ports["CLK"] != [signals[clock]]
            or cell["parameters"]["CLK_POLARITY"][-1] != "1"
        ):
            raise ValueError(f"{case.name}: unexpected register at {name}: {cell}")
        return ports["D"][lane]

    for launch in case.roles:
        clk = "src_clk" if launch == "u" or not case.local else "dst_clk"
        if ff(launch, clk) != signals[launch + "_i"]:
            raise ValueError(f"{case.name}: unexpected D pin for {launch}")
    starts = {signals[k]: k for k in case.roles}
    hits = defaultdict(set)
    todo = [(ff("q", "dst_clk"), False)]
    seen = set()
    while todo:
        wire, ctrl = todo.pop()
        if (wire, ctrl) in seen or not isinstance(wire, int):
            continue
        seen.add((wire, ctrl))
        if wire in starts:
            hits[starts[wire]].add("control" if ctrl else "data")
            continue
        cell, lane = drivers[wire]
        if cell["type"] not in (
            "$mux",
            "$pmux",
            "$eq",
            "$eqx",
            "$not",
            "$logic_not",
            "$reduce_bool",
            "$buf",
        ):
            raise ValueError(f"{case.name}: unhandled {cell}")
        for pin, bits in cell["connections"].items():
            if cell["port_directions"][pin] == "input":
                todo.extend((b, ctrl or pin == "S") for b in bits)
    observed = {
        s: ("both" if len(hits[s]) > 1 else next(iter(hits[s]), "absent"))
        for s in case.roles
    }
    if observed != case.roles:
        raise ValueError(f"{case.name}: got {observed}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path)
    parser.add_argument("--native", action="store_true")
    args = parser.parse_args()
    if args.save:
        args.save.mkdir(parents=True, exist_ok=True)
    verified = Counter()
    for case in chain(cases(), loop_cases(), counted_cases(), two_state_cases()):
        with TemporaryDirectory() as tmp:
            cwd = Path(tmp)
            (cwd / "top.sv").write_text(case.rtl)
            if args.save:
                (args.save / (case.name + ".sv")).write_text(case.rtl)
            observed = capture(case, cwd)
            check_pins(case, cwd)
            net = capture(case, cwd, netlist=True)
            verified["circuits"] += 1
            verified["rtl"] += len(observed)
            if case.style == "bit_result":
                verified["runtime_default_differences"] += sum(
                    k[1] in "xz" and v == "x" for k, v in observed.items()
                )
            verified["binary_net"] += 8
            verified["xz_differences"] += sum(observed[k] != net[k] for k in observed)
            if args.native and case.style not in ("returns", "early", "case_return"):
                check_pins(case, cwd, native=True)
                net = capture(case, cwd, netlist=True)
                verified["native_circuits"] += 1
                verified["native_binary_net"] += 8
                verified["native_xz_differences"] += sum(
                    observed[k] != net[k] for k in observed
                )
    print("Reference:", verified)


if __name__ == "__main__":
    main()
