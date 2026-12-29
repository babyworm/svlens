"""Recreate the Earlgrey array-path labels from local RTL and Yosys with Slang."""

import argparse
import csv
import hashlib
import io
import json
import re
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def sources(checkout):
    files = {}
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, path = line.split()
        data = (checkout / path).read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Unexpected source revision for {path}")
        files[Path(path).stem] = data.decode()
    return files


def circuit(files):
    # Pinned line ranges cover declarations, generated socket wiring and
    # request ID shifts. Neither FIFO state nor bus arbitration is in the cut.
    def lines(name, first, last):
        return "\n".join(files[name].splitlines()[first - 1 : last])

    bindings = {
        "tlul_socket_1n": ("begin:gen_dfifo", ".tl_d_o(tl_d_o[i])", ".tl_d_i(tl_d_i[i])"),
        "tlul_socket_m1": ("begin:gen_host_fifo", ".tl_h_i(hreq_fifo_i)", ".tl_h_o(tl_h_o[i])"),
        "usbdev_reg_top": (".tl_d_o(tl_socket_h2d)", ".tl_i(tl_reg_h2d)", ".wdata_o(reg_wdata)"),
    }
    for name, names in bindings.items():
        source = re.sub(r"\s+", "", files[name])
        assert all(binding in source for binding in names), name

    package = files["top_pkg"] + "\n" + lines("tlul_pkg", 1, 115) + "\nendpackage\n"
    pins = ["input tlul_pkg::tl_h2d_t tl_socket_h2d [2]"]
    body = [lines("xbar_main", 335, 456)]
    sockets = re.findall(r"tl_h2d_t tl_(s1n_\d+_ds|sm1_\d+_us)_h2d \[(\d+)\];", files["xbar_main"])
    assert len(sockets) == 22
    for key, size in sockets:
        fanout = key.startswith("s1n")
        inst, _ = key.rsplit("_", 1)
        prefix, rest = files["xbar_main"].split(f") u_{inst} (")
        parameter = "N" if fanout else "M"
        assert re.search(rf"\.{parameter}\s*\({size}\)\s*$", prefix)
        for bus in ("h2d", "d2h"):
            assert f"tl_{key}_{bus}" in rest.split(");", 1)[0]
            direction = "input" if (bus == "h2d") == fanout else "output"
            pins.append(f"{direction} tlul_pkg::tl_{bus}_t tl_{key}_{bus} [{size}]")
        if not fanout:
            pins.append(f"output tlul_pkg::tl_h2d_t host_{key} [{size}]")
            host = lines("tlul_socket_m1", 89, 99) + "\n" + lines("tlul_socket_m1", 108, 119)
            body.extend(
                [
                    f"if (1) begin : scope_{key}",
                    f"localparam int M = {size};",
                    lines("tlul_socket_m1", 72, 73),
                    host.replace("tl_h_i", f"tl_{key}_h2d"),
                    f"assign host_{key}[i] = hreq_fifo_i;",
                    "end",
                    "end",
                ]
            )

    # Keep the USB register socket selection, adapter data and field slices.
    body.extend(
        [
            "tlul_pkg::tl_h2d_t tl_reg_h2d;",
            lines("usbdev_reg_top", 89, 89),
            "wire [31:0] reg_wdata;",
            lines("tlul_adapter_reg", 61, 61).replace("wdata_o", "reg_wdata").replace("tl_i", "tl_reg_h2d"),
        ]
    )
    fields = re.findall(
        r"assign (configin_\d+_(?:buffer|size|pend|rdy)_\d+)_wd = (reg_wdata\[[\d:]+\]);",
        files["usbdev_reg_top"],
    )
    assert len(fields) == 48
    for field, expr in fields:
        assert re.search(r"\) u_" + field + r" \([^;]*\.wd\s*\(" + field + r"_wd\)", files["usbdev_reg_top"])
        limits = list(map(int, re.findall(r"\d+", expr)))
        pins.append(f"output wire [{limits[0] - limits[-1]}:0] {field}")
        body.append(f"assign {field} = {expr};")
    rtl = package + "module audit(\n" + ",\n".join(pins) + "\n);\n" + "\n".join(body) + "\nendmodule\n"
    return rtl, sockets, fields


def synthesize(yosys, rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "cut.sv").write_text(rtl)
        script = "read_slang --top audit cut.sv; flatten; proc; write_json cut.json"
        subprocess.run([yosys, "-q", "-m", "slang", "-p", script], cwd=tmp, check=True, timeout=60)
        module = json.loads(Path(tmp, "cut.json").read_text())["modules"]["audit"]
    # Resolve individual Yosys wire IDs. Unexpected logic invalidates the cut.
    aliases = {}
    for cell in module["cells"].values():
        assert cell["type"] == "$buf", cell["type"]
        ins = cell["connections"]
        for dst, src in zip(ins["Y"], ins["A"], strict=True):
            assert dst not in aliases
            aliases[dst] = src

    def root(bit):
        seen = set()
        while bit in aliases:
            assert bit not in seen
            seen.add(bit)
            bit = aliases[bit]
        return bit

    return {name: [root(bit) for bit in port["bits"]] for name, port in module["ports"].items()}


