"""Replay count-dependent data-hold cases and conditional reader traces without svlens."""

import re
import subprocess
import tempfile
from pathlib import Path


HERE = Path(__file__).resolve().parent
RTL = HERE.parents[2] / "tests/cdc/hold"


def main():
    # Unrelated modules in these files use modports unsupported by Verilator.
    source = "\n".join((RTL / f).read_text() for f in ("payload_hold.sv", "hold_rules.sv"))
    names = ("hold_sync2", "hold_tx", "hold_rx", "hold_rx_mode", "open_kind", "open_nested_count", "raw_function")
    with tempfile.TemporaryDirectory() as tmp:
        dut = Path(tmp, "dut.sv")
        with dut.open("w") as out:
            for name in names:
                module, = re.findall(rf"^module\s+{name}\b.*?^endmodule\b", source, re.MULTILINE | re.DOTALL)
                print(module, file=out)
        subprocess.run(["verilator", "--binary", "--timing", "--assert", "--top", "hold_replay",
                        "--Mdir", tmp, dut, HERE / "witness_lanes.sv", HERE / "hold_replay.sv"],
                       check=True, timeout=120)
        subprocess.run([Path(tmp, "Vhold_replay")], check=True, timeout=10)


if __name__ == "__main__":
    main()
