"""Enumerate first FF data and control destinations independently of a CDC report."""
import argparse
import csv
import hashlib
import json
import tempfile
from collections import defaultdict
from pathlib import Path

if __package__:
    from . import kdi
else:
    import kdi


SOURCES = {kdi.ROOT + name: width for name, width in (
    ("key_out_q", 128), ("nonce_out_q", 256), ("seed_valid_q", 1),
)}
CLOCKS = ("u_clkmgr_aon.clk_io_div4_root", "u_clkmgr_aon.clk_main_root",
          "u_clkmgr_aon.u_clk_io_div4_peri_cg.clk_o")
FF = {"$aldff", "$dff", "$dffe"}


def enumerate_paths(top, sources=SOURCES, clocks=CLOCKS):
    """Trace Q lanes to the first FF D or enable, including same-clock paths."""
    nets = top["netnames"]
    uses = defaultdict(list)
    aliases = {}
    driven, ambiguous, storage = set(), set(), {}
    for cell in top["cells"].values():
        pins = cell["connections"]
        kind = cell["type"]
        if kind == "$buf":
            aliases.update(zip(pins["Y"], pins["A"], strict=True))
        if kind in FF:
            for q in pins["Q"]:
                storage[q] = pins["CLK"][0]
        for pin, direction in cell["port_directions"].items():
            for lane, bit in enumerate(pins[pin]):
                if not isinstance(bit, int):
                    continue
                if direction == "output":
                    if bit in driven:
                        ambiguous.add(bit)
                    driven.add(bit)
                elif direction == "input":
                    uses[bit].append((cell, pin, lane))

    def root(bit):
        visited = set()
        while bit in aliases:
            if bit in visited or bit in ambiguous:
                raise ValueError("Ambiguous or cyclic clock alias")
            visited.add(bit)
            bit = aliases[bit]
        return bit

    domains = {root(nets[name]["bits"][0]): name for name in clocks}
    kdi.require(len(domains) == len(clocks) and all(isinstance(bit, int) for bit in domains),
                "Expected distinct clock nets")
    if clocks == CLOCKS:
        gate_input = nets["u_clkmgr_aon.u_clk_io_div4_peri_cg.clk_i"]["bits"]
        kdi.require(domains[root(gate_input[0])] == clocks[0], "Changed gated peripheral clock")
    paths = set()
    for source, width in sources.items():
        word = nets[source]["bits"]
        kdi.require(len(set(word)) == len(word) == width, "Invalid source lanes")
        for src, q in enumerate(word):
            kdi.require(q in storage and domains[root(storage[q])] == clocks[0], "Unexpected source FF or clock")
            todo, seen = [(q, "data")], set()
            while todo:
                bit, route = todo.pop()
                if (bit, route) in seen:
                    continue
                seen.add((bit, route))
                kdi.require(bit not in ambiguous, "Multiple drivers in KDI fan-out")
                for cell, pin, lane in uses.get(bit, ()):
                    kind = cell["type"]
                    p = cell["connections"]
                    if kind in FF:
                        if pin == "D":
                            paths.add((source, src, p["Q"][lane], route))
                        elif pin == "EN":
                            paths.update((source, src, dest, "enable") for dest in p["Q"])
                        else:
                            raise ValueError(f"Unexpected sequential input {kind}.{pin}")
                    elif kind == "$buf":
                        todo.append((p["Y"][lane], route))
                    elif kind in ("$mux", "$bwmux", "$bmux", "$pmux"):
                        # A banked mux replicates data lanes across banks.
                        # A bitwise mux has a separate selector per lane.
                        if pin == "S":
                            targets = [p["Y"][lane]] if kind == "$bwmux" else p["Y"]
                            todo.extend((target, "select") for target in targets)
                        else:
                            todo.append((p["Y"][lane % len(p["Y"])], route))
                    else:
                        raise ValueError(f"Unsupported cell in KDI fan-out: {kind}")

    # Match visible Q names only after tracing. Do not use a receiver allowlist.
    names = {}
    targets = {q for _, _, q, _ in paths}
    for name, net in nets.items():
        if net["hide_name"]:
            continue
        for lane, q in enumerate(net["bits"]):
            if q in targets:
                kdi.require(q not in names and q not in ambiguous, "Ambiguous FF name or driver")
                names[q] = name, lane
    result = []
    for source, src, q, route in paths:
        dest, dst = names[q]
        result.append({
            "source": kdi.TOP + "." + source, "source_bit": src, "dest": kdi.TOP + "." + dest,
            "dest_bit": dst, "route": route, "source_clock": clocks[0], "clock": domains[root(storage[q])],
        })
    return sorted(result, key=lambda r: tuple(r.values()))


