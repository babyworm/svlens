"""Check which RAM writer can reach a capture using the physical address pins."""

from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

if __package__:
    from .check_port_writes import samples
    from .check_ram_reads import netlist, pins, wires
else:
    from check_port_writes import samples
    from check_ram_reads import netlist, pins, wires


def cases():
    for depth, bit in ((512, 0), (1024, 0), (1024, 4), (65536, 15)):
        msb = depth.bit_length() - 2

        def masked(name, value, msb=msb, bit=bit):
            upper = f"{name}[{msb}:{bit + 1}], " if bit < msb else ""
            lower = f", {name}[{bit - 1}:0]" if bit else ""
            return f"{{{upper}1'b{value}{lower}}}"

        for descending, dynamic, alias, high in product((False, True), repeat=4):
            shape = f"{depth - 1}:0" if descending else f"0:{depth - 1}"
            address = masked("idx", int(high))
            wire = f"wire [{msb}:0] address = {address};" if alias else ""
            write = masked("wa", 1) if dynamic else str(1 << bit)
            rtl = f"""module top(input logic a,b,d,e, input logic [{msb}:0] idx,wa,wb, output logic q);
    logic [3:0] mem [{shape}];
    {wire}
    always @(posedge a) mem[{write}] <= {{d,3'b000}};
    always @(posedge b) mem[{masked("wb", 0)}] <= {{e,3'b000}};
    always_ff @(posedge b) q <= mem[{"address" if alias else address}][3];
endmodule
"""
            yield depth, bit, descending, dynamic, alias, high, rtl


def verify(folder, depth, bit, dynamic, high, rtl):
    m = netlist(rtl)
    n = wires(m)
    rd, = pins(m, "$memrd_v2")
    ff, = pins(m, "$dff")
    assert m["memories"]["mem"]["size"] == depth
    assert ff["D"] == rd["DATA"][3:] and ff["Q"] == n["q"] and ff["CLK"] == n["b"]

    def address(name, value):
        result = n[name].copy()
        result[bit] = str(int(value))
        return result

    assert rd["ADDR"] == address("idx", high)
    ports = pins(m, "$memwr_v2")
    assert len(ports) == 2
    for clk, data, value in (("a", "d", 1), ("b", "e", 0)):
        wr, = [p for p in ports if p["CLK"] == n[clk]]
        assert wr["DATA"] == ["0"] * 3 + n[data] and wr["EN"] == ["1"] * 4
        if clk == "a" and not dynamic:
            assert int("".join(reversed(wr["ADDR"])), 2) == 1 << bit
        else:
            assert wr["ADDR"] == address("w" + clk, value)

    # Set the other address bits to zero so the fixed writer also has a witness.
    bench = f"""module tb;
    logic a = 0, b = 0, d, e;
    wire q;
    wire [{depth.bit_length() - 2}:0] z = '0;
    top dut(a,b,d,e,z,z,z,q);
    initial begin
        for (int i=0; i<4; i++) begin
            {{d,e}} = i[1:0];
            #1 a=1; #1 a=0;
            repeat (2) begin #1 b=1; #1 b=0; end
            $display("%b", q);
        end
    end
endmodule
"""
    assert samples(folder, rtl, bench) == [i >> int(high) & 1 for i in range(4)]


def column_cases():
    # A writes even-low and odd-high. B writes the other two groups.
    for descending, alias, fixed, odd, high in product((False, True), repeat=5):
        shape = "1023:0" if descending else "0:1023"
        addr = str(int(odd)) if fixed else f"{{idx[9:1],1'b{int(odd)}}}"
        word = f"mem[{addr}]"
        wire = f"wire [3:0] word = {word};" if alias else ""
        rtl = f"""module top(input logic a,b, input logic [3:0] d, input logic [9:0] idx,wa,wb, output logic q);
    logic [3:0] mem [{shape}];
    always @(posedge a) begin
        mem[{{wa[9:1],1'b0}}][1:0] <= {{d[0],1'b0}};
        mem[{{wa[9:1],1'b1}}][3:2] <= {{d[3],1'b0}};
    end
    always @(posedge b) begin
        mem[{{wb[9:1],1'b0}}][3:2] <= {{d[1],1'b0}};
        mem[{{wb[9:1],1'b1}}][1:0] <= {{d[2],1'b0}};
    end
    {wire}
    always @(posedge b) q <= {"word" if alias else word}[{3 if high else 1}];
endmodule
"""
        yield descending, alias, fixed, odd, high, rtl


