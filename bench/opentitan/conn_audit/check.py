"""Check explicit RTL opens and selected approximate lanes in pinned Earlgrey."""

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


def check_lanes(rows):
    # keymgr.sv:299,361,412 replicates 32 bits on one mux arm. The
    # differential alert pair and I2C output enables use bitwise inversion.
    origin = "top_earlgrey.u_keymgr.u_lfsr.state_o[63:0]"
    data = "top_earlgrey.u_keymgr.u_kmac_if.gen_data_i[799:0]"
    alert = "top_earlgrey.u_uart0.gen_alert_tx[0].u_prim_alert_sender.u_prim_generic_flop"
    expected = {
        (origin, data): {(bit % 32, bit) for bit in range(800)},
        (alert + ".q_o[1:0]", alert + ".d_i[1:0]"): {(0, 0), (0, 1)},
    }
    pinmux = "top_earlgrey.u_pinmux_aon.periph_to_mio_oe_i[71:0]"
    for index in range(3):
        core = f"top_earlgrey.u_i2c{index}.i2c_core"
        expected[core + ".sda_o", pinmux] = {(0, 32 + 2 * index)}
        expected[core + ".scl_o", pinmux] = {(0, 33 + 2 * index)}

    # A run of adjacent ordinal pairs can occupy one report row.
    for row in rows:
        pair = row["source"], row["dest"]
        if pair not in expected:
            continue
        src, dst = row.get("source_bits", {}), row.get("dest_bits", {})
        if (row["kind"] != "approximate" or
                any(type(r.get(k)) is not int for r in (src, dst) for k in ("low", "high")) or
                src["high"] < src["low"] or src["high"] - src["low"] != dst["high"] - dst["low"]):
            raise ValueError(f"invalid lane mapping: {row}")
        for offset in range(src["high"] - src["low"] + 1):
            bits = src["low"] + offset, dst["low"] + offset
            if bits not in expected[pair]:
                raise ValueError(f"unexpected or duplicate connection: {row}")
            expected[pair].remove(bits)
    for pair, missing in expected.items():
        if missing:
            raise ValueError(f"missing {len(missing)} lanes for {pair}, including {min(missing)}")
    return {"replicated": 800, "inverted": 8}


def check(report, evidence, source_root=Path(".")):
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
        source = lines(source_root / filename)
        if not 1 <= number <= len(source):
            raise ValueError(f"bad source line for {port}")
        raw = source[number - 1]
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
        "checked_approximate_lanes": check_lanes(report["connections"]),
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
    parser.add_argument("--source-root", type=Path, default=Path.cwd(),
                        help="working directory used to run open_outputs")
    args = parser.parse_args()
    with args.opens.open() as evidence:
        print(json.dumps(check(json.loads(args.report.read_text()), evidence, args.source_root), indent=2))
