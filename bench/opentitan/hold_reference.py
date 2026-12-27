"""Check exact FF-pair coverage against the independent Earlgrey extractors."""

import argparse
import csv
import json
from collections import Counter, defaultdict
from pathlib import Path

from evaluate import hold_result

FILES = {
    "spi": "discovery/endpoints.csv",
    "plic": "plic/endpoints.csv",
    "pwm": "pwm/bits.csv",
    "pwrmgr": "formal/pairs.csv",
}


def reference(inputs):
    pairs = {}
    for group, row in inputs:
        src = row["source"]
        key = group, src, row["dest"]
        same = False
        if group in ("plic", "gateway"):
            flag = str(row["same_clock_net"])
            if flag not in ("True", "False"):
                raise ValueError(f"Invalid clock match for {key}")
            same = flag == "True"
        expected = "same_net" if same else "connected"
        if pairs.setdefault(key, expected) != expected:
            raise ValueError(f"Conflicting labels for {key}")
        if group == "spi":
            control = group, src, row["control_dest"]
            if pairs.setdefault(control, "disjoint") != "disjoint":
                raise ValueError(f"Conflicting labels for {control}")
    return pairs


def check_population(pairs, gateway=False):
    # These counts describe the pinned RTL only. No checker result can
    # shorten the list of FF pairs against which any report is scored.
    expected = {
        ("spi", "connected"): 256,
        ("spi", "disjoint"): 256,
        ("plic", "connected"): 135,
        ("plic", "same_net"): 25,
        ("pwm", "connected"): 57,
        ("pwrmgr", "connected"): 12,
    }
    if gateway:
        expected["gateway", "connected"] = 270
        expected["gateway", "same_net"] = 50
    counts = Counter((key[0], label) for key, label in pairs.items())
    if counts != expected:
        raise ValueError(f"Unexpected Earlgrey reference population {counts}")


def observe(pairs, crossings):
    targets = {(src, dst) for _, src, dst in pairs}
    sources, dests = set(), set()
    matches = defaultdict(list)
    for row in crossings:
        key = row["source"], row["dest"]
        sources.add(key[0])
        dests.add(key[1])
        if key in targets:
            matches[key].append(row)
    for (group, src, dst), expected in pairs.items():
        rows = matches[src, dst]
        hold = hold_result(rows[0]) if len(rows) == 1 else ""
        direct = bool(rows[0].get("direct_capture")) if len(rows) == 1 else ""
        if expected == "same_net":
            result = expected
        elif len(rows) > 1:
            result = "ambiguous"
        elif expected == "connected":
            result = "miss" if not rows else "excluded" if hold == "no_path" else "hit"
        elif rows:
            # A structural candidate with a no-path proof is a distinct outcome.
            result = "ruled_out" if hold == "no_path" else "extra"
        else:
            result = "absent" if src in sources and dst in dests else "unknown"
        yield {
            "group": group,
            "source": src,
            "dest": dst,
            "expected": expected,
            "result": result,
            "matches": len(rows),
            "direct_capture": direct,
            "hold": hold,
        }


def edge_proof(group, row):
    if group == "usb_se0":
        if row["proof"] == "split_sensitive" and row["structural"] == "True":
            return "split_sensitive"
    elif group == "word":
        if (
            row["width"] == "10"
            and row["edge_diff"] == "unsat"
            and all(row[k] == "sat" for k in ("advance", "clear", "bypass"))
        ):
            return "blocked"
    elif group == "flash_ctrl":
        if row["proof"] == "blocked" and row["mechanism"] in (
            "rd_erase_prog_gates",
            "lcmgr_direct",
        ):
            return "blocked"
    elif group in ("ibex", "keymgr", "usb_tx"):
        label = row["proof"]
        if label in ("open", "blocked", "absent") and row["structural"] == str(
            label != "absent"
        ):
            return label
    elif group in ("mask", "fifo"):
        slots = ("",) if group == "mask" else ("_0", "_1")
        expected = {
            "width": str(64 * len(slots)),
            "phase0_diff": "unsat",
            "phase1_diff": "unsat",
        }
        for slot in slots:
            expected["early_diff" + slot] = expected["load_change" + slot] = "sat"
        if all(row.get(k) == value for k, value in expected.items()):
            return "blocked"
    raise ValueError(f"Incomplete or inconsistent {group} edge labels: {row}")


