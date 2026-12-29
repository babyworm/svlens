"""Check exact PLIC source pairs in an Earlgrey report or exported crossings array."""

import argparse
import csv
import json
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEST = "top_earlgrey.u_rv_plic.u_gateway.src_q"


def labels():
    with (HERE / "expected.csv").open() as f:
        rows = list(csv.DictReader(f))
    if len(rows) != 2:
        raise ValueError("Expected two AON timer lanes")
    for i, (row, lane) in enumerate(zip(rows, ("wkup", "wdog"))):
        source = f"top_earlgrey.u_aon_timer_aon.u_sync_{lane}_intr.u_sync_2.q_o"
        if (row["plic_id"] != str(152 + i) or row["source"] != source or row["dest"] != DEST
                or row["quiet_value"] != "0" or row["intr_test_data"] != str(1 << i)):
            raise ValueError(f"Wrong label for the {lane} lane")
    return [row["source"] for row in rows]


# Shared pins on the same reset-manager outputs in pinned top_earlgrey.sv.
ALIASES = (
    tuple(f"top_earlgrey.{ip}.rst_ni" for ip in (
        "u_alert_handler", "u_gpio", "u_pattgen", "u_rv_timer", "u_uart0",
        "u_uart1", "u_uart2", "u_uart3", "u_usbdev")),
    ("top_earlgrey.u_adc_ctrl_aon.rst_ni", "top_earlgrey.u_sysrst_ctrl_aon.rst_ni",
     "top_earlgrey.u_aon_timer_aon.rst_ni"),
    ("top_earlgrey.u_adc_ctrl_aon.rst_slow_ni", "top_earlgrey.u_sysrst_ctrl_aon.rst_aon_ni",
     "top_earlgrey.u_aon_timer_aon.rst_aon_ni"),
)


def mode(check, write, resets):
    assumptions = check.get("assumptions", [])
    if f"SGDC set_case_analysis fixes {write} to 0." not in assumptions:
        return False
    evidence = [a for a in assumptions if a.startswith("SGDC asynchronous reset")]
    if len(resets) > 1:
        evidence = [a for a in evidence if "asserted together" in a]
    for reset in resets:
        pins = next((group for group in ALIASES if reset in group), (reset,))
        if not any(f" {pin} low" in a or f" {pin} asserts low" in a for a in evidence for pin in pins):
            return False
    return True


def grade(report):
    document = json.loads(report.read_bytes())
    rows = document if isinstance(document, list) else document["crossings"]
    indexed = defaultdict(list)
    for row in rows:
        if row["dest"] == DEST:
            indexed[row["source"]].append(row)

    with (HERE.parent / "hold_irq_reset/expected.csv").open() as f:
        reference = list(csv.DictReader(f))
    if len(reference) != 114 or sum(int(r["width"]) for r in reference) != 145:
        raise ValueError("Incomplete interrupt-mask reference")
    timer = "top_earlgrey.u_aon_timer_aon."
    timer_mode = (timer + "u_reg.reg_we", (timer + "rst_aon_ni", timer + "rst_ni"))
    groups = {
        "AON timer": {source: timer_mode for source in labels()},
        "IRQ masks": {r["source"]: (r["reg_we"], (r["rst_ni"],)) for r in reference},
    }
    if [len(g) for g in groups.values()] != [2, 114]:
        raise ValueError("Duplicate source labels")

    errors = []
    for group, expected in groups.items():
        categories = Counter()
        for source, (write, resets) in expected.items():
            matches = indexed[source]
            if len(matches) != 1:
                errors.append(f"{source}: expected one pair, found {len(matches)}")
                continue
            row = matches[0]
            check = row.get("hold_check") or {}
            if (not row.get("direct_capture") or check.get("status") != "proven"
                    or not check.get("reset_invariant") or check.get("direct_diagnostic")):
                errors.append(f"{source}: missing default direct source invariant")
                continue
            if not mode(check, write, resets):
                errors.append(f"{source}: missing write or reset assumption")
                continue
            categories[row["category"]] += 1
        print(f"{group}: {sum(categories.values())}/{len(expected)} default source invariants, {dict(categories)}")
    if errors:
        raise ValueError("\n".join(errors))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    grade(parser.parse_args().report)
