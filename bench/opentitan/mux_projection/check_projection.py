"""Audit directed FF pair changes against a separate, flattened Yosys JSON netlist."""

import argparse
import json
import re
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.cdc_structural.repeat.compare import columns
from bench.opentitan.hold_flash.flash import FF as BASE_FF
from bench.opentitan.hold_flash.flash import index

ASYNC_PINS = {"$adff": ("ARST",), "$aldff": ("ALOAD", "AD"), "$dffsr": ("SET", "CLR")}
ASYNC_PINS.update({kind + "e": pins for kind, pins in ASYNC_PINS.items()})
FF = BASE_FF | ASYNC_PINS.keys()


def report(path):
    # Count directed names once. A repeated name or pair will need manual binding.
    nodes, names = {}, []
    for key, rows in columns(path):
        if key == "nodes":
            for node in rows:
                name = node["name"]
                names.append(name)
                nodes[name] = None if name in nodes else node
        elif key == "edges":
            edges = {}
            for src, dst, flags, *trace in rows:
                if not (0 <= src < len(names) and 0 <= dst < len(names)):
                    raise ValueError("Invalid FF index")
                pair = names[src], names[dst]
                state = "traced" if trace else "partial" if flags & 64 else "missing"
                edges[pair] = "duplicate" if pair in edges else state
            return nodes, edges
    raise ValueError(f"No directed FF graph in {path}")


def inventory(before, after):
    nodes, old = report(before)
    updated, new = report(after)
    identity = ("file", "line", "column", "clock", "domain", "edge", "width")
    for name, node in updated.items():
        prior = nodes.get(name)
        if name not in nodes:
            nodes[name] = node
        elif not prior or not node or any(prior.get(k) != node.get(k) for k in identity):
            nodes[name] = None

    targets = defaultdict(list)
    for (src, dst), state in old.items():
        group = "retained" if (src, dst) in new else "removed_" + state
        duplicate = state == "duplicate" or new.get((src, dst)) == "duplicate"
        targets[dst].append((src, group, duplicate))
    for src, dst in new.keys() - old.keys():
        targets[dst].append((src, "added", new[src, dst] == "duplicate"))
    return nodes, targets


@dataclass
class Binding:
    kind: str
    q: tuple = ()
    d: tuple = ()


def part(ff, key, pins):
    # Specific to the pinned Earlgrey layout. Offsets start at Yosys bit 0.
    rtl, path, width = Path(ff["file"]).name, ff["name"], ff["width"]
    field = path.split(".")[-1]
    if rtl == "flash_phy_rd_buffers.sv" and key.endswith(".out_o") and len(pins) == 85:
        # flash_phy_pkg.sv rd_buf_t, least significant member first.
        bounds = {"attr": (0, 2), "info_sel": (2, 4), "part": (4, 5), "addr": (5, 21), "data": (21, 85)}
        if field in bounds:
            return pins[slice(*bounds[field])]
    if rtl == "flash_phy_rd.sv" and key.endswith(".rd_attrs") and len(pins) == 20:
        bounds = {"req_type": (0, 2), "ecc": (2, 3), "descramble": (3, 4), "addr": (4, 20)}
        if field in bounds:
            return pins[slice(*bounds[field])]
    match = re.search(r"\.gen_fbs\[([0-3])\](?:\.gen_data_buf\[([01])\])?\.(fill_\w+_q)$", path)
    if rtl == "ibex_icache.sv" and match:
        lane = int(match[1])
        if field == "fill_err_q" and match[2] is not None and width == 1 and len(pins) == 8:
            lane = lane * 2 + int(match[2])
            return pins[lane : lane + 1]
        if field not in ("fill_data_q", "fill_addr_q", "fill_way_q", "fill_err_q") and len(pins) == 4 * width:
            return pins[lane * width : (lane + 1) * width]
    match = re.search(r"\.g_rf_flops\[(\d+)\]\.rf_reg_q$", path)
    if rtl == "ibex_register_file_ff.sv" and match and len(pins) == 31 * 39 and width == 39:
        lane = int(match[1]) - 1  # [31:1] excludes x0
        if 0 <= lane < 31:
            return pins[lane * width : (lane + 1) * width]
    match = re.search(r"\.gen_intermediate_val_reg\[([01])\]\.imd_val_q$", path)
    if rtl == "ibex_id_stage.sv" and match and len(pins) == 68 and width == 34:
        # The unpacked [0:1] array places index 1 at the low end.
        lane = 1 - int(match[1])
        return pins[lane * width : (lane + 1) * width]
    return ()


