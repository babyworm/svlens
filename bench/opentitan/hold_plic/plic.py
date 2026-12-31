"""Check unconditional PLIC sampling and enumerate the driving FFs before reading a CDC report."""

import argparse
import csv
import hashlib
import json
import subprocess
import tempfile
from collections import Counter, defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent
GW = "u_rv_plic.u_gateway."
TOP = "top_earlgrey"


def extract(module):
    nets = {k: v["bits"] for k, v in module["netnames"].items()}
    drivers = {}
    for cell in module["cells"].values():
        for port, direction in cell["port_directions"].items():
            if direction == "output":
                for index, bit in enumerate(cell["connections"][port]):
                    if isinstance(bit, int):
                        drivers[bit] = (cell, index) if bit not in drivers else None

    def driver(bit, kind):
        item = drivers.get(bit)
        if not item or item[0]["type"] != kind:
            raise ValueError(f"Expected one {kind} driver at bit {bit}")
        return item

    def through_ports(bit):
        seen = set()
        while (item := drivers.get(bit)) and item[0]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Circular port alias")
            seen.add(bit)
            bit = item[0]["connections"]["A"][item[1]]
        return bit

    src, q = nets[GW + "src_i"], nets[GW + "src_q"]
    ff, _ = driver(q[0], "$aldff")
    if ff["connections"] != {
        "Q": q,
        "D": src,
        "CLK": nets[GW + "clk_i"],
        "ALOAD": nets[GW + "rst_ni"],
        "AD": ["0"] * len(q),
    } or any(driver(bit, "$aldff") != (ff, i) for i, bit in enumerate(q)):
        raise ValueError("Expected src_q to sample src_i in order without an enable")
    params = ff["parameters"]
    if int(params["CLK_POLARITY"], 2) != 1 or int(params["ALOAD_POLARITY"], 2) != 0:
        raise ValueError("Expected rising clock and active-low reset")
    clk = through_ports(ff["connections"]["CLK"][0])

    # The top concatenation assigns IDs in packed bit order. ID zero is reserved.
    vector, _ = driver(nets["intr_vector"][0], "$buf")
    pins = vector["connections"]["A"]
    if (
        vector["connections"]["Y"] != nets["intr_vector"]
        or pins[0] != "0"
        or len(pins) != len(src)
        or through_ports(src[0]) != "0"
    ):
        raise ValueError("Unexpected top interrupt vector")
    pending = []
    for index, bit in enumerate(pins[1:], 1):
        net = through_ports(bit)
        if through_ports(src[index]) != net:
            raise ValueError(f"Wrong gateway routing at ID {index}")
        cell, lane = drivers.get(net) or (None, None)
        if cell and cell["type"] == "$and":
            for port in ("A", "B"):
                pending.append((index, bit, through_ports(cell["connections"][port][lane]), "and"))
        else:
            pending.append((index, bit, net, "wire"))

    wanted = {net for _, _, net, _ in pending}
    names = defaultdict(list)
    intr = {}
    for name, bits in nets.items():
        if name.startswith("$"):
            continue
        for lane, bit in enumerate(bits):
            if bit in wanted and "." in name:
                names[bit].append(name)
            if name.startswith("intr_") and "." not in name:
                intr[bit] = (name, lane)
    rows = []
    for index, bit, net, logic in pending:
        cell, lane = driver(net, "$aldff")
        (name,) = names[net]
        # Slang flattens the scope containing prim_intr_hw's procedural driver.
        if "prim_intr_hw.sv:" in cell.get("attributes", {}).get("src", ""):
            name = name.removesuffix(".intr_o") + ".gen_flop_intr_output.intr_o"
        signal, signal_bit = intr[bit]
        rows.append(
            {
                "plic_id": index,
                "interrupt": signal,
                "interrupt_bit": signal_bit,
                "source": f"{TOP}.{name}",
                "source_bit": lane,
                "logic": logic,
                "same_clock_net": through_ports(cell["connections"]["CLK"][0]) == clk,
                "dest": f"{TOP}.{GW}src_q",
            }
        )
    return rows


