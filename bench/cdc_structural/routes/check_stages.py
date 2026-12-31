"""Check the actual source of every bit on the last D port."""

import csv
from pathlib import Path

from check_wide import read_pins

HERE = Path(__file__).resolve().parent


def stages():
    template = (HERE / "stages.sv").read_text()
    with (HERE / "stages.csv").open() as file:
        for case in csv.DictReader(file):
            for link in ("direct", "wire"):
                target = "= second_q;" if link == "wire" else "= final_d;"
                text = template.replace(target, "= " + case["expression"] + ";")
                yield case["id"] + "_" + link, text, case["lsb_first"], int(case["stages"])


def check():
    total = 0
    for name, rtl, expected, depth in stages():
        wires, flops, _ = read_pins(rtl)
        source = wires["d"]
        for stage in ("launch_q", "first_q", "second_q", "q"):
            ff = flops[tuple(wires[stage])]
            assert ff["CLK"] == wires["src_clk" if stage == "launch_q" else "dst_clk"]
            if stage == "q":
                actual = "".join(str(source.index(bit)) for bit in ff["D"])
                assert expected == actual and depth == (3 if actual == "0123" else 2), name
            else:
                assert ff["D"] == source, name
            source = wires[stage]
        total += 1
    print(f"Verified {total} third-stage D/Q maps.")


if __name__ == "__main__":
    check()
