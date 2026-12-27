"""Test the actual Earlgrey lifecycle sender under a production-end state projection."""

import argparse
import csv
import hashlib
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent
FILELIST = ROOT.parent / "filelists/top_earlgrey.f"


def encodings():
    files = set(FILELIST.read_text().splitlines())
    for line in (ROOT / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        src = ROOT.parent / name
        if str(src) not in files or hashlib.sha256(src.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Missing or changed pinned RTL: {name}")
    pkg = (ROOT.parent / ".ot-src/hw/ip/lc_ctrl/rtl/lc_ctrl_state_pkg.sv").read_text()
    words = dict(re.findall(r"(\w+)\s*=\s*16'b([01]+);", pkg))
    codes = dict(re.findall(r"(Lc\w+)\s*=\s*\{([^}]+)\}", pkg))

    def encode(name):
        bits = "".join(words[word.strip()] for word in codes[name].split(","))
        return f"{len(bits)}'b{bits}"

    return encode


def samples(trace, signal):
    identifier = re.search(r"\$var wire \d+ (\S+) \\" + signal + " ", trace)
    if not identifier:
        raise ValueError(f"Missing VCD signal {signal}")
    return re.findall(rf"^b([01]+) {re.escape(identifier[1])}$", trace, re.MULTILINE)


def run(out):
    out.mkdir(parents=True, exist_ok=True)
    report = out / "observed.csv"
    report.unlink(missing_ok=True)
    encode = encodings()
    with (ROOT / "expected.csv").open() as stream:
        rows = list(csv.DictReader(stream))

    # The reset base and the decoder step leave every unrelated input free.
    script = [
        f"read_slang --top lc_ctrl_fsm --single-unit --ignore-assertions -F {FILELIST}",
        "prep -top lc_ctrl_fsm -flatten",
        "async2sync",
        "opt_clean",
        "check -assert",
        "sat -seq 1 -set rst_ni 0 -prove lc_state_raw_q[144] 1 -prove lc_hw_debug_en_o 5 -verify",
        ("sat -seq 2 -set rst_ni 1 -set-at 1 lc_state_raw_q[144] 1 "
         "-prove-skip 1 -prove lc_hw_debug_en_o 5 -verify"),
        ("sat -seq 2 -set rst_ni 1 -set-at 1 lc_state_raw_q[144] 1 -set-at 1 lc_state_i[144] 1 "
         "-prove-skip 1 -prove lc_state_raw_q[144] 1 -verify"),
    ]
    for row in rows:
        name = row["state"]
        code = encode(name)
        if code[-145] != row["bit144"]:
            raise ValueError(f"Unexpected lifecycle bit in {name}")
        request = (
            "sat -seq 5 -set rst_ni 1 -set-at 1 rst_ni 0 -set init_req_i 1 "
            "-set lc_state_valid_i 1 -set trans_cmd_i 0 -set esc_scrap_state_i 0 "
            f"-set esc_wipe_secrets_i 0 -set lc_state_i {code} "
            f"-set lc_id_state_i {encode('LcIdBlank')} -set lc_cnt_i {encode('LcCnt1')}"
        )
        debug = {"Off": 5, "On": 10}[row["debug"]]
        script.append(
            f"{request} -prove-skip 4 -prove lc_state_raw_q {code} "
            f"-prove state_invalid_error_o 0 -prove lc_hw_debug_en_o {debug} -verify"
        )
        (out / f"{name}.vcd").unlink(missing_ok=True)
        if row["debug"] == "On":
            request += " -prove-skip 4 -prove lc_hw_debug_en_o 5 -falsify"
        script.append(
            f"{request} -show rst_ni -show fsm_state_raw_q -show lc_state_raw_q "
            f"-show lc_hw_debug_en_o -dump_vcd {name}.vcd"
        )

    (out / "lc.ys").write_text("\n".join(script) + "\n")
    with (out / "lc.log").open("w") as log:
        subprocess.run(
            ["yosys", "-m", "slang", "-Q", "-s", "lc.ys"],
            cwd=out,
            stdout=log,
            stderr=subprocess.STDOUT,
            check=True,
        )
    observed = []
    for row in rows:
        name = row["state"]
        trace = (out / f"{name}.vcd").read_text()
        state = samples(trace, "lc_state_raw_q")[-1]
        debug = samples(trace, "lc_hw_debug_en_o")[-1]
        if state != encode(name).split("'b")[1]:
            raise ValueError(f"Unexpected final state in {name}.vcd")
        observed.append((name, state[-145], {"0101": "Off", "1010": "On"}[debug]))
    with report.open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(["state", "bit144", "debug"])
        writer.writerows(observed)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    run(parser.parse_args().out)