def compare(rows, crossings):
    by_pair = defaultdict(list)
    for c in crossings:
        if c["dest"].startswith(f"{TOP}.{GW}"):
            by_pair[c["source"], c["dest"]].append(c)
    grouped = defaultdict(list)
    for r in rows:
        grouped[r["source"], r["dest"]].append(r)

    def direct(matches):
        return matches[0].get("direct_capture", False) if len(matches) == 1 else None

    observations = []
    for pair, bits in grouped.items():
        matches = by_pair[pair]
        controls = {}
        for name in ("ip_o", "ia"):
            control = by_pair[pair[0], f"{TOP}.{GW}{name}"]
            controls[name + "_matches"] = len(control)
            controls[name + "_direct"] = direct(control)
        observations.append(
            {
                "source": pair[0],
                "dest": pair[1],
                "plic_ids": " ".join(str(b["plic_id"]) for b in bits),
                "same_clock_net": bits[0]["same_clock_net"],
                "logic": bits[0]["logic"],
                "matches": len(matches),
                "direct_capture": direct(matches),
                **controls,
                "relationship": " ".join(c.get("relationship", "") for c in matches),
                "hold_status": " ".join((c.get("hold_check") or {}).get("status", "") for c in matches),
            }
        )
    return observations


def gateway_source(filelist):
    files = filelist.read_text().splitlines()
    source = None
    for line in (ROOT / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        (path,) = [Path(f) for f in files if f.endswith("/" + suffix)]
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unreviewed input {path}")
        if path.name == "rv_plic_gateway.sv":
            source = path.read_text()
    if source is None:
        raise ValueError("Missing gateway source")
    return source


def prove(yosys, source, work, log):
    observed = source.replace(
        "output logic [N_SOURCE-1:0] ip_o",
        "output logic [N_SOURCE-1:0] ip_o, output wire sampled, output wire retained",
    ).replace(
        "endmodule",
        """
  logic [N_SOURCE-1:0] previous;
  always_ff @(posedge clk_i) previous <= src_i;
  assign sampled = src_q == previous;
  assign retained = &ip_o[N_SOURCE-1:1] && &ia[N_SOURCE-1:1] && previous == '0;
endmodule""",
    )
    (work / "observe.sv").write_text(observed)
    subprocess.run(
        [yosys, "-Q", "-T", "-q", "-l", str(log), "-s", str(ROOT / "gateway.ys")],
        check=True,
        cwd=work,
    )
    if log.read_text().count("SAT proof finished - no model found: SUCCESS!") != 2:
        raise ValueError("Expected two completed SAT proofs")


def write(path, rows):
    with path.open("w", newline="") as out:
        writer = csv.DictWriter(out, fieldnames=list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--filelist", type=Path, default=ROOT.parent / "filelists/top_earlgrey.f")
    parser.add_argument("--yosys", default="yosys", help="Yosys with the slang plugin")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--report", type=Path, help="optional full top_earlgrey CDC JSON")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    source = gateway_source(args.filelist)
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        prove(args.yosys, source, work, out / "gateway.log")
        (work / "earlgrey.f").symlink_to(args.filelist.resolve())
        commands = (
            f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f; "
            "flatten; write_json -noscopeinfo net.json"
        )
        subprocess.run([args.yosys, "-m", "slang", "-Q", "-T", "-q", "-p", commands], check=True, cwd=work)
        rows = extract(json.loads((work / "net.json").read_bytes())["modules"][TOP])
    if {r["plic_id"] for r in rows} != set(range(1, 180)):
        raise ValueError("Gateway width differs from the 180-bit SAT instance")
    write(out / "endpoints.csv", rows)
    print("FF bit paths", len(rows), Counter(r["logic"] for r in rows))
    if args.report:
        observed = compare(rows, json.loads(args.report.read_bytes())["crossings"])
        write(out / "observations.csv", observed)
        print(
            "FF pairs",
            len(observed),
            Counter(
                (
                    r["same_clock_net"],
                    r["matches"],
                    r["relationship"],
                    r["direct_capture"],
                    r["hold_status"],
                )
                for r in observed
            ),
        )


if __name__ == "__main__":
    main()
