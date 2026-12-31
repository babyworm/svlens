"""Independently check the OTP Secret2 and ROM boot transfers in pinned Earlgrey."""
import argparse
import csv
import hashlib
import json
import re
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))
from bench.opentitan.hold_flash.flash import (
    FILELIST,
    TOP,
    candidate,
    cone,
    index,
    module,
    yosys,
)

OTP = "u_otp_ctrl.gen_partitions[5].gen_buffered.u_part_buf."
ROM = "u_rom_ctrl.u_checker_fsm."
CMP = ROM + "u_compare."
PWR = "u_pwrmgr_aon."
FSM = PWR + "i_fsm."
SYNC = PWR + "i_cdc.u_sync_rom_ctrl."
KEY = "u_keymgr.u_ctrl.key_state_q"
DATA = OTP + "u_otp_ctrl_ecc_reg.data_q"
GATE = OTP + "dout_gate_q"


def require(ok, why):
    if not ok:
        raise ValueError(why)


def extract(top):
    drivers = index(top)
    nets = {n: v["bits"] for n, v in top["netnames"].items()}

    def origin(bit):
        seen = set()
        while drivers.get(bit):
            name, cell, i = drivers[bit]
            if cell["type"] != "$buf":
                break
            require(bit not in seen, "Buffer loop at " + name)
            seen.add(bit)
            bit = cell["connections"]["A"][i]
        return bit

    def net(name):
        return [origin(b) for b in nets[name]]

    def bank(name, domain, width, reset):
        q = net(name)
        require(len(q) == width and len(set(q)) == width, "Unexpected width at " + name)
        d, ad = [], []
        while len(d) < width:
            _, cell, lane = drivers[q[len(d)]]
            pins, par = cell["connections"], cell["parameters"]
            size = len(pins["Q"])
            require(lane == 0 and pins["Q"] == q[len(d):len(d) + size] and size == len(pins["D"])
                    and int(par["CLK_POLARITY"], 2) == 1 and [origin(b) for b in pins["CLK"]] == net(domain + "clk_i"),
                    "Unexpected FF clock at " + name)
            if reset is None:
                require(cell["type"] == "$dff", "Unexpected FF type at " + name)
            else:
                require(cell["type"] == "$aldff" and int(par["ALOAD_POLARITY"], 2) == 0
                        and [origin(b) for b in pins["ALOAD"]] == net(domain + "rst_ni"),
                        "Unexpected FF reset at " + name)
                ad.extend(pins["AD"])
            d.extend(pins["D"])
        if reset is not None:
            require(ad == list(reset[::-1]), "Unexpected reset value at " + name)
        return q, d

    def cut(prefix, inputs, outputs, omit=()):
        external = {b for n, bits in nets.items() if n.startswith(prefix) and n.endswith("_i")
                    and "." not in n[len(prefix):] and n not in omit for b in bits if isinstance(b, int)}
        q = [b for word in inputs.values() for b in word]
        require(len(set(q)) == len(q) and not external.intersection(q), "Aliased cut at " + prefix)
        roots = [b for word in outputs.values() for b in word]
        cells, other = cone(drivers, external.union(q), roots, None)
        return module(cells, dict(inputs, free_bits=sorted(external | other)), outputs)

    otp_q, otp_d = bank(OTP + "state_raw_q", "u_otp_ctrl.", 12, "001001101010")
    gate_q, gate_d = bank(GATE, "u_otp_ctrl.", 8, "10100101")
    data_q, data_d = bank(DATA, "u_otp_ctrl.", 704, "0" * 704)
    en = net(OTP + "buffer_reg_en")
    require(en == net(OTP + "u_otp_ctrl_ecc_reg.wren_i"), "ECC write enable disconnected")
    _, key_d = bank(KEY, "u_keymgr.", 512, None)
    require(net("u_otp_ctrl.clk_i") != net("u_keymgr.clk_i"), "Expected distinct OTP and keymgr clocks")
    # Share 0 begins 16 bytes into Secret2 in the pinned register package.
    for bit in (gate_q[0], data_q[16 * 8]):
        require(candidate(drivers, key_d, bit), "Missing path to keymgr")
    otp = cut(OTP, {"otp_q": otp_q, "gate_q": gate_q, "data_q": data_q},
              {"otp_d": otp_d, "gate_d": gate_d, "data_d": data_d, "buffer_reg_en": en})

    # Packed rstmgr_out_t has nine two-bit fields below rst_sys_n. Domain0Sel is 1.
    require(net("rstmgr_aon_resets")[19] == net("u_rom_ctrl.rst_ni")[0], "Unexpected system reset")
    require(net("u_rom_ctrl.clk_i") != net(PWR + "clk_i"), "Expected distinct ROM and power clocks")
    rom_q, rom_d = bank(ROM + "state_q", "u_rom_ctrl.", 6, "111101")
    cmp_q, cmp_d = bank(CMP + "state_q", "u_rom_ctrl.", 5, "00100")
    matches_q, matches_d = bank(CMP + "matches_q", "u_rom_ctrl.", 1, "1")
    first_q, first_d = bank(SYNC + "u_sync_1.q_o", PWR, 1, "0")
    second_q, second_d = bank(SYNC + "u_sync_2.q_o", PWR, 1, "0")
    rom = cut(ROM, {"rom_q": rom_q, "cmp_q": cmp_q, "matches_q": matches_q, "first_q": first_q, "second_q": second_q},
              {"rom_d": rom_d, "cmp_d": cmp_d, "matches_d": matches_d, "first_d": first_d, "second_d": second_d,
                   "compare_done": net(CMP + "done_o")})

    state_q, state_d = bank(FSM + "state_q", PWR, 5, "00000")
    good, done = FSM + "rom_ctrl_good_i", FSM + "rom_ctrl_done_i"
    require(net(good) == matches_q and net(done) == second_q, "Unexpected power manager link")
    for name, bits in nets.items():
        if name.startswith(FSM) and name.endswith("_i") and "." not in name[len(FSM):] and name != good:
            require(not candidate(drivers, bits, matches_q[0]), "Another payload path via " + name)
    pwr = cut(FSM, {"state_q": state_q, "good": nets[good], "second_q": nets[done]},
              {"state_d": state_d}, (good, done))
    return {"otp": otp, "rom": rom, "pwr": pwr}


