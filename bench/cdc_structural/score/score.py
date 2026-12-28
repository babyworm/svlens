"""Compare one svlens executable to fixed asynchronous FF-pair labels."""

import argparse
import csv
import hashlib
import json
import re
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "routes"))
from check_readers import readers
from check_stages import stages
from check_wide import designs

ALERT = {"VIOLATION", "CAUTION"}
# These are the structural policies of the fixtures. A mask permits
# either silence or an INFO exclusion. An absent edge expects silence.
POLICY = {
    "absent": (None, None, None),
    "masked": (None, None, None),
    "copy": ("INFO", "Ac_cdc01", "two_ff"),
    "raw": ("VIOLATION", "Ac_cdc01", "none"),
    "mixed": ("VIOLATION", "Ac_cdc01", "none"),
    "control": ("VIOLATION", "Ac_cdc01", "none"),
    "logic": ("CAUTION", "Ac_cdc02", "two_ff"),
    "tap": ("VIOLATION", "Ac_cdc05", "two_ff"),
    "depth2": ("VIOLATION", "Ac_cdc04", "two_ff"),
    "depth3": ("CAUTION", "Ac_cdc04", "three_ff"),
}


def table(name):
    with (ROOT / name).open(newline="") as file:
        return list(csv.DictReader(file))


def cases():
    clocks = ["--sdc", ROOT / "clocks.sdc"]
    for name in ("counts", "reductions"):
        labels = [(src, row["capture"], {"0": "masked", "1": "raw"}[row[src]])
                  for row in table(name + "/labels.csv") for src in ("lo_q", "hi_q")]
        yield name, "lanes", (ROOT / name / "lanes.sv").read_text(), clocks, labels

    for form in ("lanes", "nested", "named", "output", "locals"):
        name = "tasks/" + form
        rtl = (ROOT / (name + ".sv")).read_text()
        for row in table("tasks/labels.csv" if form == "lanes" else name + ".csv"):
            mode = row["mode"]
            args = [*clocks, "-G", "MODE=" + mode]
            if form == "locals":
                labels = [("src", dest, {"side": "absent", "src": role}[row[dest]])
                          for dest, role in (("first", "copy"), ("raw", "raw"))]
                yield name, mode, rtl, args, labels
            else:
                for depth, role in (("1", "raw"), ("2", "copy")):
                    label = {"side": "absent", "src": role}[row["driver"]]
                    yield name, f"{mode}-{depth}", rtl, [*args, "-G", "STAGES=" + depth], [("src", "first", label)]
    labels = [("src", r["target"], "raw" if r["driver"] == "src" else "masked")
              for r in table("tasks/masks.csv") if r["driver"] in ("0", "1", "src")]
    yield "tasks/masks", "masks", (ROOT / "tasks/masks.sv").read_text(), clocks, labels

    labels = [(r["launch"], r["first"], r["role"]) for r in table("routes/bypass.csv")]
    yield "routes/bypass", "bypass", (ROOT / "routes/bypass.sv").read_text(), [], labels
    for name, rtl, roles in designs():
        yield "routes/wide", name, rtl, [], [(s, "first_q", role) for s, role in roles.items()]
    for name, rtl, role in readers():
        yield "routes/readers", name, rtl, [], [("s", "f", role)]
    for name, rtl, _, depth in stages():
        yield "routes/stages", name, rtl, ["--sync-stages", "3"], [("launch_q", "first_q", f"depth{depth}")]


def empty():
    fields = ("missing", "extra", "omitted", "alert_as_info", "missing_info", "unexpected_info",
              "wrong_rule", "wrong_category", "wrong_sync", "wrong_depth", "duplicates", "unexpected")
    return {"unit": "async_ff_pair", "labels": 0, "tp": 0, "fn": 0, "fp": 0, "tn": 0,
            **{key: [] for key in fields}, "evidence": {}}