class Design:
    def __init__(self, path, top):
        self.prefix = top + "."
        module = json.loads(path.read_bytes())["modules"][top]
        self.drivers = index(module)
        self.signals = module["netnames"]
        self.ports = {b for p in module["ports"].values() if p["direction"] == "input" for b in p["bits"]}
        self.memories = set(module.get("memories", ()))
        for cell in module["cells"].values():
            if cell["type"] in ("$memrd_v2", "$memwr_v2"):
                self.memories.add(cell["parameters"]["MEMID"].lstrip("\\"))

    def root(self, bit):
        seen = set()
        while self.drivers.get(bit):
            _, cell, lane = self.drivers[bit]
            if cell["type"] != "$buf":
                break
            if bit in seen:
                return None
            seen.add(bit)
            bit = cell["connections"]["A"][lane]
        return bit

    def pins(self, key):
        return tuple(self.root(b) for b in self.signals.get(key, {}).get("bits", ()))

    def bind(self, ff):
        if not ff:
            return Binding("ambiguous_node")
        if not ff["name"].startswith(self.prefix):
            return Binding("hierarchy")
        if not ff.get("file") or not ff.get("line"):
            return Binding("site")
        if not ff.get("width") or ff["width"] < 1:
            return Binding("width")
        if not ff.get("clock", "").startswith(self.prefix) or ff.get("edge") not in ("posedge", "negedge"):
            return Binding("clock")
        clock = self.pins(ff["clock"].removeprefix(self.prefix))
        if (
            len(clock) != 1
            or not isinstance(clock[0], int)
            or (clock[0] not in self.ports and not self.drivers.get(clock[0]))
        ):
            return Binding("clock")
        name = key = ff["name"].removeprefix(self.prefix)
        # A writer inside a generate block can target a signal in its parent.
        parts = key.split(".")
        while key not in self.signals and key not in self.memories:
            if len(parts) > 2 and parts[-2].startswith(("gen_", "g_")):
                parts.pop(-2)
            elif parts[-2:-1] in (["out_o"], ["rd_attrs"]) and ".".join(parts[:-1]) in self.signals:
                parts.pop()
            else:
                return Binding("unmatched")
            key = ".".join(parts)
        if key in self.memories:
            return Binding("memory")
        q = self.pins(key)
        selected = part(ff, key, q)
        if selected:
            q = selected
        if not q or len(q) != ff["width"]:
            return Binding("width")
        if len(set(q)) != len(q):
            return Binding("alias")
        d, sites = [], set()
        for bit in q:
            if not (driver := self.drivers.get(bit)):
                return Binding("driver")
            _, cell, lane = driver
            c = cell["connections"]
            directions = cell["port_directions"]
            if (
                cell["type"] not in FF
                or directions.get("Q") != "output"
                or directions.get("D") != "input"
                or directions.get("CLK") != "input"
                or c["Q"][lane] != bit
                or len(c["D"]) != len(c["Q"])
            ):
                return Binding("not_ff")
            if (
                len(c["CLK"]) != 1
                or self.root(c["CLK"][0]) != clock[0]
                or int(cell["parameters"]["CLK_POLARITY"], 2) != (ff["edge"] == "posedge")
            ):
                return Binding("clock")
            if cell["type"].endswith("e") and (directions.get("EN") != "input" or len(c.get("EN", ())) != 1):
                return Binding("enable")
            d.append(c["D"][lane])
            d.extend(c.get("EN", ()))
            sites.add(cell.get("attributes", {}).get("src", ""))
        sites.add(self.signals[key].get("attributes", {}).get("src", ""))
        marker = f"{Path(ff['file']).name}:{ff['line']}."
        if not any(loc.rsplit("/", 1)[-1].startswith(marker) for site in sites for loc in site.split("|")):
            return Binding("site")
        kind = "slice" if selected else "exact" if key == name else "scope"
        return Binding(kind, q, tuple(d))

    def bindings(self, nodes):
        regs = {name: self.bind(ff) for name, ff in nodes.items()}
        owners = defaultdict(set)
        for name, reg in regs.items():
            for bit in reg.q:
                owners[bit].add(name)
        for name, reg in tuple(regs.items()):
            if any(len(owners[bit]) > 1 for bit in reg.q):
                regs[name] = Binding("alias")
        return regs

    def async_support(self, q, support):
        # One named receiver may span several cells or only part of one.
        roots = defaultdict(dict)
        for bit in q:
            _, cell, lane = self.drivers[bit]
            pins = cell["connections"]
            for port in ASYNC_PINS.get(cell["type"], ()):
                shared = port in ("ARST", "ALOAD")
                width = 1 if shared else len(pins["Q"])
                if cell["port_directions"].get(port) != "input" or len(pins.get(port, ())) != width:
                    return "invalid:" + port
                roots[port][pins[port][0 if shared else lane]] = None

        cones = {}
        for port, bits in roots.items():
            cones[port] = support(tuple(bits))
            if isinstance(cones[port], str):
                return port + ":" + cones[port]
        return cones

    def support(self, d):
        todo, seen, regs, wide = list(d), set(), set(), set()
        while todo:
            bit = todo.pop()
            if not isinstance(bit, int) or bit in seen or bit in self.ports:
                continue
            seen.add(bit)
            if not (driver := self.drivers.get(bit)):
                return "driver"
            name, cell, lane = driver
            pins, kind = cell["connections"], cell["type"]
            if kind in FF:
                regs.add(bit)
            elif kind == "$buf":
                todo.append(pins["A"][lane])
            elif kind == "$mux":
                todo.extend((pins["A"][lane], pins["B"][lane], pins["S"][0]))
            elif kind == "$bwmux":
                todo.extend(pins[p][lane] for p in ("A", "B", "S"))
            elif kind in ("$pmux", "$bmux"):
                for p in ("A", "B"):
                    if p in pins:
                        todo.extend(pins[p][lane :: len(pins["Y"])])
                todo.extend(pins["S"])
            elif kind == "$demux":
                todo.append(pins["A"][lane % len(pins["A"])])
                todo.extend(pins["S"])
            elif kind in ("$not", "$and", "$or", "$xor", "$xnor") and all(
                len(pins[p]) == len(pins["Y"]) for p in ("A", "B") if p in pins
            ):
                todo.append(pins["A"][lane])
                if "B" in pins:
                    todo.append(pins["B"][lane])
            elif kind in ("$add", "$sub"):
                todo.extend(pins["A"][: lane + 1])
                todo.extend(pins["B"][: lane + 1])
            elif kind == "$memrd_v2":
                # The stored word is a state boundary. An asynchronous read
                # still has combinational address and enable dependencies.
                params = cell["parameters"]
                if int(params["TRANSPARENCY_MASK"] or "0", 2):
                    return "memory_forwarding"
                if not int(params["CLK_ENABLE"], 2):
                    todo.extend(pins["ADDR"] + pins["EN"])
            elif kind in WIDE:
                if name not in wide:
                    wide.add(name)
                    for pin, direction in cell["port_directions"].items():
                        if direction == "input":
                            todo.extend(pins[pin])
            else:
                return "unsupported:" + kind
        return regs


