"""Prove a two-bit slow-to-fast power-up cause transfer from the pinned IP."""

import argparse
import csv
import hashlib
import json
import re
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
FILELIST = HERE.parent / "filelists/top_earlgrey.f"


def shell(directory, program, command, log):
    run = subprocess.run(
        [program, "-Q", "-m", "slang", "-p", command]
        if program == "yosys"
        else [program, "-c", command],
        cwd=directory,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=40,
        check=False,
    )
    (directory / log).write_text(run.stdout)
    if run.returncode:
        raise ValueError(run.stdout[-900:])
    return run.stdout


def port(direction, bits):
    return {"direction": direction, "bits": bits}


def extract(directory, altered):
    data = json.loads((directory / "net.json").read_bytes())
    m = data["modules"]["pwrmgr"]

    def bits(name):
        return m["netnames"][name]["bits"]

    src = bits("i_slow_fsm.cause_q")
    dst = bits("i_cdc.pwrup_cause_o")
    load = bits("i_cdc.pwrup_cause_chg")
    toggle = bits("i_cdc.pwrup_cause_toggle_q")
    slow = bits("i_slow_fsm.cause_toggle_q")
    domains = (("clk_i", "rst_ni"), ("clk_slow_i", "rst_slow_ni"))
    pins = {name for pair in domains for name in pair}
    env = [
        bit
        for name, p in m["ports"].items()
        if p["direction"] == "input" and name not in pins
        for bit in p["bits"]
    ]
    q, d, reset, mask = [], [], [], []
    allowed = {
        "$reduce_xor",
        "$mux",
        "$reduce_or",
        "$not",
        "$logic_or",
        "$logic_and",
        "$ne",
        "$shl",
        "$eq",
        "$and",
        "$pmux",
        "$logic_not",
        "$or",
        "$xor",
        "$reduce_and",
    }
    clocks = set(bits("clk_i") + bits("clk_slow_i"))
    if m.get("memories"):
        raise ValueError("Unexpected RAM")
    for name, c in list(m["cells"].items()):
        if any(
            clocks.intersection(v) for k, v in c["connections"].items() if k != "CLK"
        ):
            raise ValueError("Clock used as data")
        if c["type"] in allowed:
            continue
        if c["type"] != "$aldff":
            raise ValueError("Unknown cell or unmodelled state")
        con = c["connections"]
        par = c["parameters"]
        (domain,) = [
            i
            for i, (clk, rst) in enumerate(domains)
            if bits(clk) == con["CLK"] and bits(rst) == con["ALOAD"]
        ]
        if (
            int(par["CLK_POLARITY"], 2) != 1
            or int(par["ALOAD_POLARITY"], 2) != 0
            or set(con["AD"]) - {"0", "1"}
        ):
            raise ValueError("Unsupported clock or asynchronous reset")
        q += con["Q"]
        d += con["D"]
        reset += con["AD"]
        mask += str(domain) * len(con["Q"])
        del m["cells"][name]
    if (
        len(q) != 227
        or len(set(q)) != len(q)
        or len(src) != 2
        or len(dst) != 2
        or any(mask[q.index(x)] != "1" for x in src)
        or any(mask[q.index(x)] != "0" for x in dst)
    ):
        raise ValueError("Unexpected power-manager state layout")
    (gate,) = [
        c["connections"]
        for c in m["cells"].values()
        if c["type"] == "$xor" and c["connections"]["Y"] == load
    ]
    if gate["B"] != toggle or gate["A"] != bits("i_cdc.pwrup_cause_toggle_q2"):
        raise ValueError("Unexpected load predicate")
    (mux,) = [
        c["connections"]
        for c in m["cells"].values()
        if c["type"] == "$mux" and c["connections"]["Y"] == [d[q.index(x)] for x in dst]
    ]
    if mux["A"] != dst or mux["B"] != src or mux["S"] != load:
        raise ValueError("Unexpected capture mux")
    if altered:
        gate["B"] = slow
    m["ports"] = {
        "env": port("input", env),
        "q": port("input", q),
        "d": port("output", d),
        "load": port("output", load),
        "src": port("output", src),
        "dst": port("output", dst),
    }
    for name in pins:
        m["ports"][name] = port("input", bits(name))
    m["netnames"] = {}
    (directory / ("bypass.json" if altered else "normal.json")).write_text(
        json.dumps(data)
    )
    return f"""module monitor(input fast, slow, input [{len(env) - 1}:0] env, output bad);
    reg [{len(q) - 1}:0] q = {len(q)}'b{"".join(reset[::-1])};
    wire [{len(q) - 1}:0] d;
    wire [1:0] src,dst;
    wire load;
    pwrmgr dut(.env(env),.q(q),.d(d),.load(load),.src(src),.dst(dst),
       .clk_i(fast),.clk_slow_i(slow),.rst_ni(1'b1),.rst_slow_ni(1'b1));
    localparam [{len(q) - 1}:0] IS_SLOW={len(q)}'b{"".join(mask[::-1])};
    wire [{len(q) - 1}:0] update=(slow ? IS_SLOW : 0) | (fast ? ~IS_SLOW : 0);
    wire [1:0] src_d = {{d[{q.index(src[1])}], d[{q.index(src[0])}]}};
    always @($global_clock) q <= (q & ~update) | (d & update);
    window check_window(.fast(fast), .slow(slow), .load(load),
       .src(src[BIT]), .src_d(src_d[BIT]), .dst(dst[BIT]), .QUERY(bad));
endmodule
""" + (HERE / "window.sv").read_text()


