"""Verify both structural reachability and one-step FF influence in OpenTitan SPI."""

import argparse
import csv
import hashlib
import json
import shutil
import subprocess
import sys
from functools import cache
from itertools import permutations
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
TOP = "spi_host_fsm"


def labels():
    pairs = {}
    with (HERE / "labels.csv").open() as stream:
        for row in csv.DictReader(stream):
            pair = row["source"], row["dest"]
            values = row["structural"], row["functional"]
            if pair in pairs or values not in (("1", "1"), ("1", "0"), ("0", "0")):
                raise ValueError(f"Invalid label for {pair}")
            pairs[pair] = values[0] == "1", values[1] == "1"
    names = {n for pair in pairs for n in pair}
    if len(names) != 26 or set(pairs) != set(permutations(names, 2)):
        raise ValueError("Expected all non-self pairs of 26 FFs")
    return pairs


def stage(checkout, tmp):
    # The three end-of-module protocol assertions do not constrain this experiment.
    (tmp / "omit.sv").write_text("`define ASSERT(name,expr,clock,reset)\n")
    files = ["omit.sv"]
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, relative = line.split()
        path = checkout / relative
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Unexpected OpenTitan source {path}")
        (tmp / path.name).write_bytes(data)
        files.append(path.name)
    return files


def cut(module, pairs):
    """Expose D and Q at each FF and retain its combinational pin graph."""
    ports, nets = module["ports"], module["netnames"]
    drivers, launches, inputs = {}, {}, {}
    for key, cell in list(module["cells"].items()):
        pins = cell["connections"]
        if cell["type"] not in ("$aldff", "$adff"):
            directions = cell["port_directions"]
            if set(directions.values()) != {"input", "output"} or "ff" in cell["type"]:
                raise ValueError(f"Unexpected cell {cell['type']}")
            upstream = {b for k, bits in pins.items() if directions[k] == "input" for b in bits}
            for k, bits in pins.items():
                if directions[k] == "output":
                    for bit in bits:
                        drivers[bit] = upstream
            continue
        reset = "ALOAD" if cell["type"] == "$aldff" else "ARST"
        params = cell["parameters"]
        if (pins[reset] != ports["rst_ni"]["bits"] or int(params[reset + "_POLARITY"], 2)
                or pins["CLK"] != ports["clk_i"]["bits"] or not int(params["CLK_POLARITY"], 2)):
            raise ValueError("Expected rising clk_i and active-low rst_ni")
        # Prefer the internal register name over its csb_o or sck_o port alias.
        reg, = (n for n, net in nets.items()
                if not net["hide_name"] and net["bits"] == pins["Q"] and not n.endswith("_o"))
        if reg in inputs or any(bit in launches for bit in pins["Q"]):
            raise ValueError(f"Repeated FF {reg}")
        inputs[reg] = pins["D"]
        launches.update(dict.fromkeys(pins["Q"], reg))
        for pin, direction in (("Q", "input"), ("D", "output")):
            label = pin + "_" + reg
            ports[label] = {"direction": direction, "bits": pins[pin]}
            nets[label] = {"hide_name": 0, "bits": pins[pin], "attributes": {}}
        del module["cells"][key]

    @cache
    def support(bit):
        if bit in launches:
            return {launches[bit]}
        return set().union(*(support(b) for b in drivers.get(bit, ())))

    if set(permutations(inputs, 2)) != set(pairs):
        raise ValueError("FF inventory differs from labels")
    for dst, bits in inputs.items():
        sources = set().union(*(support(b) for b in bits))
        for src in inputs:
            if src != dst and (src in sources) != pairs[src, dst][0]:
                raise ValueError(f"Structural mismatch {src} -> {dst}")
    return {name: len(bits) for name, bits in sorted(inputs.items())}


def miter(ports, widths):
    inputs = {n: len(v["bits"]) for n, v in ports.items() if v["direction"] == "input"}
    params = [f"input [{w-1}:0] {n}" for n, w in inputs.items()]
    params.extend(["input [4:0] pick", f"input [{max(widths.values())-1}:0] delta",
                   f"output [{len(widths)-1}:0] diff"])
    lines = ["module dual(" + ", ".join(params) + ");"]
    for copy in (0, 1):
        args = [f".{n}({n})" for n in inputs if not n.startswith("Q_")]
        for i, (name, width) in enumerate(widths.items()):
            q = "Q_" + name
            d = f"D_{name}_{copy}"
            value = q if not copy else f"({q} ^ ((pick == {i}) ? delta[{width-1}:0] : {width}'b0))"
            lines.append(f"wire [{width-1}:0] {d};")
            args.extend([f".{q}({value})", f".D_{name}({d})"])
        lines.append(f"{TOP} u{copy}(" + ", ".join(args) + ");")
    for i, name in enumerate(widths):
        lines.append(f"assign diff[{i}] = D_{name}_0 != D_{name}_1;")
    return "\n".join([*lines, "endmodule", ""])


