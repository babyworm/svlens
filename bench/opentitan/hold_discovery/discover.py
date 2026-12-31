"""Enumerate Earlgrey SPI filter crossings from pinned RTL before reading a report."""

import csv
import hashlib
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent
OT = ROOT.parent / ".ot-src"
SPI = "hw/ip/spi_device/rtl/"
DEVICE = "top_earlgrey.u_spi_device"


def enumerate_paths(ot=OT):
    # This extraction relies on the reviewed parent wiring, subregister semantics
    # and seven-beat control. Recheck those assumptions for every other revision.
    for line in (ROOT / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        if hashlib.sha256((ot / name).read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unreviewed OpenTitan input {name}")
    rtl = (ot / SPI / "spi_device_reg_top.sv").read_text()
    instances = re.finditer(r"\) u_(cmd_filter_(\d+)_filter_\d+) \((.*?)\);", rtl, re.DOTALL)
    rows = []
    for match in instances:
        stem, bank, ports = match.groups()
        (index,) = map(int, re.findall(r"\.q\s*\(reg2hw\.cmd_filter\[(\d+)\]\.q\)", ports))
        (lane,) = map(int, re.findall(rf"assign {stem}_wd = reg_wdata\[(\d+)\];", rtl))
        prefix, bit = divmod(index, 2)
        if (int(bank), lane) != divmod(index, 32):
            raise ValueError(f"Unexpected word layout at {stem}")
        rows.append(
            {
                "index": index,
                "bank": int(bank),
                "lane": lane,
                "prefix": prefix,
                "capture_bit": bit,
                "source": f"{DEVICE}.u_reg.u_{stem}.q",
                "dest": f"{DEVICE}.u_passthrough.cmd_filter",
                "control_dest": f"{DEVICE}.u_passthrough.cmd_info_7th",
            }
        )
    if [r["index"] for r in rows] != list(range(256)):
        raise ValueError("Expected one independent RW register per SPI filter bit")
    return rows


def render(rows, frozen):
    enable = "write_i && !spi_rst_ni" if frozen else "write_i"
    lines = [
        """// SPI command filter at the accepted CSR write and SPI input-clock boundaries.
module filter_bit(input logic clk_i, rst_ni, we, d, output logic q);
    always_ff @(posedge clk_i or negedge rst_ni)
        if (!rst_ni) q <= 0;
        else if (we) q <= d;
endmodule

module filter(input logic clk_i, rst_ni, spi_clk_i, spi_rst_ni,
              input logic write_i, serial_i, input logic [2:0] bank_i,
              input logic [31:0] wdata_i, output logic [1:0] cmd_filter);
    wire [255:0] cfg;
    logic [5:0] bitcnt;
    logic [7:0] opcode;
    wire [6:0] prefix = {opcode[5:0], serial_i};"""
    ]
    for r in rows:
        name = r["source"].split(".")[-2]
        lines.append(
            f"    filter_bit {name} (clk_i, rst_ni, {enable} && bank_i == 3'd{r['bank']}, "
            f"wdata_i[{r['lane']}], cfg[{r['index']}]);"
        )
    lines.append("""
    always_ff @(posedge spi_clk_i or negedge spi_rst_ni)
        if (!spi_rst_ni) begin
            bitcnt <= 0;
            opcode <= 0;
            cmd_filter <= 0;
        end else begin
            if (bitcnt != 63) bitcnt <= bitcnt + 1'b1;
            if (bitcnt < 8) opcode <= {opcode[6:0], serial_i};
            if (bitcnt == 6) cmd_filter <= cfg[{prefix, 1'b0} +: 2];
        end
endmodule
""")
    return "\n".join(lines)


def compare(rows, report):
    """Keep expected pairs even if no crossing or hold check was emitted."""
    sources = {r["source"] for r in rows}
    controls = {r["control_dest"] for r in rows}
    seen = set()
    observed = {}
    for crossing in report["crossings"]:
        if crossing["dest"] in controls:
            seen.add(crossing["dest"])
        if crossing["source"] not in sources:
            continue
        seen.add(crossing["source"])
        key = (crossing["source"], crossing["dest"])
        observed.setdefault(key, []).append(crossing)
    result = []
    for r in rows:
        path = observed.get((r["source"], r["dest"]), [])
        # A missing endpoint must not make a disjoint control appear to pass.
        pair = (r["source"], r["control_dest"])
        control = len(observed.get(pair, [])) if all(k in seen for k in pair) else None
        holds = [(c.get("hold_check") or {}).get("status", "") for c in path]
        result.append(
            dict(
                **r,
                matches=len(path),
                hold_status=" ".join(filter(None, holds)),
                control_matches=control,
            )
        )
    return result


def write_csv(path, rows):
    with path.open("w", newline="") as out:
        writer = csv.DictWriter(out, fieldnames=list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def main():
    import argparse
    from collections import Counter

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--ot", type=Path, default=OT, help="OpenTitan RTL checkout")
    parser.add_argument("--report", type=Path, help="optional full top_earlgrey CDC JSON")
    args = parser.parse_args()
    rows = enumerate_paths(args.ot)
    out = args.output
    out.mkdir(parents=True, exist_ok=True)
    write_csv(out / "endpoints.csv", rows)
    for frozen, name in ((False, "filter.sv"), (True, "filter_frozen.sv")):
        (out / name).write_text(render(rows, frozen))
    if args.report:
        report = json.loads(args.report.read_bytes())
        observed = compare(rows, report)
        write_csv(out / "observations.csv", observed)
        print(
            "expected pairs",
            len(rows),
            "matches per pair",
            Counter(r["matches"] for r in observed),
        )
        print("hold results", Counter(r["hold_status"] for r in observed))
        print(
            "disjoint pairs",
            len(rows),
            "matches per pair (None if unscorable)",
            Counter(r["control_matches"] for r in observed),
        )


if __name__ == "__main__":
    main()
