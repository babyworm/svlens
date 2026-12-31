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
    scope = defaultdict(set)
    for (_, dest), lanes in labels.items():
        scope[dest].update(dst for _, dst, _ in lanes)

    observed = {}
    for row in rows:
        key = row["source"], row["dest"]
        dest = row["dest"]
        check = row.get("hold_check")
        if dest not in scope or check is None:
            continue
        if not isinstance(check, dict) or (key in labels and check.get("status") != "unproven"):
            raise ValueError(f"Expected an open hold check for {key}")
        lanes = check.get("copy_lanes", [])
        if not isinstance(lanes, list):
            raise TypeError(f"Invalid copy_lanes for {key}")
        copies = Counter()
        for lane in lanes:
            if (not isinstance(lane, dict) or not isinstance(lane.get("source_select"), str)
                    or not isinstance(lane.get("dest_select"), str) or not isinstance(lane.get("guarded"), bool)):
                raise TypeError(f"Invalid lane for {key}")
            dst = lane["dest_select"]
            # Every CPU slot is covered, including the constant fill. The
            # USB status word also carries frame data outside this sample.
            if key in labels or dst in scope[dest] or dest.endswith(".u_cpu_info.slots_q"):
                copies[lane["source_select"], dst, lane["guarded"]] += 1
        if key in labels or copies:
            if key in observed:
                raise ValueError(f"Ambiguous checks for {key}")
            observed[key] = copies
    for key in sorted(labels.keys() | observed.keys()):
        expected = Counter(labels.get(key, []))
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
    try:
        rows = list(compare_lanes(references(), json.loads(args.report.read_bytes())["crossings"]))
    except (TypeError, ValueError) as error:
        parser.error(str(error))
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