def segments(ports, sockets, fields):
    # gen_dfifo[i] and gen_host_fifo[i] connect element i of a [N] port.
    # For a declared [0:N-1] array, the last element is least significant.
    head = "top_earlgrey.u_xbar_main.u_"
    usb = "top_earlgrey.u_usbdev.u_reg.u_"
    h2d, d2h = {}, {}
    for key, count in sockets:
        inst = head + key.rsplit("_", 1)[0]
        fanout = key.startswith("s1n")
        wire = ports[f"tl_{key}_" + ("h2d" if fanout else "d2h")]
        width = 107 if fanout else 66
        assert len(wire) == int(count) * width
        for pos, bit in enumerate(wire):
            i = int(count) - 1 - pos // width
            if fanout:
                h2d[bit] = (f"{inst}.gen_dfifo[{i}].fifo_d.tl_d_o", pos % width)
            else:
                d2h[bit] = (
                    f"{inst}.gen_host_fifo[{i}].u_hostfifo.tl_h_o",
                    pos % width,
                    f"{inst}.tl_h_o",
                    pos,
                    len(wire),
                )

    for key, count in sockets:
        inst = head + key.rsplit("_", 1)[0]
        if key.startswith("s1n"):
            for pos, bit in enumerate(ports[f"tl_{key}_d2h"]):
                i = int(count) - 1 - pos // 66
                dest = f"{inst}.gen_dfifo[{i}].fifo_d.tl_d_i"
                host, low, sock, offset, total = d2h[bit]
                yield "response_host", host, dest, 66, 66, low, pos % 66
                yield "response_socket", sock, dest, total, 66, offset, pos % 66
        else:
            wire = ports[f"tl_{key}_h2d"]
            for pos, bit in enumerate(wire):
                src, low = h2d[bit]
                yield "request_socket", src, f"{inst}.tl_h_i", 107, len(wire), low, pos
            for pos, bit in enumerate(ports[f"host_{key}"]):
                if bit in ("0", "1"):
                    continue  # The host index occupies the low request ID bits.
                src, low = h2d[bit]
                i = int(count) - 1 - pos // 107
                dest = f"{inst}.gen_host_fifo[{i}].u_hostfifo.tl_h_i"
                yield "request_host", src, dest, 107, 107, low, pos % 107

    for field, _ in fields:
        data = ports[field]
        for pos, bit in enumerate(data):
            offset = ports["tl_socket_h2d"].index(bit)
            slot, low = divmod(offset, 107)
            dest = usb + field + ".wd"
            yield "usb", usb + "socket.tl_d_o", dest, 214, len(data), offset, pos
            yield "usb", f"{usb}socket.gen_dfifo[{1 - slot}].fifo_d.tl_d_o", dest, 107, len(data), low, pos


def inventory(files, yosys):
    rtl, sockets, fields = circuit(files)
    bits = sorted(segments(synthesize(yosys, rtl), sockets, fields))
    rows = []
    for *key, src, dst in bits:
        if rows and rows[-1][:5] == key and [src, dst] == [p + rows[-1][-1] for p in rows[-1][5:7]]:
            rows[-1][-1] += 1
        else:
            rows.append([*key, src, dst, 1])
    assert len(bits) == 14472 and len(rows) == 342 and len({tuple(r[1:3]) for r in rows}) == 260
    output = io.StringIO()
    writer = csv.writer(output, lineterminator="\n")
    writer.writerow(
        ["family", "source", "dest", "source_width", "dest_width", "source_low", "dest_low", "width"]
    )
    writer.writerows(rows)
    return output.getvalue()


def test_mutations(files, yosys, expected):
    # Change the selected lanes in memory. A real change must alter labels
    # even though the port and assignment counts stay identical.
    xbar = files["xbar_main"]
    switched, hits = re.subn(
        r"= tl_s1n_22_ds_h2d\[([01])\];", lambda match: f"= tl_s1n_22_ds_h2d[{1 - int(match[1])}];", xbar
    )
    assert hits == 2
    window = files["usbdev_reg_top"].replace("tl_reg_h2d = tl_socket_h2d[1]", "tl_reg_h2d = tl_socket_h2d[0]")
    for name, changed, count in (("xbar_main", switched, 8), ("usbdev_reg_top", window, 96)):
        got = inventory({**files, name: changed}, yosys)
        assert len(set(expected.splitlines()) - set(got.splitlines())) == count, name


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Enable assertions by running without -O")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, help="Root of the pinned OpenTitan checkout")
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--output", type=Path, help="Write regenerated CSV here instead of comparing")
    args = parser.parse_args()
    files = sources(args.checkout)
    result = inventory(files, args.yosys)
    test_mutations(files, args.yosys, result)
    if args.output:
        args.output.write_text(result)
    elif result != (HERE / "expected.csv").read_text():
        raise SystemExit("Generated RTL paths differ from expected.csv")
    print("Verified 260 pairs, 14,472 bit correspondences and two RTL mutations")
