"""Extract Earlgrey power manager configuration transfers without reading CDC reports."""

import argparse
import csv
import hashlib
import re
import shutil
from pathlib import Path

HERE = Path(__file__).resolve().parent


def sources(root):
    files = {}
    for entry in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = entry.split()
        data = (root / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Expected OpenTitan earlgrey_silver_release_v5 for {name}")
        files[Path(name).stem] = data.decode()
    return files


def extract(root):
    src = sources(root)
    reg = src["pwrmgr_reg_top"]
    cdc = src["pwrmgr_cdc"].splitlines(keepends=True)
    capture = "".join(cdc[151:170])
    links = dict(re.findall(r"\.(\w+)\(reg2hw\.([\w.]+)\)", src["pwrmgr"]))
    copies = re.findall(r"(slow_\w+) <= (\w+_i|main_pd_ni);", capture)
    endpoints = []
    # Keep both pulse synchronizers and the actual capture block. The two
    # resets are asserted together and the register bus is cut after decode.
    code = [
        "// Reduced from lowRISC OpenTitan ed044fc, see LICENSE.\n",
        "// Generated changes: bind generic cells and expose accepted register writes.\n",
    ]
    for cell in (
        "prim_generic_flop",
        "prim_generic_flop_2sync",
        "prim_pulse_sync",
        "prim_subreg_arb",
        "prim_subreg",
    ):
        code.append(
            src[cell].replace("module prim_generic_", "module prim_").replace('`include "prim_assert.sv"', "")
        )
    ports = [
        "input logic clk_i, clk_slow_i, rst_ni",
        "input logic [3:0] write_slot",
        "input logic [8:0] reg_wdata",
    ]
    body = [
        "  wire rst_slow_ni = rst_ni;",
        "  wire slow_cdc_sync, cdc_sync_done_o, sync_qe, busy;",
        "  wire cfg_cdc_sync_i = sync_qe & busy;",
        "  wire writable = @WRITABLE@;",
        "  prim_subreg #(.DW(1)) u_cfg_cdc_sync (",
        "    .clk_i, .rst_ni, .we(write_slot == 5 && reg_wdata[0] && !busy), .wd(1'b1),",
        "    .de(cdc_sync_done_o), .d(1'b0), .qe(sync_qe), .q(busy), .qs());",
    ]
    for dest, pin in copies:
        field = links[pin].removesuffix(".q")
        lanes = re.findall(r"\.q\s+\(reg2hw\." + re.escape(field) + r"(\[\d+\])?\.q\)", reg)
        width = f"[{len(lanes) - 1}:0] " if len(lanes) > 1 else ""
        ports.append(f"output logic {width}{dest}")
        body.append(f"  wire {width}{pin};")
        for suffix in lanes:
            regname = field.replace(".", "_") + (f"_en_{suffix[1:-1]}" if suffix else "")
            inst = "u_" + regname
            reset = re.search(r"\.RESVAL\s+\((1'h[01])\)\s+\) " + inst + r" \(", reg)[1]
            slot = re.search(r"assign " + regname + r"_we = addr_hit\[(\d+)\]", reg)[1]
            data = re.search(r"assign " + regname + r"_wd = (reg_wdata\[\d+\]);", reg)[1]
            body.extend(
                [
                    f"  prim_subreg #(.DW(1), .RESVAL({reset})) {inst} (",
                    f"    .clk_i, .rst_ni, .we(write_slot == {slot} && writable), .wd({data}),",
                    f"    .de(1'b0), .d(1'b0), .qe(), .q({pin}{suffix}), .qs());",
                ]
            )
            endpoints.append((inst, dest, int(suffix[1:-1]) if suffix else 0))
    if len(endpoints) != 12 or len(copies) != 7:
        raise ValueError("Unexpected configuration layout")
    code.append("module dut(\n  " + ",\n  ".join(ports) + "\n);\n")
    code.append("\n".join(body) + "\n")
    code.extend(cdc[95:103] + cdc[205:213])
    code.extend([capture, "endmodule\n"])
    return endpoints, "".join(code)


def render(template, mode):
    guard = {"open": "1'b1", "locked": "!busy"}[mode]
    return template.replace("@WRITABLE@", guard)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--rtl", type=Path, default=HERE.parent / ".ot-src")
    args = parser.parse_args()
    endpoints, design = extract(args.rtl)
    args.out.mkdir(exist_ok=True, parents=True)
    shutil.copyfile(args.rtl / "LICENSE", args.out / "LICENSE")
    for tag in ("open", "locked"):
        (args.out / f"{tag}.sv").write_text(render(design, tag))
    with (args.out / "pairs.csv").open("w") as handle:
        writer = csv.writer(handle)
        writer.writerow(["source", "dest", "bit"])
        for inst, dest, bit in endpoints:
            writer.writerow(
                [f"top_earlgrey.u_pwrmgr_aon.u_reg.{inst}.q", f"top_earlgrey.u_pwrmgr_aon.i_cdc.{dest}", bit]
            )


if __name__ == "__main__":
    main()
