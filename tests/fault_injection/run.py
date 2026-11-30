"""Compare each documented fault injection with its control using the built svlens CLI."""

import argparse
import json
import subprocess
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def findings(binary, case, design, sdc, output, allow_elab_error):
    counts = Counter()
    for mode, report in (("conn", "connect_report.json"), ("cdc", "cdc_report.json")):
        dest = output / mode
        args = [binary, mode, "--top", case["top"], ROOT / design, "--format", "json", "-o", dest]
        if mode == "conn":
            args += ["--check-lint", "--check-synth"]
            if case.get("expect"):
                args += ["--expect", ROOT / case["expect"]]
        elif sdc:
            args += ["--sdc", ROOT / sdc]
        proc = subprocess.run(args, capture_output=True, text=True, timeout=120)
        path = dest / report
        if proc.returncode < 0 or not path.is_file():
            if (allow_elab_error and mode == "conn" and proc.returncode > 0
                    and "elaboration reported" in proc.stderr and "error:" in proc.stderr):
                counts["conn:ELAB_ERROR"] += 1
                return counts
            raise RuntimeError(f"{design}: {mode} exited {proc.returncode} without a usable report\n{proc.stderr}")
        data = json.loads(path.read_text())
        if mode == "conn":
            counts.update("conn:" + (issue.get("rule_id") or issue["type"]) for issue in data["issues"])
        else:
            counts.update(f"cdc:{row['category']}:{row['rule']}" for row in data["crossings"])
    return counts


def check_case(binary, case):
    expected = case.get("expected_finding")
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        control = findings(binary, case, case["control"], case.get("control_sdc") or case.get("sdc"),
                           path / "control", False)
        mutant = findings(binary, case, case["mutant"], case.get("sdc"), path / "mutant",
                          expected == "conn:ELAB_ERROR")
    added = mutant - control
    if expected and case.get("require_clean_control", False) and control[expected]:
        return False
    return bool(added[expected]) if expected else bool(added)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)
    failed = False
    with ThreadPoolExecutor(args.jobs) as pool:
        for catalog in ("public", "spyglass"):
            groups = json.loads((ROOT / f"{catalog}.json").read_text())
            cases = [case for group in groups for case in group["cases"]
                     if case.get("structural", True) or case.get("mutant") or case.get("control")]
            results = list(pool.map(lambda case: check_case(binary, case), cases))
            for case, passed in zip(cases, results):
                if not passed:
                    print("MISS", catalog, case["id"], case.get("expected_finding", ""))
            print(f"{catalog}: {sum(results)}/{len(cases)}")
            failed |= not cases or not all(results)
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
