"""Check the pinned depth-two FIFO and one operand change in a temporary copy."""
import argparse
from collections import Counter
import json
from pathlib import Path
import subprocess
import tempfile

from test_spi_paths import BENCH, FILELIST, REVISION, prepared

HERE = Path(__file__).resolve().parent
RTL = BENCH / ".ot-src/hw/ip/prim/rtl"
FIFO = RTL / "prim_fifo_async.sv"


def expected():
    instances = [("u_autoblock", "auto_block_timer", "auto_block_timer"),
                 ("u_keyintr", "key_intr_timer", "key_intr_timer"),
                 ("u_combo", "debounce_timer", "debounce_timer")]
    for i in range(4):
        instances.extend([(f"u_combo.gen_com_det[{i}]", "combo_timer", "combo_timer"),
                          (f"u_combo.gen_combo_act[{i}].i_combo_act", "ec_rst_pulse", "ec_rst_timer")])
    for owner, instance, timer in instances:
        parent = "top_earlgrey.u_sysrst_ctrl_aon." + owner
        fifo = parent + ".i_cfg_" + instance
        for sink in (fifo + ".fifo_rptr_q", fifo + ".fifo_rptr_gray_q", parent + ".cfg_" + timer):
            yield "VIOLATION", "Ac_cdc01", fifo + ".sync_rptr.u_sync_2.q_o", sink, "clk_io_div4_root", "clk_aon_i"


def findings(binary, sources, dest, declared):
    cmd = [binary, "cdc", "--single-unit", "-F", sources, "--top", "top_earlgrey",
           "--format", "json", "-o", dest, "-q"]
    if declared:
        cmd += ["--declare", HERE / "top-earlgrey-declarations.yaml"]
    run = subprocess.run(cmd, stdout=subprocess.DEVNULL, timeout=900)
    if run.returncode != 254:
        raise RuntimeError(f"Unexpected exit code {run.returncode}")
    with (dest / "cdc_report.json").open() as f:
        rows = json.load(f)["crossings"]
    fields = ("category", "rule", "source", "dest", "source_domain", "dest_domain")
    return Counter(tuple(r.get(k, "") for k in fields) for r in rows)


def simulate(folder, rtl, depth, reads):
    # A single write must deliver one word. Record the original stall explicitly.
    generated = FILELIST.parent / "generated/top_earlgrey"
    obj = folder / f"obj-{depth}-{reads}"
    subprocess.run(["verilator", "--binary", "--timing", "--timescale", "1ns/1ps", "-j", "4",
                    "--top-module", "single_write", f"-GDepth={depth}", f"-GExpectedReads={reads}",
                    "-DSYNTHESIS", f"-I{RTL}", "--Mdir", obj, generated / "prim_flop.sv",
                    generated / "prim_flop_2sync.sv", rtl, HERE / "single_write.sv"],
                   check=True, stdout=subprocess.DEVNULL, timeout=180)
    subprocess.run([obj / "Vsingle_write"], check=True, timeout=10, cwd=folder)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("svlens", type=Path)
    parser.add_argument("--simulate", action="store_true", help="Also run the Verilator transfer controls")
    parser.add_argument("--declared", action="store_true", help="Use the example CDC declarations in both runs")
    args = parser.parse_args()
    if not prepared():
        raise SystemExit(f"Prepare clean OpenTitan {REVISION} per bench/opentitan/README.md")
    design = FIFO.read_text()
    files = FILELIST.read_text()
    line = "assign fifo_wptr_sync_combi = {fifo_wptr_gray_sync[PTR_WIDTH-1], ^fifo_rptr_gray_sync};"
    if design.count(line) != 1 or files.count(str(FIFO)) != 1:
        raise SystemExit("Recheck the FIFO implementation and file list")
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        variant = folder / FIFO.name
        variant.write_text(design.replace(line, line.replace("^fifo_rptr_gray_sync", "^fifo_wptr_gray_sync")))
        changed = folder / "variant.f"
        changed.write_text(files.replace(str(FIFO), str(variant)))
        before = findings(args.svlens.resolve(), FILELIST, folder / "before", args.declared)
        after = findings(args.svlens.resolve(), changed, folder / "after", args.declared)
        targets = Counter(expected())
        if len(targets) != 33 or before - after != targets or after - before or after & targets:
            raise SystemExit("Expected only the 33 read-domain paths from the 11 return pointers to disappear")
        print("Matched all 33 pointer paths, no other site or grade changes", flush=True)
        if args.simulate:
            simulate(folder, FIFO, 2, 0)
            simulate(folder, variant, 2, 1)
            simulate(folder, FIFO, 4, 1)


if __name__ == "__main__":
    main()