def outcome(log, witness):
    proof = "Property proved." in log and re.search(
        r"Verification of invariant with [0-9]+ clauses was successful", log
    )
    failed = re.findall(r"was asserted in frame (\d+)", log)
    if proof and not failed and not witness.exists():
        return "proved"
    if not proof and len(failed) == 1 and witness.exists():
        text = witness.read_text()
        length = re.findall(r"^# COUNTEREXAMPLE LENGTH: (\d+)$", text, re.MULTILINE)
        if (
            length == [str(int(failed[0]) + 1)]
            and "# FALSIFYING OUTPUTS: bad" in text
            and text.rstrip().endswith("# DONE")
            and f"fast@{failed[0]}=1" in text.splitlines()
        ):
            return "witness"
    raise ValueError("Incomplete ABC proof or witness")


def prove(filelist, out):
    out.mkdir(parents=True, exist_ok=True)
    (out / "labels.csv").unlink(missing_ok=True)
    local = out / "top_earlgrey.f"
    files = filelist.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        (path,) = [Path(f) for f in files if f.endswith("/" + suffix)]
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError("Unexpected RTL: " + suffix)
    if local.is_symlink() and local.resolve() != filelist.resolve():
        raise ValueError("Unexpected filelist symlink")
    if local.resolve() != filelist.resolve():
        local.write_text(filelist.read_text())
    shell(
        out,
        "yosys",
        "read_slang --top pwrmgr --single-unit --ignore-assertions -F top_earlgrey.f; hierarchy -top pwrmgr; proc; opt_clean; check -assert; write_json net.json",
        "elab.log",
    )
    model = extract(out, False)
    extract(out, True)
    rows = []
    for bit in (0, 1):
        row = [
            "top_earlgrey.u_pwrmgr_aon.i_slow_fsm.cause_q",
            "top_earlgrey.u_pwrmgr_aon.i_cdc.pwrup_cause_o",
            bit,
        ]
        for query in ("hold", "changed_capture", "bypass"):
            name = f"{query}_{bit}"
            sources = "bypass" if query == "bypass" else "normal"
            port_name = "violation" if query == "hold" else query
            (out / f"{name}.sv").write_text(
                model.replace("BIT", str(bit)).replace("QUERY", port_name)
            )
            shell(
                out,
                "yosys",
                f"read_json {sources}.json; setundef -anyseq; read_verilog -sv -formal {name}.sv; prep -top monitor -flatten; opt; techmap; opt; dffunmap; simplemap; aigmap; opt_clean; check -assert; write_aiger -zinit -symbols {name}.aig",
                name + ".log",
            )
            witness = out / (name + ".txt")
            witness.unlink(missing_ok=True)
            log = shell(
                out,
                "yosys-abc",
                f"read_aiger {name}.aig; pdr -T 25; write_cex -n {name}.txt",
                name + ".pdr",
            )
            result = outcome(log, witness)
            print(bit, query, result, flush=True)
            row.append(result)
        rows.append(row)
    if any(row[3:] != ["proved", "witness", "witness"] for row in rows):
        raise ValueError("Unexpected proof or missing control")
    with (out / "labels.csv").open("w", newline="") as f:
        csv.writer(f, lineterminator="\n").writerows(
            [["source", "dest", "bit", "hold", "changed_capture", "bypass"], *rows]
        )


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("out", type=Path)
    prove(FILELIST, p.parse_args().out)