def edge_reference(root, *, guards=False):
    if guards:
        files = {
            "keymgr": "keymgr/endpoints.csv",
            "usb": "usb/endpoints.csv",
            "word": "word/labels.csv",
            "flash_ctrl": "flash_ctrl/labels.csv",
        }
        expected = {
            ("keymgr", "blocked"): 72,
            ("keymgr", "open"): 3,
            ("keymgr", "absent"): 495,
            ("usb_tx", "blocked"): 78,
            ("usb_tx", "open"): 104,
            ("usb_tx", "absent"): 78,
            ("usb_se0", "split_sensitive"): 2,
            ("word", "blocked"): 1,
            ("flash_ctrl", "blocked"): 17,
        }
    else:
        files = {
            "ibex": "ibex/endpoints.csv",
            "mask": "mask/labels.csv",
            "fifo": "fifo/labels.csv",
        }
        expected = {
            ("ibex", "blocked"): 180,
            ("ibex", "absent"): 12,
            ("ibex", "open"): 6,
            ("mask", "blocked"): 2,
            ("fifo", "blocked"): 2,
        }
    labels = {}
    seen = set()
    for suite, path in files.items():
        with (root / path).open(newline="") as f:
            for row in csv.DictReader(f):
                group = row["group"] if suite == "usb" else suite
                pair = row["source"], row["dest"]
                if not all(pair) or pair in seen:
                    raise ValueError(f"Invalid or duplicate reference {pair}")
                seen.add(pair)
                labels[(group, *pair)] = edge_proof(group, row)
    counts = Counter((k[0], proof) for k, proof in labels.items())
    if counts != expected:
        raise ValueError(f"Unexpected one-edge population {counts}")
    return labels


def observe_edges(labels, crossings):
    # A blocked structural path still belongs in the detection denominator.
    pairs = {k: "disjoint" if v == "absent" else "connected" for k, v in labels.items()}
    for row in observe(pairs, crossings):
        row["proof"] = labels[row["group"], row["source"], row["dest"]]
        if row["proof"] == "split_sensitive" and row["result"] == "excluded":
            row["result"] = "false_exclusion"
        yield row


def inputs(root, gateway=False):
    files = dict(FILES)
    if gateway:
        files["gateway"] = "gateway/endpoints.csv"
    for group, path in files.items():
        with (root / path).open(newline="") as f:
            rows = list(csv.DictReader(f))
        if not rows:
            raise ValueError(f"Empty reference file {path}")
        for row in rows:
            yield group, row


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("root", type=Path)
    cli.add_argument("report", type=Path)
    cli.add_argument("--csv", required=True, type=Path)
    mode = cli.add_mutually_exclusive_group()
    mode.add_argument(
        "--one-edge",
        action="store_true",
        help="score only the Ibex and flash guard references",
    )
    mode.add_argument(
        "--guards",
        action="store_true",
        help="score USB, keymgr and flash control guards",
    )
    mode.add_argument(
        "--gateway", action="store_true", help="include PLIC pending and active state"
    )
    args = cli.parse_args()
    if args.one_edge or args.guards:
        proof = edge_reference(args.root, guards=args.guards)
        rows = list(
            observe_edges(proof, json.loads(args.report.read_bytes())["crossings"])
        )
    else:
        pairs = reference(inputs(args.root, args.gateway))
        check_population(pairs, args.gateway)
        rows = list(observe(pairs, json.loads(args.report.read_bytes())["crossings"]))
    with args.csv.open("w", newline="") as f:
        writer = csv.DictWriter(f, list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    fields = (
        ("group", "proof", "result", "hold")
        if args.one_edge or args.guards
        else ("group", "result")
    )
    for key, n in sorted(Counter(tuple(r[f] for f in fields) for r in rows).items()):
        print(*key, n)


if __name__ == "__main__":
    main()
