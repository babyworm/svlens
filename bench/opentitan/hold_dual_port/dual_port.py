"""Check the two physical RAM directions from idle startup on pinned Earlgrey."""
import argparse
import csv
import hashlib
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys
from bench.opentitan.hold_usb_idle import usb_idle

RAM = "u_memory_2p.u_mem."
PE = "usbdev_impl.u_usb_fs_nb_pe."


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def extract(top, drivers, ip):
    spi = ip == "spi_device"
    scope = f"u_{ip}."

    def bits(name):
        return top["netnames"][scope + name]["bits"]

    def root(x):
        seen = set()
        while drivers.get(x):
            _, c, lane = drivers[x]
            if c["type"] != "$buf":
                break
            require(x not in seen, "Alias loop")
            seen.add(x)
            x = c["connections"]["A"][lane]
        return x

    def alias(actual, name):
        return list(map(root, actual)) == list(map(root, bits(name)))

    inputs = {"tl": bits("tl_i"), "rst": bits("rst_ni"), "q": []}
    require(len(inputs["tl"]) == 107, "Unexpected TileLink bus")
    outputs = {"reg_we": bits("u_reg.reg_we"), "d": []}

    def bank(name, reset, clock, held=False):
        q = bits(name)
        _, c, _ = drivers[q[0]]
        p, param = c["connections"], c["parameters"]
        require(c["type"] == "$aldff" and p["Q"] == q and alias(p["ALOAD"], reset)
                and alias(p["CLK"], clock) and int(param["CLK_POLARITY"], 2) == 1
                and int(param["ALOAD_POLARITY"], 2) == 0
                and p["AD"] == ["1" if held else "0"] * len(q), "Unexpected FF " + name)
        if held:
            inputs["cnt"] = q
        else:
            inputs["q"].extend(q)
            outputs["d"].extend(p["D"])

    if spi:
        inputs.update(scan=top["netnames"]["scanmode_i"]["bits"], csb=top["netnames"]["dio_in_i"]["bits"][12:13],
                      scan_rst=top["netnames"]["scan_rst_ni"]["bits"])
        outputs.update(spi_n=bits("rst_spi_n"), fifo_n=bits("rst_rxfifo_n"), sram_n=bits("sram_rst_n"),
                       valid=bits("s2p_data_valid"))
        bank("u_s2p.cnt", "rst_spi_n", "clk_spi_in_buf", held=True)
        for field in ("control_mode", "txf_ptr_wptr"):
            bank("u_reg.u_" + field + ".q", "rst_ni", "clk_i")
        require(len(inputs["q"]) == 18, "Unexpected mode or software pointer width")
        for field in ("fifo_wptr_q", "fifo_wptr_gray_q", "fifo_rptr_q", "fifo_rptr_gray_q",
                      "sync_wptr.u_sync_1.q_o", "sync_wptr.u_sync_2.q_o"):
            clk = "clk_spi_in_buf" if field.startswith("fifo_wptr") else "sram_clk"
            bank("u_fwmode.u_rx_fifo." + field, "rst_rxfifo_n", clk)
        for field in ("rxf_ctrl.st", "rxf_ctrl.sram_req", "rxf_ctrl.sram_write",
                      "txf_ctrl.st", "txf_ctrl.sram_req", "txf_ctrl.wptr_q", "txf_ctrl.rptr"):
            bank("u_fwmode.u_" + field, "sram_rst_n", "sram_clk")
    else:
        inputs["pkt_end"] = bits(PE + "u_usb_fs_rx.pkt_end_o")
        for name in ["usbdev_impl.std_write_q", "usbdev_impl.pkt_start_rd",
                     PE + "u_usb_fs_nb_in_pe.in_xfr_state", PE + "u_usb_fs_nb_in_pe.in_ep_data_get_o",
                     PE + "u_usb_fs_nb_in_pe.in_ep_newpkt_o", PE + "u_usb_fs_nb_out_pe.out_xfr_state",
                     PE + "u_usb_fs_nb_out_pe.out_ep_data_put_o"]:
            bank(name, "rst_usb_48mhz_ni", "clk_usb_48mhz_i")

    mem = scope + RAM + "mem"
    width = top["memories"][mem]["width"]
    require(width == (36 if spi else 32), "Unexpected memory width")
    for port in ("a", "b"):
        for pin in ("req", "write", "addr"):
            outputs[port + "_" + pin] = bits(RAM + port + "_" + pin + "_i")
        q = bits(RAM + port + "_rdata_o")
        _, ff, _ = drivers[q[0]]
        clk = "clk_i" if port == "a" else "sram_clk" if spi else "clk_usb_48mhz_i"
        require(ff["type"] == "$dff" and ff["connections"]["Q"] == q
                and alias(ff["connections"]["CLK"], clk) and int(ff["parameters"]["CLK_POLARITY"], 2),
                "Unexpected RAM read clock")
        inputs[port + "_q"] = q
        outputs[port + "_d"] = ff["connections"]["D"]
        outputs[port + "_en"] = []
    for c in top["cells"].values():
        if c["parameters"].get("MEMID") != "\\" + mem:
            continue
        p = c["connections"]
        port, = [k for k in ("a", "b") if p["ADDR"] == outputs[k + "_addr"]]
        if c["type"] == "$memrd_v2":
            require(port + "_data" not in inputs and p["EN"] == ["1"], "Unexpected memory reader")
            inputs[port + "_data"] = p["DATA"]
        else:
            require(c["type"] == "$memwr_v2" and int(c["parameters"]["CLK_POLARITY"], 2) == 1
                    and alias(p["CLK"], RAM + "clk_" + port + "_i"),
                    "Unexpected write port")
            outputs[port + "_en"].extend(p["EN"])
    for port in ("a", "b"):
        require(len(outputs[port + "_en"]) == width * (4 if spi else 1), "Missing write mask")
    cut = [b for word in inputs.values() for b in word]
    require(len(set(cut)) == len(cut) and all(isinstance(b, int) for b in cut), "Overlapping inputs")
    # Other memory outputs are arbitrary, including FIFO data used to form an address.
    env = {bit for p in top["ports"].values() if p["direction"] == "input" for bit in p["bits"]}
    env.update(b for c in top["cells"].values() if c["type"].startswith("$memrd")
               for b in c["connections"]["DATA"])
    env.difference_update(cut)
    cells, extra = cone(drivers, set(cut) | env, [b for word in outputs.values() for b in word], None)
    used = {b for c in cells.values() for group in c["connections"].values() for b in group}
    inputs["free"] = sorted(extra | (used & env))
    return module(cells, inputs, outputs)


