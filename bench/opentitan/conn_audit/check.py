"""Compare the pinned top_earlgrey dangling-output findings to explicit RTL opens."""

import argparse
from functools import cache
import hashlib
import json
from pathlib import Path
import re

# A population change invalidates the manual 20-port spot check.
EXPECTED_PORTS = "ef225920aded5d05215814e90ee6abd3314ae416accc93ae88931c17ed8387b3"
SEED = "svlens-conn-issues-v1"


@cache
def lines(filename):
    return Path(filename).read_text().splitlines()


def check(report, evidence):
    issues = report["issues"]
    summary = report["summary"]
    if report["top"] != "top_earlgrey" or summary["warnings"] != len(issues) or report["waived_issues"]:
        raise ValueError("expected the unwaived top_earlgrey warning population")
    if any(row["type"] != "DANGLING_OUTPUT" or row["severity"] != "WARN" for row in issues):
        raise ValueError("other finding types need separate adjudication")
    ports = {row["port"] for row in issues}
    if len(ports) != len(issues):
        raise ValueError("duplicate finding path")

    opens = {}
    for row in evidence:
        port, filename, number = row.rstrip("\n").split("\t")
        if port in opens:
            raise ValueError(f"duplicate explicit open: {port}")
        number = int(number)
        if not 1 <= number <= len(lines(filename)):
            raise ValueError(f"bad source line for {port}")
        raw = lines(filename)[number - 1]
        name = port.rsplit(".", 1)[-1]
        if not re.search(r"\." + re.escape(name) + r"\s*\(\s*\)", raw):
            raise ValueError(f"cannot verify .{name}() at {filename}:{number}")
        opens[port] = (filename, number)

    if ports != opens.keys():
        raise ValueError(f"warnings lacking explicit-open evidence = {len(ports - opens.keys())}, "
                         f"explicit opens lacking warnings = {len(opens.keys() - ports)}")
    fingerprint = hashlib.sha256("\n".join(sorted(ports)).encode()).hexdigest()
    if fingerprint != EXPECTED_PORTS:
        raise ValueError("port population changed; repeat the manual spot check")
    ranked = sorted(ports, key=lambda p: hashlib.sha256(f"{SEED}:{p}".encode()).digest())
    return {
        "paths_sha256": fingerprint,
        "dangling_warnings": len(issues),
        "explicit_open_outputs": len(opens),
        "distinct_source_lines": len(set(opens.values())),
        "spot_check_seed": SEED,
        "spot_check": [{"port": p, "file": opens[p][0], "line": opens[p][1]} for p in ranked[:20]],
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    parser.add_argument("opens", type=Path)
    args = parser.parse_args()
    with args.opens.open() as evidence:
        print(json.dumps(check(json.loads(args.report.read_text()), evidence), indent=2))