def verify_columns(folder, fixed, odd, high, rtl):
    m = netlist(rtl)
    n = wires(m)
    rd, = pins(m, "$memrd_v2")
    ff, = pins(m, "$dff")
    if fixed:
        assert int("".join(reversed(rd["ADDR"])), 2) == int(odd)
    else:
        assert rd["ADDR"] == [str(int(odd)), *n["idx"][1:]]
    assert ff["D"] == [rd["DATA"][3 if high else 1]] and ff["Q"] == n["q"] and ff["CLK"] == n["b"]
    ports = pins(m, "$memwr_v2")
    assert len(ports) == 4
    for i in range(4):
        clk = "a" if i in (0, 3) else "b"
        addr = [str(i // 2), *n["w" + clk][1:]]
        wr, = [p for p in ports if p["CLK"] == n[clk] and p["ADDR"] == addr]
        col = 2 * (i % 2)
        assert wr["EN"] == ["1" if col <= j < col + 2 else "0" for j in range(4)]
        assert wr["DATA"][col:col + 2] == ["0", n["d"][i]]

    bench = """module tb;
    logic a = 0, b = 0;
    logic [3:0] d;
    wire q;
    top dut(a,b,d,10'd0,10'd0,10'd0,q);
    initial begin
        for (int i=0; i<16; i++) begin
            d = i[3:0];
            #1 a=1; #1 a=0;
            repeat (2) begin #1 b=1; #1 b=0; end
            $display("%b", q);
        end
    end
endmodule
"""
    assert samples(folder, rtl, bench) == [i >> (2 * int(odd) + int(high)) & 1 for i in range(16)]


def paired_cases(aliases=None):
    # The third port in each block makes the classifier group its targets
    # under one FF. Its row class is disjoint from both partial writes.
    for style in ("fixed", "mixed", "masked"):
        for descending, grouped, fixed, reverse in product((False, True), repeat=4):
            shape = "2047:0" if descending else "0:2047"

            if aliases and style == "fixed" and not grouped:
                continue  # All writes use literal indices in this fixture.
            wires = []

            def address(bus, row, fixed=fixed, style=style, wires=wires):
                if bus == "idx":
                    return str(row) if fixed else f"{{{bus}[10:2], 2'd{row}}}"
                if row < 2 and (style == "fixed" or (style == "mixed" and not row)):
                    return str(row)
                index = f"{{{bus}[10:2], 2'd{row}}}"
                if not aliases:
                    return index
                name = f"addr{len(wires)}"
                if aliases == "slice":
                    wires.append(f"wire [11:0] {name}_wide = {{{index}, 1'b0}};")
                    index = f"{name}_wide[11:1]"
                elif aliases != "wire":
                    raise ValueError(aliases)
                wires.append(f"wire [10:0] {name} = {index};")
                return name

            clocks = "abbaab" if grouped else "abba"
            captures = []
            writes = {"a": [], "b": []}
            for i, clk in enumerate(clocks):
                row = i // 2 if i < 4 else i - 2
                bit = 1 + 2 * (i % 2)
                field = f"[{bit}:{bit - 1}]" if i < 4 else ""
                data = f"{{d[{i}], 1'b0}}" if field else f"{{4{{d[{i}]}}}}"
                writes[clk].append(f"mem[{address('w' + clk, row)}]{field} <= {data};")
                captures.append(f"always @(posedge b) q{i} <= mem[{address('idx', row)}][{bit}];")
            outputs = ", ".join(f"q{i}" for i in range(len(clocks)))
            if reverse:
                captures.reverse()
            rtl = f"""module top(input logic a,b, input logic [5:0] d,
           input logic [10:0] wa,wb,idx, output logic {outputs});
    logic [3:0] mem [{shape}];
    {' '.join(wires)}
    always @(posedge a) begin {' '.join(writes['a'])} end
    always @(posedge b) begin {' '.join(writes['b'])} end
    {' '.join(captures)}
endmodule
"""
            yield style, descending, grouped, fixed, reverse, clocks, rtl


def verify_pairs(folder, clocks, rtl):
    m = netlist(rtl)
    n = wires(m)
    rd, wr, ffs = (pins(m, kind) for kind in ("$memrd_v2", "$memwr_v2", "$dff"))
    assert len(wr) == len(ffs) == len(clocks)

    # The three address buses are independent. Every variable bit on a
    # port is distinct, so matching the fixed address bits proves overlap.
    def addr(port, name):
        bits = port["ADDR"][:11]
        assert len(bits) == 11
        for j, bit in enumerate(bits):
            assert bit in ("0", "1", n[name][j])
        return bits

    assert len(set(n["wa"] + n["wb"] + n["idx"])) == 33
    for i, clk in enumerate(clocks):
        ff, = [f for f in ffs if f["Q"] == n[f"q{i}"]]
        assert ff["CLK"] == n["b"]
        read, = [r for r in rd if ff["D"][0] in r["DATA"]]
        bit = read["DATA"].index(ff["D"][0])
        sources = []
        for w in wr:
            c, = [name for name in ("a", "b") if w["CLK"] == n[name]]
            assert w["EN"][bit] in ("0", "1")
            same = all(x == y or type(x) is int or type(y) is int
                       for x, y in zip(addr(w, "w" + c), addr(read, "idx"), strict=True))
            if same and w["EN"][bit] == "1":
                sources.append((c, w["DATA"][bit]))
        assert sources == [(clk, n["d"][i])]

    count = len(clocks)
    outputs = ",".join(f"q[{i}]" for i in range(count))
    bench = f"""module tb;
    logic a = 0, b = 0;
    logic [5:0] d;
    wire [{count - 1}:0] q;
    top dut(a,b,d,11'd0,11'd0,11'd0,{outputs});
    initial begin
        for (int i=0; i<{1 << count}; i++) begin
            d = i[5:0];
            #1 a=1; #1 a=0;
            repeat (2) begin #1 b=1; #1 b=0; end
            $display("%b", q);
        end
    end
endmodule
"""
    assert samples(folder, rtl, bench) == list(range(1 << count))


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        count = 0
        for size, position, _, variable, _, one, text in cases():
            verify(Path(tmp), size, position, variable, one, text)
            count += 1
        print(f"Checked {count} disjoint writer designs with Yosys and {count * 4} Icarus samples")

        count = 0
        for _, _, known, parity, upper, text in column_cases():
            verify_columns(Path(tmp), known, parity, upper, text)
            count += 1
        print(f"Checked {count} split-column designs with Yosys and {count * 16} Icarus samples")

        for aliases in (None, "wire", "slice"):
            count = total = 0
            for *_, clocks, text in paired_cases(aliases):
                verify_pairs(Path(tmp), clocks, text)
                total += 1 << len(clocks)
                count += 1
            print(f"Checked {count} paired writers ({aliases or 'direct'}) with Yosys and {total} Icarus samples")
