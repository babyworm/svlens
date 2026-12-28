"""Compare output review hints with the independent MIO endpoint inventory."""

import argparse
import csv
import json
import mmap
import re
from pathlib import Path

EXPECTED = Path(__file__).with_name("expected.csv")
PREFIX = ("top_earlgrey.mio_out_o", "top_earlgrey.mio_oe_o")
SPI = "top_earlgrey.u_spi_host1.u_spi_core.u_fsm."


def labels():
    with EXPECTED.open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    result = {r["port"]: r for r in rows}
    if len(rows) != 94 or set(result) != {
        f"{p}[{i}]" for p in PREFIX for i in range(47)
    }:
        raise ValueError(
            "Expected exactly one row for each of 47 MIO data and 47 enable bits"
        )
    return result


def read_report(path):
    # Skip network and RTL excerpts. Only the embedded CDC JSON is evidence.
    with (
        path.open("rb") as stream,
        mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data,
    ):
        marker = b'<script id="report-data" type="application/json">'
        start = data.find(marker)
        if start < 0:
            return json.load(stream)["crossings"]
        start += len(marker)
        end = data.find(b"</script>", start)
        if end < 0:
            raise ValueError("Unterminated report-data script")
        return json.loads(data[start:end])["crossings"]


def witness(row, ff, clock):
    # svlens reports whole FF banks and may identify the generate scope
    # that assigns the SPI register. Its clock resolver folds the AON buffer.
    bank = re.sub(r"\[\d+\]$", "", ff)
    names = {bank, ff}
    if bank == SPI + "csb_q":
        names.add(SPI + "gen_csb_gen[0].csb_q")
    clocks = {clock, "clk_aon_i"} if clock == "clk_aon_powerup" else {clock}
    return any(
        f"{name} ({domain})" in row.get("rationale", "")
        for name in names.intersection(row.get("path", []))
        for domain in clocks
    )


def compare(rows):
    expected = labels()
    found, duplicate, extra, incomplete = set(), set(), set(), set()
    for row in rows:
        dest = row["dest"]
        if row["rule"] != "Port_output" or dest.partition("[")[0] not in PREFIX:
            continue
        if dest not in expected:
            extra.add(dest)
            continue
        if dest in found:
            duplicate.add(dest)
        found.add(dest)
        label = expected[dest]
        if row["category"] != "CAUTION" or not all(
            witness(row, label["ff_" + arm], label["clock_" + arm])
            for arm in ("a", "b")
        ):
            incomplete.add(dest)
    return {
        "data": sum(name.startswith(PREFIX[0]) for name in found),
        "enable": sum(name.startswith(PREFIX[1]) for name in found),
        "present": len(found),
        "verified": len(found - incomplete),
        "missing": sorted(expected.keys() - found),
        "incomplete": sorted(incomplete),
        "duplicate": sorted(duplicate),
        "extra": sorted(extra),
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path, help="svlens CDC JSON or HTML")
    args = parser.parse_args()
    result = compare(read_report(args.report))
    print(json.dumps(result, indent=2))
    raise SystemExit(
        int(any(result[k] for k in ("missing", "incomplete", "duplicate", "extra")))
    )
