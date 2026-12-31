"""Compare fixed-array paths, absent sources and gaps against independent labels."""

import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
HERE = Path(__file__).resolve().parents[1] / "bench/conn_arrays"
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "cdc_structural/routes"))
from check_bits.check_bits import cases as check_bit_cases
from columns.check_columns import cases as column_cases
from decode.check_decode import cases as decode_cases
from gaps.check_gaps import DESTS as GAP_DESTS
from gaps.check_gaps import cases as gap_cases
from index_masks.check_ports import cases as indexed_ports
from instances.check_instances import cases as instance_arrays
from instances.check_rectangular import cases as rectangular_arrays
from loops.check_loops import designs as copy_loops
from patterns.check_patterns import DESTS
from patterns.check_patterns import cases as pattern_cases
from repeated.check_repeated import cases as repeated_cases
from signed_ports.check_sign import cases as signed_cases


def span(bits):
    return bits["low"], bits["high"]


class ArrayPorts(unittest.TestCase):
    def analyze(self, rtl, top, *options, sources=(), combined=False):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "test.sv").write_text(rtl)
            cmd = [BIN, "all" if combined else "conn", "test.sv", *sources, "--top", top, "-o", "out"]
            if combined:
                (root / "clocks.sgdc").write_text(f"current_design {top}\nclock -name {top}.clk -period 8 -domain A\n")
                cmd += ["--cdc-sgdc", "clocks.sgdc", "--cdc-format", "json", "--conn-format", "json"]
            else:
                cmd += ["--format", "json", "--fail-on", "error"]
            run = subprocess.run([*cmd, *options], cwd=root, check=False, capture_output=True, text=True, timeout=30)
            self.assertIn(run.returncode, range(255), run.stderr)
            report = root / ("out/conn" if combined else "out") / "connect_report.json"
            doc = json.loads(report.read_text())
            if not combined:
                self.assertEqual(run.returncode, min(254, doc["summary"]["errors"]))
            return doc, run.stdout + run.stderr

    def test_module_instance_array_wrapper_keeps_its_two_subpaths_separate(self):
        rtl = (HERE / "instances/through.sv").read_text()
        for low in (0, 1):
            source = f"top.s[{5 - low}].q"
            sink = f"top.v[{low}].d"
            middle = f"top.wrap.u[{2 - low}]"
            for opts in ((), ("--depth", "1")):
                for start in (source, sink):
                    with self.subTest(start=start, opts=opts):
                        doc, trace = self.analyze(rtl, "top", "--trace", start, *opts)
                        self.assertEqual(doc["issues"], [])
                        self.assertIn(source, trace)
                        self.assertIn(sink, trace)
                        self.assertIn(middle + ".d", trace)
                        self.assertIn(middle + ".q", trace)
                        self.assertNotIn(f"top.s[{4 + low}].q", trace)
                        self.assertNotIn(f"top.v[{1 - low}].d", trace)
                        self.assertNotIn(f"top.wrap.u[{1 + low}]", trace)

    def test_module_instance_rectangles_use_the_inner_stride(self):
        for name, rtl, width, pairs in rectangular_arrays():
            with self.subTest(name=name):
                doc, _ = self.analyze(rtl, "top")
                suffix = "[1:0]" if width == 2 else ""
                self.assertCountEqual([(e["source"], e["dest"], e["kind"]) for e in doc["connections"]],
                                      [(f"top.{s}.q{suffix}", f"top.{t}.d{suffix}", "direct")
                                       for s, t in pairs])
                self.assertEqual(doc["issues"], [])
                self.assertEqual(doc["summary"]["bit_flow_gap_count"], 0)

    def test_module_instance_arrays_share_the_same_trace_in_both_directions(self):
        for layout, mode, rtl, width, _, edges in instance_arrays():
            for reverse in (False, True):
                pairs = {(d, s) if reverse else (s, d) for s, d in edges}
                for port in sorted({s for s, _ in pairs}):
                    with self.subTest(layout=layout, mode=mode, port=port):
                        _, trace = self.analyze(rtl, "top", "--trace", f"top.{port}")
                        arrow = " <- " if reverse else " -> "
                        rows = [line.strip() for line in trace.splitlines() if line.strip().startswith(
                            f"top.{port} [{width}b]{arrow}")]
                        self.assertCountEqual(rows, [f"top.{s} [{width}b]{arrow}top.{t} [{width}b]"
                                                     for s, t in pairs if s == port])

    def test_module_instance_arrays_match_explicit_word_bindings(self):
        for layout, mode, rtl, width, sinks, edges in instance_arrays():
            with self.subTest(layout=layout, mode=mode):
                doc, _ = self.analyze(rtl, "top")
                word = f"[{width-1}:0]"
                self.assertCountEqual([(row["source"], row["dest"], row["kind"])
                                       for row in doc["connections"]],
                                      [(f"top.{s}{word}", f"top.{t}{word}", "direct") for s, t in edges])
                self.assertEqual(doc["summary"]["bit_flow_gap_count"], 0)
                high = [{"low": 8 - width, "high": 7}]
                if mode == "gap":
                    issue, = doc["issues"]
                    self.assertEqual((issue["type"], issue["port"]), ("UNDRIVEN_INPUT", f"top.{sinks[-1]}"))
                    self.assertEqual(issue["undriven_bits"], [{"low": 0, "high": width - 1}])
                    self.assertEqual(issue["undriven_origins"], [{"signal": "top.bus", "bits": high}])
                elif mode == "overlap":
                    issue, = doc["issues"]
                    self.assertEqual((issue["type"], issue["port"]), ("MULTIPLE_DRIVERS", "top.bus"))
                    self.assertEqual(issue["driver_overlap"], high)
                    self.assertCountEqual([site["port"] for site in issue["driver_sites"]],
                                          [f"top.{s}" for s, d in edges if d == sinks[-1]])
                else:
                    self.assertEqual(doc["issues"], [])

    def test_trace_distinguishes_an_address_from_the_selected_data(self):
        for name, split, form, design, _, _ in indexed_ports():
            if name != "and_even" or form != "bridge":
                continue
            selector = "top.a1.q" if split else "top.a.q"
            expected = selector if split else selector + "[1:1]"
            for target in ("top.capture.d", selector):
                with self.subTest(split=split, target=target):
                    _, trace = self.analyze(design, "top", "--trace", target)
                    active = [line.strip() for line in trace.splitlines() if "[control]" in line]
                    for dest in ("top.via.i", "top.capture.d"):
                        path = (f"{dest} [1b] <- {expected} [1b]" if target == "top.capture.d"
                                else f"{expected} [1b] -> {dest} [1b]")
                        self.assertIn(path + "  [control]", active)
                    self.assertEqual(len(active), 2)
                    self.assertNotIn("top.a0.q", trace)
                    self.assertNotIn("top.a.q[0:0]", trace)
            if split:
                _, trace = self.analyze(design, "top", "--trace", "top.a0.q")
                self.assertNotIn("top.capture.d", trace)
                self.assertNotIn("top.via.i", trace)

    def test_each_index_in_a_packed_port_controls_only_its_own_result(self):
        rtl = """module pipe(input wire [1:0] a, output wire [1:0] q); assign q=a; endmodule
module receive(input wire [1:0] x); endmodule
module top(input wire [1:0] addr, input wire [3:0] data);
   wire [1:0] index, y;
   pipe driver(addr, index);
   pipe mid({data[index & 2'b10], data[index & 2'b01]}, y);
   receive sink(y);
endmodule"""
        labels = [{"source_bit": i, "dest_bits": [{"low": i, "high": i}]} for i in range(2)]
        for opts in ((), ("--trace", "top.driver.q"), ("--trace", "top.sink.x")):
            with self.subTest(opts=opts):
                doc, _ = self.analyze(rtl, "top", *opts)
                for dest in ("top.mid.a", "top.sink.x"):
                    edge, = [r for r in doc["connections"] if r["source"].startswith("top.driver.q")
                             and r["dest"].startswith(dest)]
                    self.assertEqual(edge.get("selector_bits"), labels)
                    self.assertNotIn("source_bits", edge)

    def test_indexed_ports_preserve_selector_pins_across_assignments_and_bridges(self):
        for name, split, form, design, _, labels in indexed_ports():
            doc, _ = self.analyze(design, "top")
            self.assertEqual(doc["issues"], [])
            for dest in (["top.via.i", "top.capture.d"] if form == "bridge" else ["top.capture.d"]):
                with self.subTest(name=name, split=split, form=form, dest=dest):
                    actual = {"data": set(), "addr": set()}
                    for row in doc["connections"]:
                        if row["dest"] != dest or not row["source"].startswith(("top.a", "top.d")):
                            continue
                        pin = row["source"].split(".")[1]
                        if pin.startswith("a"):
                            self.assertNotIn("source_bits", row)
                            self.assertEqual(row["kind"], "approximate")
                            self.assertTrue(row.get("selector_bits"))
                            for group in row["selector_bits"]:
                                self.assertEqual([span(b) for b in group["dest_bits"]], [(0, 0)])
                                self.assertIn("source_bit", group)
                                if split:
                                    self.assertEqual(group["source_bit"], 0)
                                actual["addr"].add(int(pin[1:]) if split else group["source_bit"])
                        else:
                            self.assertNotIn("selector_bits", row)
                            self.assertEqual(span(row["dest_bits"]), (0, 0))
                            lo, hi = span(row["source_bits"])
                            self.assertEqual(lo, hi)
                            actual["data"].add(int(pin[1:]) if split else lo)
                    self.assertEqual(actual, labels["mapped"])

    def check_pairs(self, doc, top, labels):
        expected = {}
        for pin, row in labels.items():
            for source, (low, high) in row["sources"].items():
                expected[top + "." + source, top + "." + pin] = list(enumerate(range(low, high + 1)))
        actual = {}
        for edge in doc["connections"]:
            source, dest = (re.sub(r"\[\d+:\d+\]$", "", edge[key]) for key in ("source", "dest"))
            if dest.removeprefix(top + ".") not in labels:
                continue
            self.assertEqual(edge["kind"], "direct", edge)
            self.assertIn("dest_bits", edge)
            start, end = span(edge["source_bits"])
            low, high = span(edge["dest_bits"])
            self.assertEqual(end - start, high - low)
            actual.setdefault((source, dest), []).extend(
                zip(range(start, end + 1), range(low, high + 1), strict=True))
        self.assertEqual({key: sorted(pairs) for key, pairs in actual.items()}, expected)

    def check_gaps(self, doc, top, labels, severity="ERROR"):
        expected = {top + "." + key: [tuple(r["gaps"])] for key, r in labels.items() if r["gaps"]}
        gaps = {}
        for issue in doc["issues"]:
            if issue["type"] != "UNDRIVEN_INPUT":
                continue
            self.assertEqual(issue["severity"], severity, issue)
            self.assertNotIn(issue["port"], gaps)
            gaps[issue["port"]] = [span(r) for r in issue["undriven_bits"]]
        self.assertEqual(gaps, expected)

    def test_fixed_selector_bits_in_both_trace_directions(self):
        for name, rtl, bits in column_cases():
            expected = set(bits)
            for args in ((), ("--trace", "top.rx.d"), ("--trace", "top.tx.q")):
                with self.subTest(name=name, args=args):
                    doc, trace = self.analyze(rtl, "top", *args)
                    offsets = []
                    for edge in doc["connections"]:
                        if edge["dest"] != "top.rx.d":
                            continue
                        self.assertEqual(edge["source"], "top.tx.q[3:0]")
                        lo, hi = span(edge["source_bits"])
                        self.assertEqual(lo, hi)
                        offsets.append(lo)
                    self.assertCountEqual(offsets, expected)
                    if args:
                        self.assertCountEqual([int(i) for i in re.findall(r"top\.tx\.q\[(\d+):\1\]", trace)], expected)

    def test_array_ports(self):
        data = json.loads((HERE / "labels.json").read_text())
        rtl = (HERE / "arrays.sv").read_text()
        for combined in (False, True):
            for warn in (False, True):
                with self.subTest(combined=combined, warn=warn):
                    flag = "--conn-warn-partial-inputs" if combined else "--warn-partial-inputs"
                    doc, _ = self.analyze(rtl, data["top"], *((flag,) if warn else ()), combined=combined)
                    self.check_gaps(doc, data["top"], data["inputs"], "WARN" if warn else "ERROR")
                    self.check_pairs(doc, data["top"], data["inputs"])

    def test_fanin_and_fanout_match_the_named_array_slot(self):
        rtl = (HERE / "arrays.sv").read_text()
        labels = json.loads((HERE / "labels.json").read_text())["inputs"]
        for source, dest in (("top.tx0.q", "top.arr.d"), ("top.tx3.q", "top.descending.d"),
                             ("top.fill[1].active.u.q", "top.missing.d")):
            for start, target in ((source, dest), (dest, source)):
                with self.subTest(port=start):
                    doc, trace = self.analyze(rtl, "top", "--trace", start)
                    self.assertIn(target, trace)
                    self.check_pairs(doc, "top", labels)

    def test_opposite_directions_aliases_and_nested_arrays(self):
        fixture = HERE / "directions"
        data = json.loads((fixture / "labels.json").read_text())
        doc, _ = self.analyze((fixture / "directions.sv").read_text(), data["top"])
        self.check_pairs(doc, data["top"], data["inputs"])
        self.check_gaps(doc, data["top"], data["inputs"])

    def test_a_copied_gap_remains_upstream_even_with_warning_mode(self):
        rtl = """module tx(input wire [3:0] a, output wire [3:0] d);
    assign d = a;
endmodule
module rx(input wire [3:0] d [1:0]); endmodule
module top(input wire [3:0] a);
    wire [3:0] words [0:1], relay [5:4];
    tx p(a, words[0]);
    assign words[1][3:2] = a[3:2];
    assign relay = words;
    rx observed(relay);
endmodule"""
        doc, _ = self.analyze(rtl, "top", "--warn-partial-inputs")
        labels = {"observed.d": {"gaps": [0, 1], "sources": {"p.d": [4, 7]}}}
        self.check_gaps(doc, "top", labels)
        self.check_pairs(doc, "top", labels)

    def test_whole_array_mux_keeps_both_sources_without_inventing_direct_copies(self):
        rtl = """module tx(input wire [7:0] a, output wire [3:0] o [0:1]);
    assign o[0] = a[7:4];
    assign o[1] = a[3:0];
endmodule
module rx(input wire [3:0] i [0:1]); endmodule
module top(input logic [7:0] a, b, input logic sel);
    wire [3:0] x [0:1], y [0:1];
    tx ta(a,x), tb(b,y);
    logic [3:0] target [0:1];
    always_comb target = sel ? x : y;
    rx r(target);
endmodule"""
        doc, _ = self.analyze(rtl, "top")
        self.assertCountEqual([(edge["source"], edge["dest"], edge["kind"]) for edge in doc["connections"]],
                              [(f"top.t{p}.o[7:0]", "top.r.i[7:0]", "approximate") for p in "ab"])
        self.assertEqual(doc["issues"], [])

    def check_array_patterns(self, modes):
        rtl = (HERE / "patterns/patterns.sv").read_text()
        for mode, name, expected in pattern_cases():
            if int(mode) not in modes:
                continue
            with self.subTest(mode=mode, name=name):
                doc, _ = self.analyze(rtl, "top", f"-GMODE={mode}")
                actual = []
                for edge in doc["connections"]:
                    src, dst = (re.sub(r"\[\d+:\d+\]$", "", edge[k]) for k in ("source", "dest"))
                    if dst not in DESTS:
                        continue
                    self.assertEqual(edge["kind"], "direct", edge)
                    lo, hi = span(edge["source_bits"])
                    first, last = span(edge["dest_bits"])
                    self.assertEqual(hi - lo, last - first)
                    actual.extend((src, lo + i, dst, first + i) for i in range(hi - lo + 1))
                self.assertCountEqual(actual, expected)
                self.assertFalse(doc["summary"]["bit_flow_gap_count"])
                self.assertFalse([issue for issue in doc["issues"] if issue["type"] == "UNDRIVEN_INPUT"])

    def test_rows_and_slices_bound_to_array_ports(self):
        self.check_array_patterns({0, 10, 11, 13, 14})

    def test_grouped_block_keeps_each_output_guard_and_reduction_separate(self):
        self.check_request("gaps", gap_cases(), 9, GAP_DESTS)

    def test_onehot_decode_does_not_lose_address_bits_after_a_default_write(self):
        self.check_request("decode", decode_cases(), 107)

    def test_numeric_ports_distinguish_packed_fields_and_signed_carriers(self):
        rtl = (HERE / "signed_ports/signed_ports.sv").read_text()
        doc, _ = self.analyze(rtl, "top")
        issues = [r for r in doc["issues"] if r["type"] == "TYPE_MISMATCH"]
        targets = [r["dest"]["instance"] for r in issues]
        expected = ["top." + name for name, _, _, changed in signed_cases() if changed]
        self.assertCountEqual(targets, expected)
        for item in issues:
            self.assertEqual(item["severity"], "ERROR")
            msg = item["detail"]
            if item["source"]["port"] == "s":
                self.assertIn("negative values", msg)
            elif item["dest"]["instance"] == "top.raw_via_signed":
                self.assertIn("sign-extension", msg)
            else:
                self.assertIn("can become negative", msg)
        widths = {r["dest"]["instance"]: r["detail"].split(":")[0]
                  for r in doc["issues"] if r["type"] == "WIDTH_MISMATCH"}
        self.assertEqual(widths, {
            "top." + name: kind + "-extension"
            for kind, names in [("Zero", ("u_wider", "u_same_wider", "via_unsigned")),
                                ("Sign", ("s_wider", "s_same_wider", "via_signed", "raw_via_signed"))]
            for name in names
        })

    def test_packed_function_in_request(self):
        self.check_request("check_bits", (case for case in check_bit_cases() if case[0] not in {"1", "3", "8", "9"}), 13)

    def test_field_copies_reject_an_incomplete_or_conditional_result(self):
        rtl = (HERE / "check_bits/check_bits.sv").read_text()
        field = "result.kind = req.meta.kind;"
        for replacement in ("", "if (req.spare) " + field,
                            field + " result.kind = req.meta.reserved;",
                            "result.kind = req.meta.kind ^ req.spare;"):
            with self.subTest(replacement=replacement):
                doc, _ = self.analyze(rtl.replace(field, replacement), "top", "-GMODE=6")
                self.assertGreater(doc["summary"]["bit_flow_gap_count"], 0)
                for edge in doc["connections"]:
                    if edge["source"] == "top.tx.q[12:0]" and edge["dest"] == "top.rx.d":
                        self.assertNotEqual(edge["kind"], "direct")

    def test_unsigned_size_cast_keeps_group_offsets_at_packed_port(self):
        self.check_request("check_bits", (case for case in check_bit_cases() if case[0] in {"1", "3", "8", "9"}), 13)

    def test_explicit_extension_in_a_port_preserves_padding_and_neighboring_pins(self):
        for signed in ("", "signed"):
            for dim in ("[3:0]", "[0:3]"):
                rtl = f"""module send(input logic [4:0] d, output logic {signed} {dim} q, output logic tag);
                    assign q = d[3:0];
                    assign tag = d[4];
                endmodule
                module sink(input logic [6:0] d); endmodule
                module top(input logic [4:0] d);
                    wire {signed} {dim} bus;
                    wire tag;
                    send tx(d, bus, tag);
                    sink rx({{tag, 6'(bus)}});
                endmodule"""
                with self.subTest(signed=signed, dim=dim):
                    doc, _ = self.analyze(rtl, "top")
                    actual = []
                    for row in doc["connections"]:
                        if row["dest"] != "top.rx.d[6:0]":
                            continue
                        self.assertEqual(row["kind"], "direct")
                        first, last = span(row["source_bits"])
                        low, high = span(row["dest_bits"])
                        pin = row["source"].split("[")[0]
                        actual.extend((pin, i, j) for i, j in zip(range(first, last + 1),
                                                                   range(low, high + 1), strict=True))
                    expected = [("top.tx.tag", 0, 6), *(("top.tx.q", i, i) for i in range(4))]
                    if signed:
                        expected.extend([("top.tx.q", 3, 4), ("top.tx.q", 3, 5)])
                    self.assertCountEqual(actual, expected)
                    self.assertFalse(doc["issues"])

    def check_request(self, fixture, cases, width, destinations=("top.rx.d",)):
        rtl = (HERE / fixture / f"{fixture}.sv").read_text()
        for mode, name, expected in cases:
            for options in ((), ("--trace", "top.rx.d")):
                with self.subTest(name=name, options=options):
                    doc, trace = self.analyze(rtl, "top", f"-GMODE={mode}", *options)
                    actual = []
                    for edge in doc["connections"]:
                        dst = edge["dest"]
                        if dst not in destinations or not edge["source"].startswith("top.tx.q["):
                            continue
                        self.assertEqual(edge["source"], f"top.tx.q[{width - 1}:0]")
                        if "source_bits" in edge:
                            lo, hi = span(edge["source_bits"])
                            self.assertEqual(lo, hi)
                            self.assertEqual(span(edge["dest_bits"]), (0, 0))
                            actual.append(("top.tx.q", lo, dst, 0))
                        else:
                            for selector in edge["selector_bits"]:
                                self.assertEqual([span(r) for r in selector["dest_bits"]], [(0, 0)])
                                actual.append(("top.tx.q", selector["source_bit"], dst, 0))
                    self.assertCountEqual(actual, expected)
                    self.assertFalse(doc["summary"]["bit_flow_gap_count"])
                    if options:
                        inputs = re.findall(r"top\.rx\.d .*?<- top\.tx\.q\[(\d+):\1\]", trace)
                        self.assertCountEqual(list(map(int, inputs)), [bit for _, bit, dst, _ in expected
                                                                     if dst == "top.rx.d"])

    def test_every_pattern_copy_reaches_the_child_pin_in_order(self):
        for name, offset, rtl, labels in repeated_cases():
            if offset:
                continue  # The input port is the same for every selected FF lane.
            with self.subTest(name=name):
                doc, trace = self.analyze(rtl, "top", "--trace", "top.rx.d")
                actual = []
                for edge in doc["connections"]:
                    if edge["dest"] != "top.rx.d[7:0]":
                        continue
                    self.assertEqual(edge["kind"], "direct")
                    self.assertEqual(span(edge["source_bits"]), (0, 0))
                    actual.append((edge["source"], *span(edge["dest_bits"])))
                self.assertCountEqual(actual, [(f"top.tx.{p}", i, i) for i, p in enumerate(labels) if p != "0"])
                self.assertFalse(doc["summary"]["bit_flow_gap_count"])
                self.assertFalse(doc["issues"])
                for p in set(labels) - {"0"}:
                    self.assertIn(f"top.tx.{p}", trace)

    def test_unpacked_patterns_map_only_the_selected_words(self):
        self.check_array_patterns({1, 2, 3, 4, 5, 6, 7, 8, 9, 12})

    def test_different_array_slices_use_port_local_bit_numbers(self):
        rtl = """module tx(input wire [7:0] d, output wire [3:0] q[1:0]);
    assign q[0] = d[3:0];
    assign q[1] = d[7:4];
endmodule
module rx(input wire [3:0] i[0:1], output wire [7:0] q);
    assign q = {i[0],i[1]};
endmodule
module top(input wire [7:0] a, b, output wire [7:0] q,r);
    wire [3:0] words[4:7];
    tx ta(a, words[4 +: 2]), tb(b, words[7 -: 2]);
    rx l(words[4:5],q), h(words[6:7],r);
endmodule
"""
        for anchor, peer, other in (("l.i", "ta.q", "tb.q"), ("tb.q", "h.i", "l.i")):
            with self.subTest(anchor=anchor):
                doc, trace = self.analyze(rtl, "top", "--trace", f"top.{anchor}")
                self.check_pairs(doc, "top", {"l.i": {"sources": {"ta.q": (0, 7)}},
                                               "h.i": {"sources": {"tb.q": (0, 7)}}})
                self.assertFalse(doc["issues"])
                self.assertIn("top." + peer, trace)
                self.assertNotIn("top." + other, trace)

    def test_word_copy_loops(self):
        rtl = (HERE / "loops/loops.sv").read_text()
        for mode, name, nibbles in copy_loops():
            with self.subTest(name=name):
                doc, trace = self.analyze(rtl, "top", "-G", f"MODE={mode}", "--trace", "top.r.d")
                expected = []
                for word, label in enumerate(nibbles):
                    if label == "x":
                        continue
                    kind = "approximate" if "|" in label else "direct"
                    for source, pos in label.split("|"):
                        for bit in range(4):
                            expected.append((f"top.t{source}.q", kind, 4 * int(pos) + bit, 4 * word + bit))
                actual = []
                selects = []
                for edge in doc["connections"]:
                    self.assertEqual(edge["dest"], "top.r.d[7:0]")
                    if edge["source"] == "top.s.q":
                        self.assertEqual(edge["kind"], "approximate")
                        selects.append(edge)
                        continue
                    source = edge["source"].removesuffix("[7:0]")
                    lo, hi = span(edge["source_bits"])
                    a, b = span(edge["dest_bits"])
                    self.assertEqual(hi - lo, b - a)
                    actual.extend((source, edge["kind"], lo + i, a + i) for i in range(b - a + 1))
                self.assertCountEqual(actual, expected)
                selected = any("|" in label for label in nibbles)
                self.assertEqual("top.s.q" in trace, selected)
                self.assertEqual(bool(selects), selected)
                if name == "equal_low":
                    self.assertEqual([line.strip() for line in trace.splitlines() if "top.s.q" in line],
                                     ["top.r.d[7:4] [4b] <- top.s.q [1b]  [control]"])
                missing = [i for i, label in enumerate(nibbles) if label == "x"]
                gaps = [missing[0] * 4, missing[-1] * 4 + 3] if missing else None
                self.check_gaps(doc, "top", {"r.d": {"gaps": gaps}})

    def test_selector_ranges_do_not_require_a_trace(self):
        root = HERE / "loops"
        split = [{"source_bit": 0, "dest_bits": [{"low": 0, "high": 1}, {"low": 6, "high": 7}]},
                 {"source_bit": 1, "dest_bits": [{"low": 2, "high": 5}]}]
        for source, name, args, expected in (
            ("selectors.sv", "top.sel.q", [], split),
            ("loops.sv", "top.s.q", ["-G", "MODE=7"], [{"source_bit": 0, "dest_bits": [{"low": 4, "high": 7}]}]),
        ):
            for opts in ([], ["--trace", "top.r.d"], ["--trace", name]):
                with self.subTest(source=source, args=opts):
                    doc, _ = self.analyze((root / source).read_text(), "top", *args, *opts)
                    row, = (r for r in doc["connections"] if r["source"].startswith(name))
                    self.assertEqual(row["kind"], "approximate")
                    self.assertEqual(row.get("selector_bits"), expected)
                    self.assertNotIn("source_bits", row)
                    self.assertNotIn("dest_bits", row)
                    for other in doc["connections"]:
                        if other is not row:
                            self.assertNotIn("selector_bits", other)

    def test_timer_probe(self):
        data = json.loads((HERE / "labels.json").read_text())["timer"]
        source = HERE.parent / "opentitan/.ot-src/hw/ip/rv_timer/rtl/timer_core.sv"
        if not source.exists():
            self.skipTest("OpenTitan checkout required for timer_core")
        rtl = (HERE / "timer_probe.sv").read_text()
        pin, top = data["input"], data["top"]
        for repaired in (0, 1):
            with self.subTest(repaired=repaired):
                doc, trace = self.analyze(rtl, top, "-G", f"Repair={repaired}", "--trace", f"{top}.{pin}",
                                          sources=[source])
                self.assertIn("timer_probe.source.q", trace)
                labels = {pin: dict(data, gaps=None if repaired else data["gaps"])}
                self.check_pairs(doc, top, labels)
                self.check_gaps(doc, top, labels)


if __name__ == "__main__":
    unittest.main()