def add(result, case, labels, rows):
    expected = {("top." + s, "top." + d): role for s, d, role in labels}
    if not expected or len(expected) != len(labels):
        raise ValueError(f"{case}: empty or duplicate reference pairs")
    actual = defaultdict(list)
    for row in rows:
        if not row["rule"].startswith("Ac_cdc"):
            continue
        if row["category"] not in ALERT | {"INFO"}:
            raise ValueError(f"unexpected Ac_cdc category {row['category']}")
        # The task fixtures declare first and raw in top. A generated
        # always block can add one unnamed scope to the reported writer.
        dest = re.sub(r"^top\.genblk\d+\.(?=first$|raw$)", "top.", row["dest"])
        actual[row["source"], dest].append((row["category"], row["rule"], row["sync_type"], row.get("sync_stages")))

    for pair in sorted(expected.keys() | actual.keys()):
        key = f"{case}:{pair[0]}->{pair[1]}"
        seen = actual[pair]
        role = expected.get(pair)
        issues = []
        if len(seen) > 1:
            issues.append("duplicates")
        if role is None:
            issues.append("unexpected")
        else:
            category, rule, sync = POLICY[role]
            positive = category in ALERT
            alert = any(entry[0] in ALERT for entry in seen)
            result["labels"] += 1
            outcome = ("tp" if alert else "fn") if positive else ("fp" if alert else "tn")
            result[outcome] += 1
            if positive != alert:
                issues.append("missing" if positive else "extra")
            if category and not seen:
                issues.append("omitted")
            info = any(entry[0] == "INFO" for entry in seen)
            if positive and not alert and info:
                issues.append("alert_as_info")
            if role == "copy" and not info:
                issues.append("missing_info")
            if role == "absent" and info:
                issues.append("unexpected_info")
            if rule and seen:
                for field, value, i in (("wrong_rule", rule, 1), ("wrong_category", category, 0),
                                        ("wrong_sync", sync, 2)):
                    if any(entry[i] != value for entry in seen):
                        issues.append(field)
                if role.startswith("depth") and any(entry[3] != int(role[-1]) for entry in seen):
                    issues.append("wrong_depth")
        if issues:
            result["evidence"][key] = {"expected": role, "observed": seen}
            for field in issues:
                result[field].append(key)


def analyze(binary, rtl, options):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        cmd = [binary, "cdc", "--top", "top", "top.sv", "--strict", "--format", "json", "-o", ".", "-q", *options]
        run = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True, timeout=30, check=False)
        report = Path(tmp, "cdc_report.json")
        if run.returncode not in range(255) or not report.is_file():
            raise RuntimeError(f"analysis failed (exit {run.returncode}): {run.stderr}")
        data = json.loads(report.read_text())
        counts = data["summary"]
        if run.returncode != min(254, counts["violations"] + counts["cautions"]):
            raise RuntimeError("strict exit code disagrees with summary")
        if not isinstance(data["crossings"], list):
            raise TypeError("expected a list of crossings")
        return data["crossings"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("svlens", type=Path)
    parser.add_argument("--extended-checks", action="store_true")
    parser.add_argument("--json", type=Path, help="write JSON here instead of stdout")
    args = parser.parse_args()
    binary = args.svlens.resolve(strict=True)
    datasets = defaultdict(empty)
    seen = set()
    for family, case, rtl, options, labels in cases():
        if (family, case) in seen:
            raise ValueError(f"Repeated design {family}/{case}")
        seen.add((family, case))
        try:
            rows = analyze(binary, rtl, [*options, "--extended-checks"] if args.extended_checks else options)
            add(datasets[family], case, labels, rows)
        except Exception as error:
            raise RuntimeError(f"{family}/{case}: {error}") from error
    summary = sys.stdout if args.json else sys.stderr
    print("dataset labels TP FN FP TN wrong_rule omitted", file=summary)
    for family, data in datasets.items():
        pos, neg = data["tp"] + data["fn"], data["tn"] + data["fp"]
        data["recall"] = data["tp"] / pos if pos else None
        data["fpr"] = data["fp"] / neg if neg else None
        print(family, *(data[k] for k in ("labels", "tp", "fn", "fp", "tn")),
              len(data["wrong_rule"]), len(data["omitted"]), file=summary)
    report = json.dumps({"tool": binary.name, "sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
                         "extended_checks": args.extended_checks, "datasets": datasets}, indent=2)
    if args.json:
        args.json.write_text(report + "\n")
    else:
        print(report)


if __name__ == "__main__":
    main()