def projected_codes(log, state, width):
    # Do not trust a truncated enumeration even if its first witnesses look plausible.
    end = re.findall(r"SAT solving finished - no more models found \(after (\d+) distinct solutions\)\.", log)
    rows = re.findall(rf"^\s*\\{state}\s+\S+\s+\S+\s+(\S+)\s*$", log, flags=re.MULTILINE)
    require(end == [str(len(rows))] and rows and len(rows) == len(set(rows))
            and all(len(row) == width and set(row) <= {"0", "1"} for row in rows),
            "Incomplete SAT enumeration for " + state)
    return set(rows)


def control_distances(edges, reset):
    width = len(reset)
    successors = {}
    for pair in edges:
        successors.setdefault(pair[:width], set()).add(pair[width:])
    require(len(successors) == 1 << width, "Missing source encoding in ROM transition relation")
    distance = {reset: 0}
    pending = [reset]
    for old in pending:
        for new in successors[old]:
            if new not in distance:
                distance[new] = distance[old] + 1
                pending.append(new)
    return distance


def mixed_levels(old, new):
    done = 0b001100
    a, b = int(old, 2) ^ done, int(new, 2) ^ done
    # A shared mismatch blocks Done for every old/new choice.
    return "0" if a & b else "01" if a or b else "1"