# These primitives may couple lanes. Including every input is conservative.
WIDE = {
    "$and",
    "$or",
    "$xor",
    "$xnor",
    "$not",
    "$logic_not",
    "$logic_or",
    "$logic_and",
    "$reduce_bool",
    "$reduce_or",
    "$reduce_and",
    "$reduce_xor",
    "$reduce_xnor",
    "$eq",
    "$ne",
    "$lt",
    "$gt",
    "$ge",
    "$le",
    "$mul",
    "$shl",
    "$shr",
    "$sshr",
    "$shift",
    "$shiftx",
    "$neg",
}


def audit(before, after, net, top="top_earlgrey", examples=2):
    nodes, targets = inventory(before, after)
    design = Design(net, top)
    regs = design.bindings(nodes)
    support = lru_cache(maxsize=128)(design.support)

    def summary():
        return {"pairs": defaultdict(Counter), "details": defaultdict(Counter), "examples": defaultdict(list)}

    def record(result, group, src, dst, status, reason):
        result["pairs"][group][status] += 1
        result["details"][group][status + "/" + reason] += 1
        if nodes[src] and nodes[dst] and nodes[src].get("domain") != nodes[dst].get("domain"):
            result["pairs"][group + "_cross_domain"][status] += 1
        samples = result["examples"][group + "/" + status + "/" + reason]
        if len(samples) < examples:
            samples.append([src, dst])

    data, extra = summary(), summary()
    for dst in sorted(targets):
        receiver = regs[dst]
        cone = support(receiver.d) if receiver.d else None
        async_cones = None
        for src, group, duplicate in sorted(targets[dst]):
            sender = regs[src]
            if duplicate:
                status, reason = "unknown", "duplicate_pair"
            elif not sender.q or cone is None:
                status = "unknown"
                reason = sender.kind if not sender.q else receiver.kind
            elif isinstance(cone, str):
                status, reason = "unknown", cone
            else:
                status = "absent" if cone.isdisjoint(sender.q) else "candidate"
                reason = next(t for t in ("slice", "scope", "exact") if t in (sender.kind, receiver.kind))
            record(data, group, src, dst, status, reason)
            if status != "absent":
                continue
            if async_cones is None:
                async_cones = design.async_support(receiver.q, support)
            if isinstance(async_cones, str):
                record(extra, group, src, dst, "unknown", reason + "/" + async_cones)
            else:
                hits = [port for port, bits in async_cones.items() if not bits.isdisjoint(sender.q)]
                if hits:
                    record(extra, group, src, dst, "candidate", reason + "/" + "+".join(hits))
                else:
                    record(extra, group, src, dst, "absent", reason)
    return {
        "bindings": Counter(ff.kind for ff in regs.values()),
        **data,
        "async_on_d_en_absent": extra,
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("before", "after", "net"):
        parser.add_argument(field, type=Path)
    parser.add_argument("--top", default="top_earlgrey")
    parser.add_argument("--examples", type=int, default=2)
    print(json.dumps(audit(**vars(parser.parse_args())), indent=2, sort_keys=True))
