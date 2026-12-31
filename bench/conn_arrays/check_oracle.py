"""Check fixed labels using a four-state simulation, independently of svlens."""

import argparse
import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def simulate(tb, *rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "tb.sv").write_text(tb)
        subprocess.run(
            ["iverilog", "-g2012", "-s", "tb", "-o", "sim", *rtl, "tb.sv"], cwd=tmp, check=True, timeout=30
        )
        return subprocess.check_output(["vvp", "sim"], cwd=tmp, text=True, timeout=30).splitlines()


def words(name, case):
    left, right = case["order"]
    return f"{{dut.{name}[{left}], dut.{name}[{right}]}}"


def check_bits(name, case, span, samples, marker):
    assert all(len(word) == 8 for word in samples)
    if span is not None:
        low, high = span
        assert 0 <= low <= high < 8 and low // 4 == high // 4
        index = case["order"][1 - low // 4]
        assert case.get("element") == f"{name}[{index}]", name
    else:
        assert "element" not in case, name
    for bit in range(8):
        values = [word[7 - bit] for word in samples]
        affected = span is not None and span[0] <= bit <= span[1]
        if affected and marker == "z":
            assert set(values) == {"z"}, (name, bit)
        elif affected:
            assert set(values) == {"0", "1", "x"} and values.count("x") == 256, (name, bit)
        else:
            assert set(values) == {"0", "1"}, (name, bit)


def arrays(labels):
    drivers, pins = labels["drivers"], labels["inputs"]
    sources = sorted({s for p in pins.values() for s in p["sources"]})
    assert len(drivers) == len(pins) == 8 and len(sources) == 12
    probes = {k: words(k, v) for k, v in {**drivers, **pins}.items()}
    probes.update({s: "dut." + s for s in sources})
    probes.update({p + ".flat": "dut." + p.split(".")[0] + ".q" for p in pins})
    fmt = " ".join(["%b"] * len(probes))
    tb = f"""
module tb;
    logic [3:0] a,b;
    logic sel;
    {labels["top"]} dut(.clk(1'b0), .a(a), .b(b), .sel(sel));
    initial for (int k = 0; k < 512; ++k) begin
        {{sel,a,b}} = k;
        #1;
        $display("{fmt}", {", ".join(probes.values())});
    end
endmodule
"""
    rows = simulate(tb, ROOT / "arrays.sv")
    assert len(rows) == 512
    signals = dict(zip(probes, zip(*(line.split() for line in rows), strict=True), strict=True))
    for net, case in drivers.items():
        check_bits(net, case, case["overlap"], signals[net], "x")
    # Each producer has a distinct four-bit waveform. Compare both words
    # against all producers to verify absent paths as well as present ones.
    assert len({signals[s] for s in sources}) == len(sources)
    for pin, case in pins.items():
        samples = signals[pin]
        assert samples == signals[pin + ".flat"], pin
        check_bits(pin, case, case["gaps"], samples, "z")
        actual = {}
        for low in (0, 4):
            lane = tuple(word[4 - low : 8 - low] for word in samples)
            for src in sources:
                if signals[src] == lane:
                    assert src not in actual
                    actual[src] = [low, low + 3]
        assert actual == case["sources"], (pin, actual)
    print(f"Verified {len(drivers)} wires, {len(pins)} receivers and {len(sources)} sources over 512 inputs")


def timer(case, rtl):
    ((source, span),) = case["sources"].items()
    assert span == [64, 127] and case["gaps"] == [0, 1]
    assert case["element"] == case["input"] + "[1]"
    probe = words(case["input"], case)
    tb = f"""
module tb;
    logic [63:0] a, b, n;
    wire [1:0] raw, repaired;
    wire [63:0] m0, m1;
    wire t0, t1;
    {case["top"]} dut(a,b,n,1'b0,1'b1,raw,t0,m0);
    {case["top"]} #(.Repair(1)) fixed(a,b,n,1'b0,1'b1,repaired,t1,m1);
    initial begin
        for (int k = 0; k < 4096 + 128; ++k) begin
            if (k < 4096) begin
                a = k[11:8]; b = k[7:4]; n = k[3:0];
            end else begin
                {{a,b}} = 128'b1 << (k - 4096); n = 0;
            end
            #1;
            if (dut.{source} !== a || {probe} !== {{a,b[63:2],2'bzz}} ||
                {probe.replace("dut.", "fixed.")} !== {{a,b}} ||
                raw !== {{1'bx,n>=a}} || repaired !== {{n>=b,n>=a}})
                $fatal(1,"Unexpected timer result for %h", k);
        end
        $display("ok");
    end
endmodule
"""
    rows = simulate(tb, ROOT / "timer_probe.sv", rtl.resolve())
    assert rows == ["ok"]
    print("Verified timer input and interrupt repair over 4096 comparisons and 128 one-hot vectors")


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Run without -O to enable oracle assertions")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("timer_core", nargs="?", type=Path, help="Optional OpenTitan timer_core.sv")
    args = parser.parse_args()
    data = json.loads((ROOT / "labels.json").read_text())
    arrays(data)
    if args.timer_core:
        timer(data["timer"], args.timer_core)
