"""Score every USB endpoint and SPI command slot, including missing edges."""

import argparse
import json
from pathlib import Path

if __package__:
    from .check_projection import Design, report
else:
    from check_projection import Design, report

TOP = "top_earlgrey"


def inventory():
    def usb(i, field):
        return f"{TOP}.u_usbdev.u_reg.u_configin_{i}_{field}_{i}.q"

    for i in range(12):
        for j in range(12):
            for field in ("rdy", "pend"):
                # A self hold is deliberately absent from the FF network.
                if i != j or field == "rdy":
                    yield "usb", usb(j, field), usb(i, "pend"), i == j
    spi = TOP + ".u_spi_device."
    for dst in ("cmd_dp_sel_outclk", "u_cmdparse.st", "u_readcmd.main_st"):
        for i in range(16):
            yield "spi", f"{spi}u_reg.u_cmd_info_{i}_opcode_{i}.q", spi + dst, i <= 10


def score(nodes, edges, design=None):
    rows = list(inventory())
    names = {name for _, a, b, _ in rows for name in (a, b)}
    if missing := sorted(name for name in names if not nodes.get(name)):
        raise ValueError(f"Missing or repeated endpoints: {missing}")
    if design is not None:
        regs = design.bindings({name: nodes[name] for name in names})
        for name, reg in regs.items():
            if not reg.q or reg.kind != "exact":
                raise ValueError(f"Cannot bind {name}: {reg.kind}")
        cones = {}
        for dst in {d for _, _, d, _ in rows}:
            reg = regs[dst]
            cone = design.support(reg.d)
            other = design.async_support(reg.q, design.support)
            if isinstance(cone, str) or isinstance(other, str):
                raise TypeError(f"Unsupported inputs of {dst}")
            cones[dst] = cone.union(*other.values())
        for _, a, b, expected in rows:
            present = not cones[b].isdisjoint(regs[a].q)
            if present != expected:
                raise ValueError(f"Netlist disagrees with RTL inventory for {a} -> {b}")

    result = {}
    for group, a, b, expected in rows:
        item = result.setdefault(
            group,
            {"tp": 0, "fn": 0, "fp": 0, "tn": 0, "traced": 0, "discrepancies": []},
        )
        state = edges.get((a, b))
        if state == "duplicate":
            raise ValueError(f"Repeated pair: {a} -> {b}")
        found = state is not None
        item[
            ("tp" if expected else "fp") if found else ("fn" if expected else "tn")
        ] += 1
        item["traced"] += int(expected and state == "traced")
        if found != expected or (expected and state != "traced"):
            item["discrepancies"].append(
                {"source": a, "dest": b, "expected": expected, "observed": state}
            )
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    parser.add_argument(
        "--net",
        type=Path,
        help="Cross-check the entire inventory against flattened Yosys JSON",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="Require every expected route and no extra pair",
    )
    args = parser.parse_args()
    output = score(*report(args.report), Design(args.net, TOP) if args.net else None)
    print(json.dumps(output, indent=2))
    if args.strict and any(item["discrepancies"] for item in output.values()):
        raise SystemExit(1)
