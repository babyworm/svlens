"""Replay the shared DM and Flash reset history on the pinned inferred profile."""

import argparse
from collections import Counter
from pathlib import Path

from hold_diff import compare, load_with_mode, population_errors
from hold_window import check_mode

PROFILE = Path(__file__).resolve().parent / "cdc_audit/top-earlgrey-inferred.sgdc"
DM = ("top_earlgrey.u_dm_top.i_dm_csrs.dmcontrol_q", "top_earlgrey.u_rstmgr_aon.u_sync.u_sync_1.q_o")


def released_profile(base):
    # Holding a net high during observation cannot establish its reset history.
    lines = base.splitlines()
    for name in ("u_flash_ctrl.rst_ni", "u_flash_eflash.rst_ni"):
        lines.remove(f"set_case_analysis -name {name} -value 1")
    if lines.count("set_case_analysis -name u_dm_top.trst_n_muxed -value 0") != 1:
        raise ValueError("DM TAP must remain in reset")
    lines.append("reset -name u_dm_top.i_dm_csrs.rst_ni -value 0 -async")
    return "\n".join(lines) + "\n"


def check_changes(rows):
    errors = []
    seen = False
    for r in rows:
        key = r["source"], r["dest"]
        old, new = r["before"], r["after"]
        tag = r["before_rule"], r["before_category"]
        if tag != (r["after_rule"], r["after_category"]):
            errors.append(f"Structural finding changed for {key}")
        if key == DM:
            seen = True
            if (old, new) != ("unproven", "reset_invariant") or tag != ("Ac_cdc04", "CAUTION"):
                errors.append("Expected the DM reset invariant under the original Ac_cdc04 caution")
        elif old != new and (new != "reset_invariant" or old not in ("no_path", "mode_masked", "receiver_invariant")):
            errors.append(f"Unexpected change for {key} from {old} to {new}")
    if not seen:
        errors.append("Missing DM pair")
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    command = parser.add_mutually_exclusive_group(required=True)
    command.add_argument("--emit", action="store_true", help="write the modified SGDC to stdout")
    command.add_argument("--check", nargs=2, type=Path, metavar=("INFERRED", "RELEASED"))
    args = parser.parse_args()
    base = PROFILE.read_text()
    released = released_profile(base)
    if args.emit:
        print(released, end="")
        return
    before, raw, mode, version = load_with_mode(args.check[0], True, ablation=True)
    after, other, changed, revision = load_with_mode(args.check[1], True, ablation=True)
    rows = list(compare(before, after))
    errors = population_errors(raw, other, rows) + check_changes(rows)
    for (levels, resets), profile in ((mode, base), (changed, released)):
        report = {"clock_case_analysis": levels, "sgdc_reset_declarations": resets}
        errors.extend(check_mode(report, profile.splitlines()))
    if version != revision:
        errors.append("Schema or tool versions differ")
    if raw is None or sum(raw.values()) != 172220 or len(rows) != 2799:
        errors.append("Expected 172220 raw rows and 2799 checked pairs")
    if errors:
        raise SystemExit("\n".join(errors[:10]))
    for side in ("before", "after"):
        print(side, "unproven", sum(r[side] == "unproven" for r in rows))
    print("Prior results now reset-invariant",
          dict(Counter(r["before"] for r in rows if r["before"] != r["after"])))


if __name__ == "__main__":
    main()
