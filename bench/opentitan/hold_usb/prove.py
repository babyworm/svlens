"""Compare immediate and later sampling on the OpenTitan USB packet engine."""

import argparse
import csv
import hashlib
import json
import os
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
OT = HERE.parent / ".ot-src"
RX = "hw/ip/usb_fs_nb_pe/rtl"
SOURCE = "top_earlgrey.u_usbdev.u_reg.u_phy_config_eop_single_bit.q"
DEST = "top_earlgrey.u_usbdev.usbdev_impl.u_usb_fs_nb_pe.u_usb_fs_tx.byte_strobe_q"


def run(binary, directory, name, script):
    (directory / f"{name}.ys").write_text(script)
    with (directory / f"{name}.log").open("w") as log:
        subprocess.run(
            [binary, "-Q", "-m", "slang", "-s", f"{name}.ys"],
            cwd=directory,
            stdout=log,
            stderr=subprocess.STDOUT,
            timeout=90,
            check=True,
        )


def prove(root, out, yosys):
    root = root.resolve()
    out.mkdir(parents=True, exist_ok=True)
    labels = out / "labels.csv"
    labels.unlink(missing_ok=True)
    engine = []
    for row in (HERE / "sources.sha256").read_text().splitlines():
        expected, filename = row.split()
        path = root / filename
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise ValueError(f"Unexpected RTL in {filename}")
        if filename.startswith(RX):
            engine.append(path)

    values = []
    for name in ("original", "omit_bit_strobe"):
        d = out / name
        d.mkdir(exist_ok=True)
        files = engine.copy()
        tx = root / RX / "usb_fs_tx.sv"
        altered = name != "original"
        if altered:
            text = tx.read_text()
            gate = "bit_strobe_i && !bitstuff && !pkt_start_i"
            if text.count(gate) != 1:
                raise ValueError("expected one transmitter gate")
            i = files.index(tx)
            files[i] = (d / tx.name).resolve()
            files[i].write_text(text.replace(gate, "!bitstuff && !pkt_start_i"))

        rtl = f'-DSYNTHESIS -I"{root}/hw/ip/prim/rtl" ' + " ".join(
            f'"{path}"' for path in files
        )
        (d / "rtl.f").write_text(rtl + "\n")
        (d / "replay.f").write_text(f'"{HERE}/capture.sv" {rtl}\n')
        # Cut the original FFs before duplicating the cone. Both copies share
        # the same arbitrary pre-edge state and differ only in the EOP setting.
        option = (
            "-set-def gold_capture -set-def gate_capture -falsify -dump_json witness.json"
            if altered
            else "-verify"
        )
        run(
            yosys,
            d,
            "miter",
            f"""read_slang --top usb_fs_nb_pe -G NumInEps=12 -G NumOutEps=12 -G MaxPktSizeByte=64 -f rtl.f
hierarchy -top usb_fs_nb_pe
proc
opt_clean
delete -output o:*
expose -input t:$aldff %co1 w:* %i
delete t:$aldff
cd usb_fs_nb_pe
rename -output u_usb_fs_tx.byte_strobe_d capture
opt_clean -purge
check -assert
delete -input w:cfg_eop_single_bit_i
cd ..
copy usb_fs_nb_pe changed
cd usb_fs_nb_pe
connect -set cfg_eop_single_bit_i 0
cd changed
connect -set cfg_eop_single_bit_i 1
cd ..
miter -equiv -make_outputs -flatten usb_fs_nb_pe changed test
hierarchy -top test
check -assert
sat -set-def-inputs -show gold_capture,gate_capture,in_u_usb_fs_rx.bit_phase_q -prove trigger 0 {option}
""",
        )
        run(
            yosys,
            d,
            "capture",
            """read_slang --top usb -f replay.f
hierarchy -top usb
proc
opt_clean
check -assert
sim -clock clk_i -resetn rst_ni -rstlen 2 -n 330 -w -vcd trace.vcd
write_json final.json
""",
        )
        nets = json.loads((d / "final.json").read_bytes())["modules"]["usb"]["netnames"]
        obs = [
            nets[n]["attributes"]["init"] for n in ("trigger", "immediate", "following")
        ]
        if obs != ["10", "01" if altered else "00", "01"]:
            raise ValueError(f"Unexpected capture in {name}: {obs}")
        values.append([SOURCE, DEST, name, "sat" if altered else "unsat", *obs])
    with labels.open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(
            [
                "source",
                "dest",
                "variant",
                "same_edge_dependence",
                "start_323",
                "captured_324",
                "captured_325",
            ]
        )
        writer.writerows(values)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("out", type=Path)
    cli.add_argument("--root", type=Path, default=OT)
    cli.add_argument("--yosys", default=os.getenv("YOSYS", "yosys"))
    args = cli.parse_args()
    prove(args.root, args.out, args.yosys)
