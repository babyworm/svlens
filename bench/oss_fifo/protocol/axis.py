"""Exercise verilog-axis mutations that share the original CDC signature."""
import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from ..run import axis_cases, source

EXPECTED = {
    "axis": "PASS beats=4098 recovery=a5",
    "axis_binary": "WRITE_ENCODING",
    "axis_step_two": "PREFETCH_COUNT",
    "axis_ignore_empty": "SPURIOUS_VALID",
    "axis_ignore_full": "FULL_GUARD",
    "axis_address_zero": "ORDER",
    "axis_ignore_reset": "RESET_ADMISSION",
    "axis_force_valid": "SPURIOUS_VALID",
}


def simulate(name, rtl, last):
    with TemporaryDirectory() as tmp:
        Path(tmp, "axis_async_fifo.v").write_text(rtl)
        cmd = ["verilator", "--binary", "--timing", "--timescale", "1ns/1ps", "-j", "4",
               "--top-module", "axis_check", "-Wno-PINMISSING", "-Wno-WIDTH", "-Wno-SELRANGE",
               f"-GLAST={last}", "axis_async_fifo.v", Path(__file__).with_name("axis_check.sv")]
        subprocess.run(cmd, cwd=tmp, stdout=subprocess.DEVNULL, check=True, timeout=120)
        sim = subprocess.run(["obj_dir/Vaxis_check"], cwd=tmp, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, timeout=15)
    print(name, f"LAST={last}", sim.returncode, sim.stdout.partition("\n")[0], flush=True)
    return (sim.returncode == 0) == (name == "axis") and EXPECTED[name] in sim.stdout


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, help="offline directory with axis_async_fifo.v")
    args = parser.parse_args()
    subprocess.run(["verilator", "--version"], check=True)
    data = {name: rtl for name, _, rtl in axis_cases(source("axis_async_fifo", args.source_dir))}
    results = [simulate(name, data[name], int(name != "axis_ignore_reset")) for name in EXPECTED]
    results.append(simulate("axis", data["axis"], 0))
    if not all(results):
        raise SystemExit("Unexpected AXI stream result")
