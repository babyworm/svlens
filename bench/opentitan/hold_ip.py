"""Recheck unresolved Earlgrey pairs with the containing IP as the top."""

import argparse
import csv
import json
import subprocess
import tempfile
from collections import Counter, defaultdict
from pathlib import Path

from evaluate import hold_result

ROOT = Path(__file__).resolve().parent
# The second value records explicit parameter overrides in top_earlgrey.
# A fresh IP elaboration uses module defaults and free boundary inputs.
IPS = {
    "u_spi_device": ("spi_device", True),
    "u_usbdev": ("usbdev", False),
    "u_pinmux_aon": ("pinmux", True),
    "u_sysrst_ctrl_aon": ("sysrst_ctrl", False),
    "u_pwrmgr_aon": ("pwrmgr", False),
    "u_lc_ctrl": ("lc_ctrl", True),
    "u_adc_ctrl_aon": ("adc_ctrl", True),
    "u_dm_top": ("rv_dm", True),
    "u_clkmgr_aon": ("clkmgr", False),
    "u_aon_timer_aon": ("aon_timer", False),
}


def instance(row):
    left, right = (row[k].split(".", 2) for k in ("source", "dest"))
    if (
        len(left) != 3
        or len(right) != 3
        or left[0] != "top_earlgrey"
        or right[0] != left[0]
    ):
        raise ValueError("Expected a top_earlgrey register pair")
    return left[1] if left[1] == right[1] else None


def compare(pairs, reports):
    indexed = defaultdict(list)
    for top, rows in reports.items():
        for row in rows:
            indexed[top, row["source"], row["dest"]].append(row)
    fields = ("source_file", "source_line", "dest_file", "dest_line")
    for pair in pairs:
        if hold_result(pair) != "unproven":
            continue
        src, dst = pair["source"], pair["dest"]
        block = instance(pair)
        top, overrides = IPS.get(block or "", ("", False))
        result = "cross_ip" if block is None else "unsupported"
        params = ""
        steps = 0
        if top:
            params = "overrides_unchecked" if overrides else "defaults"
            local = [top + "." + key.split(".", 2)[2] for key in (src, dst)]
            rows = indexed[top, local[0], local[1]]
            if not rows:
                result = "missing"
            elif len(rows) != 1:
                result = "ambiguous"
            elif any(not pair.get(k) or pair[k] != rows[0].get(k) for k in fields):
                result = "different_rtl"
            else:
                result = hold_result(rows[0])
                steps = len((rows[0].get("hold_check") or {}).get("trace", []))
        yield {
            "source": src,
            "dest": dst,
            "soc_result": "unproven",
            "ip": top,
            "parameters": params,
            "ip_result": result,
            "trace_steps": steps,
        }


def run(binary, top, out, *, sgdc=None):
    out.mkdir(parents=True, exist_ok=True)
    # A failed elaboration must never reuse an older report.
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        cmd = [
            str(binary),
            "cdc",
            "--single-unit",
            "--top",
            top,
            "-F",
            str(ROOT / "filelists/top_earlgrey.f"),
            *(["--sgdc", str(sgdc)] if sgdc else []),
            "--format",
            "json",
            "-q",
            "-o",
            tmp,
        ]
        with (out / "run.log").open("w") as log:
            code = subprocess.run(
                cmd, stdout=log, stderr=subprocess.STDOUT, timeout=180, check=False
            ).returncode
        report = Path(tmp) / "cdc_report.json"
        if not 0 <= code < 255 or not report.is_file():
            raise RuntimeError(f"Failed to elaborate {top}, see {out}/run.log")
        rows = json.loads(report.read_bytes())["crossings"]
        report.replace(out / "cdc_report.json")
    return rows


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("soc", type=Path)
    cli.add_argument("--binary", type=Path, required=True)
    cli.add_argument("--output", type=Path, required=True)
    args = cli.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    path = args.output / "ip.csv"
    path.unlink(missing_ok=True)
    pairs = [
        r
        for r in json.loads(args.soc.read_bytes())["crossings"]
        if hold_result(r) == "unproven"
    ]
    if not pairs:
        cli.error("No unresolved holds in the report")
    instances = {instance(r) for r in pairs}
    reports = {
        top: run(args.binary.resolve(), top, args.output / top)
        for key, (top, _) in IPS.items()
        if key in instances
    }
    rows = list(compare(pairs, reports))
    with path.open("w", newline="") as f:
        w = csv.DictWriter(f, list(rows[0]), lineterminator="\n")
        w.writeheader()
        w.writerows(rows)
    for key, count in sorted(Counter((r["ip"], r["ip_result"]) for r in rows).items()):
        print(*key, count)


if __name__ == "__main__":
    main()