def verify(tmp, files, pairs, yosys):
    run = [yosys, "-q", "-m", "slang"]
    # The otherwise unused csaat_q is a capture in the original RTL.
    extract = (f"read_slang --single-unit --top {TOP} {' '.join(files)}; "
               "expose w:csaat_q; opt_clean; check -assert; write_json net.json")
    subprocess.run([*run, "-p", extract], cwd=tmp, timeout=60, check=True)
    net = json.loads((tmp / "net.json").read_bytes())
    module = net["modules"][TOP]
    widths = cut(module, pairs)
    (tmp / "cut.json").write_text(json.dumps(net))
    (tmp / "dual.sv").write_text(miter(module["ports"], widths))
    script = ["read_json cut.json", "read_verilog -sv dual.sv", "prep -top dual -flatten", "check -assert",
              # An undefined comparison with reset released would violate this implication.
              "sat -verify -set-def-inputs -set-any-undef diff -set rst_ni 1 -prove rst_ni 0"]
    indices = {name: i for i, name in enumerate(widths)}
    for (src, dst), (_, active) in pairs.items():
        mode = "-falsify" if active else "-verify"
        script.append(f"log -stderr {src} -> {dst}, expected functional={int(active)}")
        script.append(f"sat {mode} -set rst_ni 1 -set pick {indices[src]} -prove diff[{indices[dst]}] 0")
    (tmp / "prove.ys").write_text("\n".join(script) + "\n")
    proof = subprocess.run([*run, "-s", "prove.ys"], check=False, cwd=tmp, timeout=180, stderr=subprocess.PIPE, text=True)
    if proof.returncode:
        raise ValueError("Yosys proof failed\n" + "\n".join(proof.stderr.splitlines()[-2:]))
    print(f"Verified {len(pairs)} directed FF pairs, {sum(s for s, _ in pairs.values())} structural, "
          f"{sum(f for _, f in pairs.values())} functional", file=sys.stderr)


def score(path, instance, pairs):
    if not __package__:
        sys.path.insert(0, str(HERE.parents[2]))
    from bench.cdc_structural.repeat.compare import columns

    names, observed = {}, set()
    node_count = 0
    prefix = instance + "."
    for key, rows in columns(path):
        if key == "nodes":
            node_count = len(rows)
            for i, node in enumerate(rows):
                if node["name"].startswith(prefix):
                    name = node["name"].removeprefix(prefix).removeprefix("gen_csb_gen[0].")
                    if name in names.values():
                        raise ValueError(f"Duplicate node {name}")
                    names[i] = name
            if set(names.values()) != {src for src, _ in pairs}:
                raise ValueError(f"FF inventory differs for {instance}")
        elif key == "edges" and names:
            for i, j, *_ in rows:
                if not (0 <= i < node_count and 0 <= j < node_count):
                    raise ValueError("Invalid FF index")
                if i in names and j in names and i != j:
                    pair = names[i], names[j]
                    if pair in observed:
                        raise ValueError(f"Duplicate edge {pair}")
                    observed.add(pair)
            break
    else:
        raise ValueError("No directed FF graph")
    results = {}
    for i, key in enumerate(("structural", "functional")):
        expected = {pair for pair, label in pairs.items() if label[i]}
        results[key] = {
            "tp": len(observed & expected),
            "tn": len(pairs.keys() - expected - observed),
            "fp": sorted(observed - expected),
            "fn": sorted(expected - observed),
        }
    return results


def executable(name):
    binary = shutil.which(name)
    if not binary:
        raise FileNotFoundError(name)
    return str(Path(binary).absolute())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkout", type=Path, default=HERE.parent / ".ot-src")
    parser.add_argument("--yosys", default="yosys")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--svlens")
    group.add_argument("--report", type=Path)
    parser.add_argument("--instance", default=TOP)
    parser.add_argument("--strict", choices=("functional", "structural"))
    args = parser.parse_args()
    if args.strict and not (args.svlens or args.report):
        parser.error("--strict needs --svlens or --report")
    pairs = labels()
    with TemporaryDirectory() as directory:
        tmp = Path(directory)
        files = stage(args.checkout, tmp)
        verify(tmp, files, pairs, executable(args.yosys))
        if args.svlens:
            (tmp / "local.sgdc").write_text(f"current_design {TOP}\nclock -name {TOP}.clk_i -period 8 -domain A\n"
                                             f"reset -name {TOP}.rst_ni -value 0\n")
            subprocess.run([executable(args.svlens), "cdc", "--single-unit", "--top", TOP, *files,
                            "--format", "html", "--sgdc", "local.sgdc", "-o", "out", "-q"],
                           cwd=tmp, timeout=60, check=True, stdout=sys.stderr)
            args.report = tmp / "out/cdc_report.html"
        if args.report:
            scores = score(args.report, args.instance, pairs)
            print(json.dumps(scores, sort_keys=True))
            if args.strict:
                result = scores[args.strict]
                if result["fp"] or result["fn"]:
                    raise SystemExit(1)


if __name__ == "__main__":
    main()