def pairs(paths):
    """Group first-FF bit paths on distinct clock nets before reading any report."""
    groups = {}
    for r in paths:
        if r["clock"] == r["source_clock"]:
            continue
        pair = r["source"], r["dest"]
        entry = groups.setdefault(pair, {
            "source": pair[0], "dest": pair[1], "clock": r["clock"], "data_lanes": 0, "control_lanes": 0,
        })
        entry["data_lanes" if r["route"] == "data" else "control_lanes"] += 1
    return list(groups.values())


def compare(reference, crossings):
    """Keep positive pairs and add disjoint controls among the same endpoints."""
    index = {(r["source"], r["dest"]): r for r in reference}
    sources = {r["source"] for r in reference}
    dests = {r["dest"]: r["clock"] for r in reference}
    senders, receivers, matches = set(), set(), defaultdict(list)
    for row in crossings:
        src, dst = row["source"], row["dest"]
        if src in sources:
            senders.add(src)
        if dst in dests:
            receivers.add(dst)
        if src in sources and dst in dests:
            matches[src, dst].append(row)
    results = []
    for source in sorted(sources):
        for dest, clock in sorted(dests.items()):
            key = source, dest
            row = index.get(key, {
                "source": source, "dest": dest, "clock": clock, "data_lanes": 0, "control_lanes": 0,
            })
            found = matches.get(key, [])
            visible = key in index or (source in senders and dest in receivers)
            holds = [c["hold_check"]["status"] for c in found if c.get("hold_check")]
            results.append({
                **row, "matches": len(found) if visible else None, "checks": len(holds) if visible else None,
                "categories": " ".join(c.get("category", "") for c in found), "statuses": " ".join(holds),
            })
    return results


def write_csv(path, records):
    with path.open("w", newline="") as f:
        w = csv.DictWriter(f, list(records[0]), lineterminator="\n")
        w.writeheader()
        w.writerows(records)


def run(out, net=None, report=None):
    out.mkdir(parents=True, exist_ok=True)
    files = kdi.FILELIST.read_text().splitlines()
    for manifest in ("sources.sha256", "receivers.sha256"):
        for line in (kdi.HERE / manifest).read_text().splitlines():
            digest, suffix = line.split()
            (path,) = [Path(file) for file in files if file.endswith("/" + suffix)]
            kdi.require(hashlib.sha256(path.read_bytes()).hexdigest() == digest, f"Unexpected RTL {suffix}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        if net is None:
            work = Path(tmp)
            (work / "earlgrey.f").write_text(kdi.FILELIST.read_text())
            kdi.yosys(work, "elab", f"read_slang --top {kdi.TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
                      "flatten\nwrite_json -noscopeinfo net.json\n")
            net = work / "net.json"
        paths = enumerate_paths(json.loads(net.read_bytes())["modules"][kdi.TOP])
    write_csv(out / "lanes.csv", paths)
    reference = pairs(paths)
    write_csv(out / "pairs.csv", reference)
    if report:
        write_csv(out / "observations.csv", compare(reference, json.loads(report.read_bytes())["crossings"]))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted flattened Yosys JSON from this checkout")
    cli.add_argument("--report", type=Path, help="Optional svlens CDC JSON for pair comparison")
    args = cli.parse_args()
    run(args.output, args.net, args.report)
