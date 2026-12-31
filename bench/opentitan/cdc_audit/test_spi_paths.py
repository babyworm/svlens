"""Replay the SPI command field audit on the pinned, undeclared Earlgrey design."""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import subprocess
import tempfile

BENCH = Path(__file__).resolve().parents[1]
FILELIST = BENCH / "filelists/top_earlgrey.f"
REVISION = "ed044fc9760bdf9fc075d0015ba1db07fa075355"

# spi_host_command_cdc.sv:35-39 selects two layouts of the same 46 bits.
# The .qe write strobes are separate from .q (spi_host.sv:228-252).
# spi_host_fsm.sv:109-155,332-439,450-464 and spi_host_shift_register.sv:55-108
# identify direct data and control dependencies for each non-CSID field.
REVIEW = {
    "clkdiv": "clkdiv_q clk_cntr_q",
    "csnidle": "csnidle_q",
    "csnlead": "csnlead_q lead_cntr_q",
    "csntrail": "csntrail_q",
    "fullcyc": "full_cyc_q sd_i_q",
    "cpol": "cpol_q sck_q",
    "cpha": "cpha_q sample_en_q depth_q ptr_q data_q",
    "len": "byte_cntr_q",
    "csaat": "csaat_q spi_host_st_q",
    "speed": "cmd_speed_q bit_cntr_q rx_buf_q",
    "direction": "cmd_rd_en_q cmd_wr_en_q bit_cntr_q depth_q ptr_q data_q",
}
LATCHES = ("csid_q cpol_q cpha_q full_cyc_q csnidle_q csnlead_q csntrail_q clkdiv_q "
           "csaat_q cmd_rd_en_q cmd_wr_en_q cmd_speed_q")
ACK = "dst_ack_q dst_fsm_cs"
SINKS = {
    "u_spi_core.u_fsm": LATCHES + " spi_host_st_q clk_cntr_q byte_starting_cpha1 byte_ending_cpha1 "
                         "bit_shifting_cpha1 bit_cntr_q byte_cntr_q idle_cntr_q lead_cntr_q "
                         "trail_cntr_q sample_en_q sample_en_q2",
    "u_spi_core.u_fsm.gen_csb_gen[0]": "csb_q sck_q",
    "u_spi_core.u_shift_reg": "sr_q sd_i_q rx_buf_valid_q rx_buf_q",
    "u_spi_core.u_select.u_packer": "data_q depth_q",
    "u_spi_core.u_select.u_packer.gen_unpack_mode": "ptr_q",
    "u_cmd_cdc.u_sync_reqack.u_prim_sync_reqack": ACK,
}


def classify(field, sink):
    if sink in REVIEW[field].split():
        return "review"
    # Preserve unresolved paths as a drift check only. Acceptance (FSM:175-277),
    # stall (170-173,294-327) or simultaneous events may affect these captures.
    if field == "csaat" or (field in ("direction", "cpha") and sink not in (LATCHES + " " + ACK).split()):
        return "unknown"
    if sink in {"csnidle": ["idle_cntr_q"], "csntrail": ["trail_cntr_q"],
                "speed": ["sr_q"], "fullcyc": ["sr_q", "rx_buf_q"]}.get(field, []):
        return "unknown"
    return "unrelated"


def endpoints():
    for index in (0, 1):
        host = f"top_earlgrey.u_spi_host{index}"
        for field in REVIEW:
            command = field in ("len", "csaat", "speed", "direction")
            reg = f"command_{field}" if command else f"configopts_{field}_0"
            source = f"{host}.u_reg.u_{reg}.q"
            for block, sinks in SINKS.items():
                for sink in sinks.split():
                    yield (source, f"{host}.{block}.{sink}"), classify(field, sink)

            # Default pinmux index 0 routes SD0 enable to USB wake. Only speed,
            # write enable and the registered CSB drive it (FSM:453-494).
            if index == 0 and (not command or field == "len"):
                for sink in ("astate_q", "filter_activity.stored_value_q", "filter_activity.stored_vector_q"):
                    yield (source, "top_earlgrey.u_pinmux_aon.u_usbdev_aon_wake." + sink), "wake"


