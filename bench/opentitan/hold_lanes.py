"""Compare structural data arms on the six open CPU, USB and DM transfers."""

import argparse
import csv
import json
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent


def references():
    # Values are the native RTL selectors. Flattened indices come from the
    # independent Yosys cuts, including a constant at CPU slot bit 64.
    labels = defaultdict(list)
    with (HERE / "hold_crash_idle/lanes.csv").open(newline="") as stream:
        for r in csv.DictReader(stream):
            if not r["source"]:
                continue
            for offset in range(int(r["width"])):
                src = int(r["first"]) + offset
                dest = int(r["slot"]) + offset
                labels[r["source"], r["dest"]].append((f"[{src}]", f"[{dest // 32}][{dest % 32}]", True))
    with (HERE / "hold_usb_link/status.csv").open(newline="") as stream:
        for r in csv.DictReader(stream):
            if r["source"].endswith(".link_state_q"):
                labels[r["source"], r["first"]].append((f'[{r["source_bit"]}]', f'[{r["lane"]}]', False))
    # hold_dm_idle checks this individual alias through both stages.
    labels["top_earlgrey.u_dm_top.i_dm_csrs.dmcontrol_q",
           "top_earlgrey.u_rstmgr_aon.u_sync.u_sync_1.q_o"].append((".ndmreset", "[0]", False))
    if len(labels) != 6 or sum(map(len, labels.values())) != 131:
        raise ValueError("Incomplete independent lane references")
    return labels


def compare_lanes(labels, rows):
    observed = {}
    for row in rows:
        key = row["source"], row["dest"]
        check = row.get("hold_check")
        if key not in labels or check is None:
            continue
        if key in observed:
            raise ValueError(f"Ambiguous checks for {key}")
        observed[key] = Counter((r["source_select"], r["dest_select"], r["guarded"])
                                for r in check.get("copy_lanes", []))
    for key, lanes in sorted(labels.items()):
        expected = Counter(lanes)
        actual = observed.get(key, Counter())
        for result, entries in (("match", expected & actual), ("missing", expected - actual),
                                ("extra", actual - expected)):
            for src, dst, guarded in sorted(entries.elements()):
                yield {"source": key[0], "dest": key[1], "source_select": src, "dest_select": dst,
                       "guarded": int(guarded), "result": result}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path, help="Settled profile with these six hold checks unresolved")
    parser.add_argument("--csv", required=True, type=Path)
    args = parser.parse_args()
    rows = list(compare_lanes(references(), json.loads(args.report.read_bytes())["crossings"]))
    with args.csv.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    totals = Counter(r["result"] for r in rows)
    print(dict(totals))
    if totals != {"match": 131}:
        parser.error("Structural coverage mismatch. Check missing transfers, selectors and guards.")


if __name__ == "__main__":
    main()