def project_samples(out, setup, edges):
    checks = [
        "-prove decode_ok 1",
        "-prove early_done 0",
        "-set invariant 1 -prove mixed_next_invariant 1",
        "-set invariant 1 -set sampled_first 1 -prove settled 1",
    ]
    entry = "-set rom_q 16 -set rom_d 12 -set invariant 1"
    controls = {
        "mixed_entry": entry + " -set sampled_first 1",
        "mixed_miss": entry + " -set sampled_q 0",
        "unordered": "-set rom_q 12 -set sampled_first 1 -set matches_changed 1",
    }
    commands = setup + ["sat -set-def-inputs -verify " + q for q in checks]
    signals = "rom_q,rom_d,cmp_q,cmp_d,take_new,sampled_q,sampled_first,settled,matches_changed,invariant"
    for name, premise in controls.items():
        (out / f"{name}.json").unlink(missing_ok=True)
        commands.append(f"sat -set-def-inputs {premise} -show {signals} -dump_json {name}.json")
    yosys(out, "mixed", "\n".join(commands) + "\n")
    log = (out / "mixed.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == len(checks)
            and log.count("SAT solving finished - model found:") == len(controls), "Missing mixed proof or control")

    query = "sat -set-def-inputs -show sampled_edge -all -max 8193"
    yosys(out, "rom_samples", "\n".join([*setup, query]) + "\n")
    samples = projected_codes((out / "rom_samples.log").read_text(), "sampled_edge", 13)
    levels = {pair: mixed_levels(pair[:6], pair[6:]) for pair in edges}
    require(samples == {pair + bit for pair, bits in levels.items() for bit in bits},
            "Mixed sampling disagrees with the RTL first stage")
    return levels