def prove(out, ip, dut):
    out.mkdir(exist_ok=True)
    (out / "dut.json").write_text(json.dumps({"modules": {"dut": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    params = {"N": "q", "F": "free", "W": "a_d", "E": "a_en", "A": "a_addr"}
    flags = " ".join(f"-D {k}={len(dut['ports'][v]['bits'])}" for k, v in params.items())
    spi = ip == "spi_device"
    if spi:
        flags += " -D SPI"
    commands = [
        "read_json dut.json",
        f"read_verilog -sv {flags} miter.sv",
        "hierarchy -check -top miter", "flatten", "check -assert", "setundef -anyseq", "opt -full",
        ("sat -set-def-inputs -set-def a_req -set-def b_req -set-def a_write -set-def b_write "
         "-verify -prove read_ok 1 -prove write_ok 1"),
    ]
    mode = "sat -set-def-inputs -set reg_we 0 -set rst 1"
    if spi:
        commands.extend([
            "sat -set-def-inputs -set scan 5 -set rst 0 -verify -prove fifo_n 0 -prove sram_n 0",
            "sat -set-def-inputs -set scan 5 -set csb 1 -verify -prove spi_n 0",
        ])
        mode += " -set scan 5 -set csb 1 -set cnt 7 -set q[17:0] 0"
    else:
        mode += " -set pkt_end 0"
    idle = mode + " -set q 0"
    checks = "-prove valid 0 -prove sram_n 1" if spi else ""
    commands.append(f"{idle} -verify -prove d 0 -prove b_req 0 -prove b_write 0 -prove b_en 0 -prove b_hold 1 {checks}")
    show = "-show-inputs -show-outputs -dump_json"
    # Witnesses use a live firmware FIFO and a released SRAM reset.
    live = " -set fifo_n 1 -set sram_n 1" if spi else ""
    for wr in (0, 1):
        a = live + f" -set a_req 1 -set a_write {1-wr}"
        commands.append(f"{idle}{a} {show} a_{1-wr}.json")
        name = "write_b" if wr else "read_b"
        commands.append(f"{mode}{a} -set b_req 1 -set b_write {wr} -set same 1 -set b_hold {wr} {show} {name}.json")
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == (4 if spi else 2)
            and log.count("SAT solving finished - model found:") == 4, "Missing proof or witness")


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    (out / "results.csv").unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for root in (HERE, usb_idle.HERE):
        for line in (root / "sources.sha256").read_text().splitlines():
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
        top = json.loads(net.read_bytes())["modules"][TOP]

    # Discharge the packet-end premise through the actual I/O synchronizers.
    (out / "ingress").mkdir(exist_ok=True)
    usb_idle.prove(out / "ingress", usb_idle.extract(top))
    drivers = index(top)
    rows = []
    for ip in ("spi_device", "usbdev"):
        prove(out / ip, ip, extract(top, drivers, ip))
        prefix = f"{TOP}.u_{ip}." + RAM
        for write, read in (("b", "a"), ("a", "b")):
            rows.append((prefix + f"mem[{write}_addr_i]", prefix + read + "_rdata_o",
                         "b_write_disabled" if write == "b" else "b_read_disabled", "same_address"))
    with (out / "results.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("source", "dest", "idle_since_reset", "free_start"))
        writer.writerows(rows)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted flattened Yosys JSON from the same checkout")
    args = cli.parse_args()
    run(args.output, args.net)