def check(path):
    expected: dict[tuple[str, str], str] = dict(endpoints())
    totals = Counter(expected.values())
    if totals != {"unrelated": 572, "wake": 24, "review": 54, "unknown": 144}:
        raise ValueError(f"Incomplete endpoint matrix: {totals}")
    # A renamed ACK or wake receiver must not make all its negative checks pass.
    unseen = {dest for _, dest in expected}
    # With the filter bypass disabled, the state FF only appears as a
    # source. Its input filter still captures the SPI output enable.
    wake = "top_earlgrey.u_pinmux_aon.u_usbdev_aon_wake."
    csb = "top_earlgrey.u_spi_host0.u_spi_core.u_fsm.gen_csb_gen[0].csb_q"
    expected[csb, wake + "astate_q"] = "blocked"
    for name in ("stored_value_q", "stored_vector_q"):
        expected[csb, wake + "filter_activity." + name] = "filter"
    actual = defaultdict(list)
    with path.open() as stream:
        for row in json.load(stream)["crossings"]:
            pair = row["source"], row["dest"]
            unseen.discard(row["dest"])
            if row["source"] == wake + "astate_q":
                unseen.discard(row["source"])
            if pair in expected:
                actual[pair].append((row["rule"], row["category"], row["relationship"]))
    if unseen:
        raise SystemExit(f"Missing receivers in this design: {sorted(unseen)}")
    failures = Counter()
    for pair, group in expected.items():
        if group == "filter":
            wanted = [("Ac_cdc01", "VIOLATION", "asynchronous")]
        elif group in ("review", "unknown"):
            wanted = [("Ac_cdc01", "CAUTION", "divided")]
        else:
            wanted = []
        if actual[pair] != wanted:
            if failures[group] < 3:
                print(f"{group}: {pair[0]} -> {pair[1]} expected {wanted}, got {actual[pair]}")
            failures[group] += 1
    if failures:
        raise SystemExit(f"SPI path mismatches: {dict(failures)}")
    print("Absent: 572 unrelated fields and 24 wake paths. Retained: 54 review and 144 unresolved cautions.")


def prepared():
    checkout = BENCH / ".ot-src"
    if not (checkout / ".git").exists() or not FILELIST.is_file():
        return False
    head = subprocess.run(["git", "rev-parse", "HEAD"], cwd=checkout, capture_output=True, text=True)
    if head.returncode or head.stdout.strip() != REVISION:
        return False
    sources = [Path(s) for s in FILELIST.read_text().splitlines() if s and not s.startswith("+")]
    return (len(sources) == 494 and all(p.is_relative_to(BENCH) and p.is_file() for p in sources)
            and subprocess.run(["git", "diff", "--quiet", "HEAD", "--", "hw"], cwd=checkout).returncode == 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("svlens", type=Path, nargs="?")
    inputs.add_argument("--report", type=Path)
    args = parser.parse_args()
    if args.report:
        check(args.report)
        return
    if not prepared():
        print(f"SKIP: prepare clean OpenTitan {REVISION} and its full filelist per bench/opentitan/README.md")
        raise SystemExit(77)
    with tempfile.TemporaryDirectory() as tmp:
        run = subprocess.run([args.svlens.resolve(), "cdc", "--single-unit", "-F", FILELIST,
                              "--top", "top_earlgrey", "--format", "json", "-o", tmp, "-q"],
                             stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, timeout=900)
        if run.returncode != 254:
            raise SystemExit(f"Unexpected CDC status {run.returncode}: {run.stderr[-1000:]}")
        check(Path(tmp) / "cdc_report.json")


if __name__ == "__main__":
    main()