def project_rom_edges(out, setup):
    # Project the pair together. Projecting old and new separately would invent transitions.
    query = "sat -set-def-inputs -show rom_edge -all -max 4097"
    yosys(out, "rom_edges", "\n".join([*setup, query]) + "\n")
    edges = projected_codes((out / "rom_edges.log").read_text(), "rom_edge", 12)
    distance = control_distances(edges, "111101")
    levels = project_samples(out, setup, edges)
    with (out / "rom_edges.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("rom_q", "rom_d", "min_edges_to_q", "possible_first_d"))
        for pair in sorted(edges):
            writer.writerow((pair[:6], pair[6:], distance.get(pair[:6], "unreachable"), levels[pair]))


def minimum_masks(reference, changing):
    # A mask retains the reference levels. Each changing code must disagree on a fixed bit.
    diffs = [int(reference, 2) ^ int(code, 2) for code in changing]
    require(0 not in diffs, "Reference state permits a change")
    masks = [m for m in range(1 << len(reference)) if all(m & d for d in diffs)]
    cost = min(m.bit_count() for m in masks)
    return [f"{m:0{len(reference)}b}" for m in masks if m.bit_count() == cost]


def prove_masks(out, setup):
    rows, checks = [], []

    def project(state, flag, width):
        name = "project_" + flag
        query = f"sat -set-def-inputs -set {flag} 1 -show {state} -all -max 32"
        yosys(out, name, "\n".join([*setup, query]) + "\n")
        return projected_codes((out / f"{name}.log").read_text(), state, width)

    def check(path, state, reference, flag, changing):
        for mask in minimum_masks(reference, changing):
            pattern = "".join(v if m == "1" else "-" for m, v in zip(mask, reference))
            fixed = " ".join(f"-set {state}[{i}] {v}" for i, v in enumerate(reversed(pattern)) if v != "-")
            checks.append(f"sat -set-def-inputs -verify {fixed} -prove {flag} 0")
            rows.append((TOP + "." + path, flag, reference, " ".join(sorted(changing)), pattern))

    check(CMP + "state_q", "cmp_q", "11001", "matches_changed", project("cmp_q", "matches_changed", 5))
    # A data write need not toggle a lane. Enumerate the enable separately.
    union = set()
    for flag in ("gate_changed", "data_changed", "buffer_reg_en"):
        codes = project("otp_q", flag, 12)
        check(OTP + "state_raw_q", "otp_q", "100110101000", flag, codes)
        union.update(codes)
    check(OTP + "state_raw_q", "otp_q", "100110101000", "otp_update", union)

    # Neither an arbitrary mask nor a single sample establishes completion.
    rom = "cmp_q,cmp_d,compare_done,matches_changed"
    otp = "otp_q,otp_d,otp_update,gate_changed,data_changed,buffer_reg_en"
    controls = {
        "before_check": (rom, "-set cmp_q 5'b00100 -set cmp_d 5'b10010"),
        "unused_code": (rom, "-set cmp_q 5'b00001 -set compare_done 0"),
        "otp_leave": (otp, "-set otp_q 12'b100110101000 -set otp_d 12'b000011011001"),
        "otp_unused": (otp, "-set otp_q 0 -set otp_d 12'b000011011001"),
        "gate_only": (otp, "-set otp_q[9] 0 -set gate_changed 1"),
        "write_only": (otp, "-set otp_q[6] 0 -set data_changed 1"),
    }
    witnesses = []
    for name, (signals, premise) in controls.items():
        (out / f"{name}.json").unlink(missing_ok=True)
        witnesses.append(f"sat -set-def-inputs {premise} -show {signals} -dump_json {name}.json")
    yosys(out, "masks", "\n".join([*setup, *checks, *witnesses]) + "\n")
    log = (out / "masks.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == len(checks)
            and log.count("SAT solving finished - model found:") == len(controls), "Missing mask proof or witness")
    with (out / "masks.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("state", "change_flag", "reference", "changing_codes", "minimum_pattern"))
        writer.writerows(rows)


def prove(out, modules):
    (out / "dut.json").write_text(json.dumps({"modules": modules}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    widths = " ".join(f"-D {k.upper()}_BITS={len(m['ports']['free_bits']['bits'])}" for k, m in modules.items())
    setup = ["read_json dut.json", f"read_verilog -sv {widths} miter.sv",
                "hierarchy -check -top miter", "flatten", "proc", "setundef -anyseq", "opt -full", "check -assert"]
    proofs = [
        "-set otp_q 12'b100110101000 -prove otp_stable 1",
        "-set rom_q 6'b111101 -set cmp_q 5'b00100 -set first_q 0 -set second_q 0 -prove invariant 1",
        "-set invariant 1 -prove next_invariant 1",
        "-set invariant 1 -set second_q 1 -prove settled 1",
        "-set second_q 0 -prove receiver_changed 0",
        "-set cmp_q 5'b11001 -prove settled 1",
    ]
    checking = "-set rom_q 6'b010000 -set cmp_q 5'b10010 -set matches_q 1 -set matches_d 0"
    controls = {
        "write": "-set otp_q 12'b101000011100 -set buffer_reg_en 1 -set data_changed 1",
        "lock": "-set otp_q 12'b000011011001 -set gate_changed 1",
        "leave": "-set otp_q 12'b100110101000 -set otp_d 12'b111111101110",
        "checking": checking + " -set invariant 1",
        "stale": checking + " -set second_q 1 -set receiver_changed 1",
        "open": "-set invariant 1 -set second_q 1 -set receiver_changed 1",
    }
    commands = setup + ["sat -set-def-inputs -verify " + p for p in proofs]
    for name, premise in controls.items():
        (out / f"{name}.json").unlink(missing_ok=True)
        commands.append(f"sat -set-def-inputs {premise} -show-inputs -show-outputs -dump_json {name}.json")
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == len(proofs)
            and log.count("SAT solving finished - model found:") == len(controls), "Missing proof or witness")
    project_rom_edges(out, setup)
    prove_masks(out, setup)


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    (out / "rom_edges.csv").unlink(missing_ok=True)
    (out / "masks.csv").unlink(missing_ok=True)
    (out / "results.csv").unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        path, = [Path(f) for f in files if f.endswith("/" + suffix)]
        require(hashlib.sha256(path.read_bytes()).hexdigest() == digest, f"Unexpected RTL {suffix}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        if net is None:
            work = Path(tmp)
            (work / "earlgrey.f").write_text(FILELIST.read_text())
            yosys(work, "elab", f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
                  "flatten\nwrite_json -noscopeinfo net.json\n")
            net = work / "net.json"
        modules = extract(json.loads(net.read_bytes())["modules"][TOP])
    prove(out, modules)
    with (out / "results.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("sender", "receiver", "bits", "condition", "result"))
        for sender, width in ((GATE, 8), (DATA, 704)):
            writer.writerow((TOP + "." + sender, TOP + "." + KEY, width, "Secret2 IdleSt and reset inactive", "Q=D"))
        writer.writerow((TOP + "." + CMP + "matches_q", TOP + "." + FSM + "state_q", 1,
                         "overlapping resets then no reassertion", "Q=D when synchronized done else masked"))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted flattened JSON from the same pinned checkout")
    args = cli.parse_args()
    run(args.output, args.net)
