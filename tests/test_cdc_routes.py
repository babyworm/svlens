"""Score asynchronous FF pairs from independently checked structural examples."""

import csv
import json
import re
import subprocess
import sys
import tempfile
import unittest
from itertools import chain, product
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()
CASES = Path(__file__).resolve().parents[1] / "bench/cdc_structural/routes"
sys.path.insert(0, str(CASES))
sys.path.insert(0, str(CASES.parent))
sys.path.insert(0, str(CASES.parents[2]))
from bit_maps.check_maps import RTL as mapped_rtl
from bit_maps.check_maps import pins as mapped_pins
from bit_maps.check_maps import with_wires
from case_fields.check_fields import cases as case_fields
from check_groups import cases as grouped_reads
from check_groups import labels as grouped_pins
from check_pads import pads
from check_project import (
    captures,
    crowded_mask,
    declaration_orders,
    distinct,
    roles,
    sampled_pairs,
)
from check_project import expected as projection_labels
from check_readers import readers
from check_sampled_select import cases as sampled_selects
from check_selectors import DATA_CASES as selector_data_cases
from check_selectors import columns as selector_columns
from check_selectors import design as selector_design
from check_selectors import labels as selector_pins
from check_sign import extensions
from check_stages import stages
from check_wide import designs
from comb_order.check_order import cases as ordered_reads
from cone.check_cone import cases as cone_cases
from cone.check_windows import cases as window_cases
from control_cover.check_cover import cases as control_selectors
from crowded_prefix.check_prefix import cases as prefix_cases
from crowded_prefix.check_prefix import pressure as prefix_pressure
from enable.check_labels import designs as enabled_stages
from fsm_influence.check_fsm import cases as fsm_influence_cases
from index_masks.check_masks import cases as masked_indices
from index_padding.check_padding import cases as padded_writes
from index_reads.check_reads import cases as indexed_reads
from index_writes.check_writes import cases as indexed_writes
from mux.check_mux import cases as mux_cases
from pages.check_pages import cases as page_cases
from pages.check_pages import writes as page_writes
from parity.check_parity import cases as parity_cases
from parity.check_parity import pressure as parity_pressure
from repeated.check_repeated import cases as repeated_cases
from retention.check_retention import cases as retention_cases
from storage import check_port_writes as port_writes
from storage import check_ram_addresses as ram_addresses
from storage import check_ram_joins as ram_joins
from storage import check_ram_limits as ram_limits
from storage import check_ram_overlaps as ram_overlaps
from storage import check_ram_reads as ram_reads
from storage import check_ram_writers as ram_writers
from storage.check_pressure import cases as storage_pressure
from storage.fields.field_cases import cases as field_writes
from storage.orientation.check_orientation import cases as column_reads
from storage.write_cases import cases as word_writes
from storage.write_cases import (
    column_writes,
    masked_writes,
    separate_sources,
    shared_controls,
)
from syndrome.check_syndrome import cases as syndrome_cases
from syndrome.check_syndrome import pressure as syndrome_pressure
from tasks.bounded.check_labels import cases as bounded_tasks
from tasks.rewrite.check_labels import cases as task_updates
from tasks.rewrite.limits import cases as task_limits

from bench.opentitan.csr_snapshot import check_snapshot
from bench.opentitan.i2c_index.check_index import cases as i2c_indices
from bench.opentitan.score_pins import measure
from bench.opentitan.spi_filter import check_filter
from bench.opentitan.word_index.check_words import cases as selected_words


class RouteEvidence(unittest.TestCase):
    def run_case(self, rtl, *args):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "top.sv").write_text(rtl)
            cmd = [BINARY, "cdc", "--top", "top", "top.sv", "--strict", "--format", "json",
                   "--network-json", "-q", "-o", ".", *args]
            run = subprocess.run(cmd, check=False, cwd=tmp, capture_output=True, text=True, timeout=300)
            self.assertIn(run.returncode, range(255), run.stderr)
            report = json.loads(Path(tmp, "cdc_report.json").read_text())
            net = json.loads(Path(tmp, "cdc_network.json").read_text())
        return report["crossings"], net

    def test_shared_path_examples_do_not_merge_distinct_bus_mappings(self):
        for args in ((), ("--extended-checks",)):
            with self.subTest(args=args):
                _, net = self.run_case(mapped_rtl, *args)
                ids = {net["nodes"][edge[1]]["name"][4:]: ref
                       for edge, ref in zip(net["edges"], net["edge_bits"], strict=True)}
                self.assertEqual(set(ids), set(mapped_pins()))
                self.assertEqual(ids["again"], ids["second"])
                self.assertNotEqual(ids["first"], ids["second"])
                for name, expected in mapped_pins().items():
                    item = net["bit_maps"][ids[name]]
                    lanes = [item["primary"], item["alternate"], *item["more"]]
                    self.assertEqual(len(lanes), item["count"])
                    actual = []
                    for lane in lanes:
                        src, dst = range(*lane["source"]), range(*lane["dest"])
                        role = "control" if lane["kind"] == "control" else "data"
                        if lane["kind"] == "aligned" or lane.get("aligned"):
                            actual.extend((a, b, role) for a, b in zip(src, dst, strict=True))
                        else:
                            actual.extend((a, b, role) for a in src for b in dst)
                    self.assertCountEqual(actual, expected, name)

    def path_names(self, net, ref, prefix=None, replacement=None):
        if prefix and ref == prefix:
            return self.path_names(net, replacement)
        if ref > 0:
            return [net["steps"][ref - 1]["name"]]
        self.assertLess(ref, 0)
        i = (-ref - 1) * 2
        return (self.path_names(net, net["joins"][i], prefix, replacement)
                + self.path_names(net, net["joins"][i + 1], prefix, replacement))

    def test_additional_mapping_steps_are_local_to_their_own_ff_pair(self):
        for args in ((), ("--extended-checks",)):
            with self.subTest(args=args):
                for rtl in (with_wires(), mapped_rtl):
                    _, net = self.run_case(rtl, *args, "--rtl-context")
                    self.assertIn("more_paths", net)
                    counts = 0
                    for i, edge in enumerate(net["edges"]):
                        dest = net["nodes"][edge[1]]["name"]
                        extra = net["bit_maps"][net["edge_bits"][i]]["more"]
                        refs = net["more_paths"][str(i)]
                        if isinstance(refs, int):
                            refs = [refs] * len(extra)
                        for path, lane in zip(refs, extra, strict=True):
                            self.assertTrue(path)
                            steps = self.path_names(net, path)
                            self.assertEqual(steps[-1], dest)
                            if rtl == mapped_rtl:
                                self.assertEqual(steps, [dest])
                            elif dest != "top.mixed":
                                bit = lane["source"][0]
                                self.assertEqual(steps, [f"top.via_{dest[4:]}_{bit}", dest])
                            elif lane["kind"] == "control":
                                self.assertEqual(steps, ["top.choose_7", dest])
                            counts += 1
                    self.assertEqual(counts, 24)

    def test_blocking_read_uses_the_value_visible_at_that_statement(self):
        for name, rtl, pins in ordered_reads():
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = self.run_case(rtl, *args)
                    actual = {dest: set() for dest in pins}
                    for a, b, flags, *path in net["edges"]:
                        source = net["nodes"][a]["name"].removeprefix("top.")
                        dest = net["nodes"][b]["name"].removeprefix("top.")
                        self.assertFalse(flags & 64)
                        self.assertTrue(path)
                        actual[dest].add(source)
                    self.assertEqual(actual, pins)
                    warnings = [(r["source"][4:], r["dest"][4:]) for r in rows
                                if r["rule"] == "Ac_cdc01" and r["category"] != "INFO"]
                    self.assertCountEqual(warnings, [(src, dst) for dst, sources in pins.items() for src in sources])

    def test_i2c_interrupt_only_reads_the_current_case_arm(self):
        for name, rtl, pins in i2c_indices():
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = self.run_case(rtl, *args)
                    actual = {key: set() for key in pins}
                    for (a, b, flags, *path), ref in zip(net["edges"], net["edge_bits"], strict=True):
                        key = tuple(net["nodes"][i]["name"].removeprefix("top.") for i in (a, b))
                        if key not in pins:
                            continue
                        item = net["bit_maps"][ref]
                        self.assertEqual(item["count"], 1)
                        self.assertFalse(flags & 64)
                        actual[key].update(range(*item["primary"]["source"]))
                        if key[1] != "acq_q":
                            self.assertEqual(flags & 48, 16)
                            steps = self.path_names(net, path[0])
                            self.assertEqual(steps[-1], "top." + key[1])
                            if name != "direct" or key[1] != "intr_q":
                                self.assertIn("top.sda_temp", steps)
                    self.assertEqual(actual, pins)
                    warnings = [r["source"] for r in rows if r["rule"] == "Ac_cdc01"
                                and r["dest"] == "top.mio_oe_retreg_q" and r["category"] != "INFO"]
                    self.assertCountEqual(warnings, ["top.state_q"] + [
                        "top." + src for (src, dest), bits in pins.items() if dest == "mio_oe_retreg_q" and bits
                    ])
                    if args:
                        ports = {r["source"] for r in rows if r["rule"] == "Port_input" and r["dest"] == "top.intr_q"}
                        self.assertIn("top.fmt_byte_i[7:0]", ports)
                        self.assertNotIn("top.tx_fifo_rdata_i[7:0]", ports)

    def test_case_selectors_keep_only_the_synthesized_control_pins(self):
        for name, rtl, expected in case_fields():
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = self.run_case(rtl, *args)
                    actual = set()
                    for (a, b, flags, *_), ref in zip(net["edges"], net.get("edge_bits", ()), strict=True):
                        self.assertEqual(net["nodes"][a]["name"], "top.src")
                        self.assertEqual(net["nodes"][b]["name"], "top.q")
                        self.assertEqual(flags & (16 | 32 | 64), 16)
                        mapping = net["bit_maps"][ref]
                        routes = [mapping[k] for k in ("primary", "alternate") if k in mapping]
                        self.assertEqual(mapping["count"], len(routes))
                        for lane in routes:
                            self.assertEqual((lane["kind"], lane["dest"]), ("control", [0, 1]))
                            actual.update(range(*lane["source"]))
                    self.assertEqual(actual, expected)
                    self.assertEqual([(r["source"], r["dest"], r["rule"], r["category"]) for r in rows],
                                     [("top.src", "top.q", "Ac_cdc01", "VIOLATION")] if expected else [])

    def test_indexed_reads_keep_only_reachable_data_and_live_address_bits(self):
        for split in (False, True):
            for name, rtl, pins in masked_indices(split=split):
                for args in ((), ("--extended-checks",)):
                    with self.subTest(packing=split, name=name, args=args):
                        rows, net = self.run_case(rtl, *args)
                        warnings = [r["source"] for r in rows if r["rule"].startswith("Ac_cdc")
                                    and r["category"] != "INFO" and r["dest"] == "top.q"]
                        self.assertCountEqual(warnings, ["top." + ff for ff, offsets in pins.items() if offsets])
                        actual = {ff: set() for ff in pins}
                        for (a, b, flags, *path), ref in zip(net["edges"], net["edge_bits"], strict=True):
                            source = net["nodes"][a]["name"].removeprefix("top.")
                            self.assertEqual(net["nodes"][b]["name"], "top.q")
                            control = source.startswith("a")
                            self.assertEqual(flags & (16 | 32 | 64), 16 if control else 0)
                            self.assertTrue(path)
                            item = net["bit_maps"][ref]
                            lanes = [item[k] for k in ("primary", "alternate") if k in item] + item.get("more", [])
                            self.assertEqual(len(lanes), item["count"])
                            for lane in lanes:
                                self.assertEqual(lane["kind"] == "control", control)
                                self.assertEqual(lane["dest"], [0, 1])
                                actual[source].update(range(*lane["source"]))
                        self.assertEqual(actual, pins)

    def test_reachable_columns_filter_the_data_bits_and_reset_sources(self):
        for name, rtl, pins, resets in column_reads():
            for flags in ((), ("--extended-checks",)):
                with self.subTest(name=name, flags=flags):
                    rows, net = self.run_case(rtl, *flags)
                    actual = {source: set() for source in pins}
                    for (a, b, mask, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
                        if net["nodes"][b]["name"] != "top.q":
                            continue
                        source = net["nodes"][a]["name"].removeprefix("top.")
                        self.assertFalse(mask & 64)
                        self.assertFalse(mask & 16)
                        bits = net["bit_maps"][ref]
                        lanes = [bits[k] for k in ("primary", "alternate") if k in bits]
                        self.assertEqual(len(lanes), bits["count"])
                        for lane in lanes:
                            self.assertEqual(lane["dest"], [0, 1])
                            actual[source].update(range(*lane["source"]))
                    self.assertEqual(actual, pins)
                    if flags:
                        reported = [r["source"] for r in rows if r["rule"] == "Rdc_crossing" and r["dest"] == "top.q"]
                        self.assertCountEqual(reported, ["top." + signal for signal in resets])

    def test_dynamic_write_keeps_the_word_layout_at_every_possible_address(self):
        for name, rtl, pins in chain(word_writes(), column_writes(), masked_writes()):
            with self.subTest(name=name):
                rows, net = self.run_case(separate_sources(rtl), "--extended-checks")
                actual = {source: set() for source in pins}
                counts = {}
                for row in rows:
                    if row["rule"] != "Rdc_crossing":
                        continue
                    self.assertEqual(row["dest"], "top.mem")
                    source = row["source"].removeprefix("top.")
                    self.assertNotIn(source, counts)
                    key, i = ("d", int(source[1])) if source.startswith("d") else (source, 0)
                    ranges = row["rationale"].split(" path with asynchronous resets ")[0]
                    intervals = list(re.finditer(r" \[0\] -> \[(\d+)(?::(\d+))?\] (data|control)", ranges))
                    self.assertEqual("Same-clock" + "".join(m[0] for m in intervals), ranges)
                    counts[source] = len(intervals)
                    for m in intervals:
                        actual[key].update((i, j, m[3]) for j in range(int(m[2] or m[1]), int(m[1]) + 1))
                self.assertEqual(actual, pins)
                for (a, b, flags, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
                    self.assertFalse(flags & 64)
                    self.assertEqual(net["nodes"][b]["name"], "top.mem")
                    key = net["nodes"][a]["name"].removeprefix("top.")
                    self.assertEqual(net["bit_maps"][ref]["count"], counts.pop(key))
                self.assertFalse(counts)

    def test_ram_limit_exact_columns_or_explicit_conservative_fallback(self):
        limits = {(257, 2): ("storage_iteration_limit", 256),
                  (17, 256): ("storage_projection_limit", 4096)}
        for n, depth, repeats in ram_limits.cases():
            rtl = ram_limits.design(n, depth, repeats)
            reason = ("storage_binding_limit", 4096) if repeats == 14 else limits.get((n, depth))
            for args in ((), ("--extended-checks",)):
                with self.subTest(groups=n, depth=depth, repeats=repeats, args=args):
                    rows, net = self.run_case(rtl, *args)
                    self.assertCountEqual(
                        [(r["source"], r["dest"], r["rule"]) for r in rows if r["category"] == "VIOLATION"],
                        [("top." + s, "top.mem", "Ac_cdc01") for s in ("idx", "mask", "d")])
                    node, = [v for v in net["nodes"] if v["name"] == "top.mem"]
                    setup = [r for r in rows if r["rule"] == "Setup_trace"]
                    self.assertEqual(len(setup), int(bool(reason and args)))
                    if reason:
                        kind, limit = reason
                        issues = [{"kind": kind, "limit": limit}]
                        self.assertEqual(node.get("trace_issues"), issues)
                        self.assertIn("mem[idx]", rtl.splitlines()[node["trace_site"]["line"] - 1])
                        if args:
                            self.assertEqual(setup[0]["trace_issues"], issues)
                            self.assertEqual(setup[0]["path"], ["top.mem"])
                            self.assertEqual(setup[0]["category"], "INFO")
                            self.assertIn(str(limit), setup[0]["rationale"])
                    else:
                        self.assertNotIn("trace_issues", node)
                    actual = set()
                    for (a, b, flags, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
                        self.assertEqual(net["nodes"][b], node)
                        self.assertEqual(bool(flags & 64), bool(reason))
                        source = net["nodes"][a]["name"].removeprefix("top.")
                        item = net["bit_maps"][ref]
                        if reason:
                            # Never retain a prefix of the loop as the complete source.
                            width = {"d": 2 * n, "mask": n, "idx": (depth - 1).bit_length()}[source]
                            self.assertEqual(item["primary"]["source"], [0, width])
                            self.assertEqual(item["primary"]["dest"], [0, 2 * n * depth])
                        else:
                            actual.update((source, *p) for p in self.mapping_pins(item))
                    if not reason:
                        expected = set(ram_limits.pins(n, depth))
                        self.assertEqual((len(expected - actual), len(actual - expected)), (0, 0))

    def test_shared_port_explains_write_guard_only_on_the_selected_path(self):
        examples = {
            "wires_read": ("top.", "top.write", "|"),
            "wires_logical": ("top.", "top.write", "||"),
            "wrapper_read": ("top.make.", "top.make.write", "|"),
            "ports_read": ("top.sink.", "top.wr", "|"),
            "twins_False_True": ("top.", "top.write", "|"),
        }
        for label, _, rtl, _ in port_writes.cases():
            if label not in examples:
                continue
            prefix, signal, op = examples[label]
            for args in ((), ("--extended-checks",)):
                with self.subTest(label=label, args=args):
                    _, net = self.run_case(rtl, *args)
                    actual = {s["name"]: s for s in net["steps"] if "write_guard" in s}
                    expected = {"addr": "?:", "req": op}
                    if label != "wires_logical":
                        expected["din"] = "?:"
                    self.assertSetEqual(set(actual), {prefix + k for k in expected})
                    for name, operation in expected.items():
                        step = actual[prefix + name]
                        self.assertEqual(step["op"], operation)
                        self.assertEqual(step["write_guard"], {"signal": signal, "value": 1})
                        self.assertIn(signal.split(".")[-1], rtl.splitlines()[step["line"] - 1])
                        if label.startswith("twins"):
                            self.assertTrue(any(s["name"] == step["name"] and s["op"] == step["op"] and
                                                s["line"] == step["line"] and "write_guard" not in s
                                                for s in net["steps"]))

    def test_shared_port_keeps_prior_values_across_latches_and_delays(self):
        for label, path, rtl, source in port_writes.prior_values():
            for args in ((), ("--extended-checks",)):
                with self.subTest(label=label, args=args):
                    rows, net = self.run_case(rtl, *args)
                    pair = ("top." + source, "top." + path)
                    self.assertIn(pair, [(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"])
                    self.assertIn(pair, [(net["nodes"][a]["name"], net["nodes"][b]["name"])
                                         for a, b, *_ in net["edges"]])

    def test_shared_port_keeps_prior_values_in_the_packed_source(self):
        for label, path, rtl, source in port_writes.prior_values():
            for args in ((), ("--extended-checks",)):
                with self.subTest(label=label, args=args):
                    _, net = self.run_case(port_writes.pack(rtl), *args)
                    ref, = [item for (a, b, *_), item in zip(net["edges"], net["edge_bits"])
                            if net["nodes"][b]["name"] == "top." + path and net["nodes"][a]["name"] == "top.bundle"]
                    self.assertGreaterEqual(ref, 0)
                    pins = set(self.mapping_pins(net["bit_maps"][ref]))
                    role = "data" if source == "other" else "control"
                    for dst in range(2):
                        self.assertIn((port_writes.SIGNALS.index(source), dst, role), pins)

    def test_shared_port_filters_packed_inputs_per_pin_and_role(self):
        for label, path, rtl, expected in port_writes.packed_cases():
            data = {"data", "other"}
            if label.endswith("_shared"):
                data.add("ra")
            pins = {(i, dst, "data" if signal in data else "control")
                    for i, signal in enumerate(port_writes.SIGNALS) if signal in expected for dst in range(2)}
            for args in ((), ("--extended-checks",)):
                with self.subTest(label=label, args=args):
                    rows, net = self.run_case(rtl, *args)
                    sink = "top." + path
                    self.assertEqual([r["source"] for r in rows if r["rule"] == "Ac_cdc01" and r["dest"] == sink],
                                     ["top.bundle"])
                    (flags, ref), = [(f, item) for (a, b, f, *_), item in zip(net["edges"], net["edge_bits"])
                                     if net["nodes"][b]["name"] == sink and net["nodes"][a]["name"] == "top.bundle"]
                    self.assertFalse(flags & 64)
                    self.assertGreaterEqual(ref, 0)
                    self.assertSetEqual(set(self.mapping_pins(net["bit_maps"][ref])), pins)

    def test_shared_port_write_excludes_only_the_read_cone(self):
        for label, path, rtl, expected in port_writes.cases():
            for args in ((), ("--extended-checks",)):
                with self.subTest(label=label, args=args):
                    rows, net = self.run_case(rtl, *args)
                    sink = "top." + path
                    want = {"top." + src for src in expected}
                    found = [row["source"] for row in rows if row["dest"] == sink and row["rule"] == "Ac_cdc01"]
                    self.assertCountEqual(found, want)
                    edges = [(net["nodes"][a]["name"], flags) for a, b, flags, *_ in net["edges"]
                             if net["nodes"][b]["name"] == sink]
                    self.assertCountEqual([name for name, _ in edges], want)
                    self.assertFalse(any(flags & 64 for _, flags in edges))

    def test_deep_ram_address_one_driver_proof_does_not_cross_a_clock_or_delay(self):
        rtl = ram_addresses.design(512, "{idx[8:1],1'b0}", "net", False)
        stmt = "wire [8:0] masked = {idx[8:1],1'b0};"
        for driver in ("wire [8:0] masked; assign #1 masked={idx[8:1],1'b0};",
                       stmt + " assign masked=idx;",
                       "logic [8:0] masked; always_ff @(posedge a) masked<={idx[8:1],1'b0};",
                       "wire [8:0] masked = d[0] ? idx : {idx[8:1],1'b0};"):
            with self.subTest(driver=driver):
                _, net = self.run_case(rtl.replace(stmt, driver), "--data-hold-max-steps", "64")
                ref, = [ref for (a, *_), ref in zip(net["edges"], net["edge_bits"], strict=True)
                        if net["nodes"][a]["name"] == "top.mem"]
                item = net["bit_maps"][ref]
                self.assertEqual(set(self.mapping_pins(item)), {(i, i % 8, "data") for i in range(4096)})

    def test_deep_ram_layered_address_stops_at_unproven_drivers(self):
        rtl = ram_addresses.design(512, "{idx[8:1],1'b0}", "chain", False)
        rtl = rtl.replace("masked = first;", "masked = {1'b1,first[7:0]};")
        stmt = "wire [8:0] first = {idx[8:1],1'b0};"
        for driver in ("wire [8:0] first; assign #1 first={idx[8:1],1'b0};",
                       stmt + " assign first=idx;",
                       "logic [8:0] first; always_ff @(posedge a) first<={idx[8:1],1'b0};",
                       "wire [8:0] first = d[0] ? idx : {idx[8:1],1'b0};"):
            with self.subTest(driver=driver):
                _, net = self.run_case(rtl.replace(stmt, driver), "--data-hold-max-steps", "64")
                ref, = [ref for (a, *_), ref in zip(net["edges"], net["edge_bits"], strict=True)
                        if net["nodes"][a]["name"] == "top.mem"]
                # Only the outer constant is reliable. Rows 256..511 occupy
                # the low physical half of a [0:511] unpacked array.
                pins = set(self.mapping_pins(net["bit_maps"][ref]))
                self.assertEqual(pins, {(i, i % 8, "data") for i in range(2048)})

    def test_deep_ram_address_masks_match_direct_and_aliased_rows(self):
        for depth, mask, value, form, descending, rtl in chain(ram_addresses.cases(), ram_addresses.layered()):
            with self.subTest(depth=depth, mask=mask, value=value, form=form, descending=descending):
                _, net = self.run_case(rtl)
                (a, b, flags, *_), = net["edges"]
                self.assertFalse(flags & 64)
                self.assertEqual((net["nodes"][a]["name"], net["nodes"][b]["name"]), ("top.mem", "top.q"))
                rows = ram_addresses.rows(depth, mask, value)
                expected = {((i if descending else depth - 1 - i) * 8 + j, j, "data")
                            for i in rows for j in range(8)}
                mapping = net["bit_maps"][net["edge_bits"][0]]
                got = set(self.mapping_pins(mapping))
                self.assertEqual((len(expected - got), len(got - expected)), (0, 0))
                if len(rows) > 256:
                    self.assertLessEqual(mapping["count"], 128 if depth == 65536 else 64)
                    self.assertGreater(mapping["primary"]["source_repeat"]["count"], 1)

    def test_deep_ram_fixed_writers_match_across_address_aliases(self):
        for depth, descending, odd, address, rtl in ram_addresses.fixed_writers():
            for args in ((), ("--extended-checks",)):
                with self.subTest(depth=depth, descending=descending, odd=odd, address=address, args=args):
                    rows, net = self.run_case(rtl, *args)
                    expected = {f"top.mem[{odd}]", f"top.mem[{odd + 2}]"}
                    errors = [r["source"] for r in rows if r["dest"] == "top.q" and r["rule"] == "Ac_cdc01"]
                    self.assertCountEqual(errors, expected if odd else [])
                    # Include edges with a missing mapping in the inventory.
                    edges = [(net["nodes"][a]["name"], f, ref)
                             for (a, b, f, *_), ref in zip(net["edges"], net["edge_bits"], strict=True)
                             if net["nodes"][b]["name"] == "top.q"]
                    self.assertCountEqual([name for name, _, _ in edges], expected)
                    for _, flags, ref in edges:
                        self.assertFalse(flags & 64)
                        self.assertIsNotNone(ref)
                        self.assertEqual(set(self.mapping_pins(net["bit_maps"][ref])), {(0, 0, "data")})

    def test_ram_writers_must_share_a_row_with_the_read(self):
        for depth, bit, descending, dynamic, alias, high, rtl in ram_writers.cases():
            for args in ((), ("--extended-checks",)):
                with self.subTest(depth=depth, bit=bit, descending=descending, dynamic=dynamic,
                                  alias=alias, high=high, args=args):
                    rows, net = self.run_case(rtl, *args)
                    writers = [node for node in net["nodes"] if node["name"].startswith("top.mem")]
                    self.assertCountEqual([n["clock"] for n in writers], ["top.a", "top.b"])
                    source, = [n["name"] for n in writers if n["clock"] == ("top.a" if high else "top.b")]
                    alarms = [r["source"] for r in rows if r["dest"] == "top.q" and r["rule"] == "Ac_cdc01"]
                    self.assertEqual(alarms, [source] if high else [])
                    incoming = [net["nodes"][a]["name"] for a, b, *_ in net["edges"]
                                if net["nodes"][b]["name"] == "top.q"]
                    self.assertEqual(incoming, [source])

    def test_all_ram_write_targets_must_be_disjoint_to_drop_a_source(self):
        for second, live in (("{wa[9:2],2'b11}", False), ("{wa[9:2],2'b10}", True), ("wa", True)):
            rtl = f"""module top(input logic a,b,d,e,f, input logic [9:0] wa,wb,idx, output logic q);
    logic [3:0] mem [0:1023];
    always @(posedge a) begin
        mem[{{wa[9:2],2'b01}}] <= {{d,3'b0}};
        mem[{second}] <= {{e,3'b0}};
    end
    always @(posedge b) mem[{{wb[9:2],2'b00}}] <= {{f,3'b0}};
    always @(posedge b) q <= mem[{{idx[9:1],1'b0}}][3];
endmodule
"""
            with self.subTest(second=second):
                rows, net = self.run_case(rtl)
                incoming = [net["nodes"][a]["clock"] for a, b, *_ in net["edges"]
                            if net["nodes"][b]["name"] == "top.q"]
                self.assertCountEqual(incoming, ["top.a", "top.b"] if live else ["top.b"])
                self.assertEqual(sum(r["rule"] == "Ac_cdc01" for r in rows), int(live))

    def test_widened_ram_reads_with_different_masks_do_not_share_cached_origins(self):
        even, odd = "mem[{idx[9:1],1'b0}][3]", "mem[{idx[9:1],1'b1}][3]"
        for first, second in ((even, odd), (odd, even)):
            rtl = f"""module top(input logic a,b,d,e, input logic [9:0] idx,wb, output logic q);
    logic [3:0] mem [0:1023];
    always @(posedge a) mem[1] <= {{d,3'b0}};
    always @(posedge b) mem[{{wb[9:1],1'b0}}] <= {{e,3'b0}};
    always @(posedge b) q <= {first} ^ {second};
endmodule
"""
            with self.subTest(first=first):
                rows, net = self.run_case(rtl)
                incoming = [net["nodes"][a]["name"] for a, b, *_ in net["edges"]
                            if net["nodes"][b]["name"] == "top.q"]
                self.assertCountEqual(incoming, ["top.mem[1]", "top.mem"])
                self.assertEqual([r["source"] for r in rows if r["rule"] == "Ac_cdc01"], ["top.mem[1]"])

    def test_read_uses_the_writer_of_both_the_row_and_column(self):
        for descending, alias, fixed, odd, high, rtl in ram_writers.column_cases():
            with self.subTest(descending=descending, alias=alias, fixed=fixed, odd=odd, high=high):
                rows, net = self.run_case(rtl)
                incoming = [(net["nodes"][a], ref) for (a, b, *_), ref in zip(net["edges"], net["edge_bits"], strict=True)
                            if net["nodes"][b]["name"] == "top.q"]
                self.assertEqual(len(incoming), 1)
                (source, ref), = incoming
                self.assertEqual(source["clock"], "top.a" if odd == high else "top.b")
                self.assertTrue(source["name"].endswith("[3:2]" if high else "[1:0]"))
                alarms = [r["source"] for r in rows if r["dest"] == "top.q" and r["rule"] == "Ac_cdc01"]
                self.assertEqual(alarms, [source["name"]] if odd == high else [])
                selected = [int(odd)] if fixed else range(int(odd), 1024, 2)
                expected = {((i if descending else 1023 - i) * 4 + (3 if high else 1), 0, "data") for i in selected}
                self.assertEqual(set(self.mapping_pins(net["bit_maps"][ref])), expected)

    def test_ram_row_and_column_must_match_the_same_write(self):
        self.check_paired_writers(None)

    def test_write_address_aliases_keep_the_joint_row_and_column(self):
        for aliases in ("wire", "slice"):
            self.check_paired_writers(aliases)

    def test_write_address_aliases_require_one_static_undelayed_driver(self):
        template = """module top(input logic a,b,d, input logic [8:0] idx,output logic q0,q1);
    logic mem [511:0];
    DRIVER
    always @(posedge a) mem[wa] <= d;
    always @(posedge b) begin q0 <= mem[0]; q1 <= mem[1]; end
endmodule
module other(input [8:0] arg, output [8:0] out);
    assign out = arg;
endmodule
"""
        fixed = "wire [8:0] wa = {idx[8:1],1'b0};"
        for driver, outputs in (
            (fixed, "0"), ("wire [8:0] wa = 9'd1;", "1"),
            ("wire [8:0] wa; assign #1 wa = {idx[8:1],1'b0};", "01"),
            (fixed + " assign wa=idx;", "01"), (fixed + " other x(idx,wa);", "01"),
            ("logic [8:0] wa; always_ff @(posedge a) wa <= {idx[8:1],1'b0};", "01"),
            ("wire [8:0] wa = d ? idx : {idx[8:1],1'b0};", "01"),
            ("wire [8:0] wa = {idx[8:1],1'bx};", "01"),
            ("wire signed [8:0] wa = {idx[8:1],1'b0};", "01"),
        ):
            with self.subTest(driver=driver):
                rows, net = self.run_case(template.replace("DRIVER", driver))
                expected = ["top.q" + i for i in outputs]
                self.assertCountEqual([r["dest"] for r in rows if r["source"] == "top.mem"
                                       and r["rule"] == "Ac_cdc01"], expected)
                nodes = net["nodes"]
                self.assertCountEqual([nodes[b]["name"] for a, b, *_ in net["edges"]
                                       if nodes[a]["name"] == "top.mem"], expected)

    def check_paired_writers(self, aliases):
        for style, descending, grouped, fixed, reverse, clocks, rtl in ram_writers.paired_cases(aliases):
            with self.subTest(aliases=aliases, style=style, descending=descending,
                              grouped=grouped, fixed=fixed, reverse=reverse):
                rows, net = self.run_case(rtl)
                nodes = net["nodes"]
                expected = [(f"top.q{i}", "top." + clk) for i, clk in enumerate(clocks)]
                alarms = [r["dest"] for r in rows if r["rule"] == "Ac_cdc01"]
                self.assertCountEqual(alarms, [q for q, clk in expected if clk == "top.a"])
                incoming = [(nodes[b]["name"], nodes[a]["clock"]) for a, b, *_ in net["edges"]]
                self.assertCountEqual(incoming, expected)
                for (a, b, flags, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
                    i = int(nodes[b]["name"].removeprefix("top.q"))
                    literal = i < 4 and (style == "fixed" or (style == "mixed" and i < 2))
                    row = i // 2 if i < 4 else i - 2
                    selected = [row] if fixed or literal else range(row, 2048, 4)
                    bit = 1 + 2 * (i % 2)
                    if not grouped and literal:
                        self.assertEqual(nodes[a]["width"], 2)
                        pins = {(1, 0, "data")}
                    else:
                        pins = {((r if descending else 2047 - r) * 4 + bit, 0, "data") for r in selected}
                    self.assertFalse(flags & 64)
                    self.assertIsNotNone(ref)
                    mapped = set(self.mapping_pins(net["bit_maps"][ref]))
                    self.assertEqual((len(pins - mapped), len(mapped - pins)), (0, 0))

    def test_a_second_matching_write_keeps_both_halves_of_a_repeated_read(self):
        for available in ((0,), (1,), (0, 1), (1, 0)):
            writes = " ".join(f"mem[{{wa[10:3], 3'd{4 * k}}}] <= d[{k}];" for k in available)
            rtl = f"""module top(input logic a,b, input logic [10:0] wa,idx,
           input logic [1:0][3:0] d, output logic q);
    logic [3:0] mem [2047:0];
    always @(posedge a) begin {writes} end
    always @(posedge b) q <= mem[{{idx[10:2],2'b00}}][3];
endmodule
"""
            with self.subTest(available=available):
                rows, net = self.run_case(rtl)
                self.assertEqual([r["dest"] for r in rows if r["rule"] == "Ac_cdc01"], ["top.q"])
                ref, = net["edge_bits"]
                pins = {(4 * i + 3, 0, "data") for k in available for i in range(4 * k, 2048, 8)}
                self.assertEqual(set(self.mapping_pins(net["bit_maps"][ref])), pins)

    def test_ram_masks_intersect_all_read_groups_with_the_live_writes(self):
        patterns = chain(ram_overlaps.cases(), ram_overlaps.overlaps())
        direct = ((*case, False, True) for case in patterns)
        limits = ((w, r, True, True, exact) for w, r, exact in ram_overlaps.boundaries())
        for writes, read, descending, via, exact in chain(direct, limits):
            with self.subTest(writes=writes, read=read, descending=descending):
                rows, net = self.run_case(ram_overlaps.design(writes, read, descending, via), "--extended-checks")
                expected = ram_overlaps.labels(writes, read, descending)
                alerts = [(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"]
                self.assertEqual(alerts, [("top.mem", "top.q")] if expected else [])
                self.assertEqual(len(net["edges"]), int(bool(expected)))
                if not expected:
                    continue
                (a, b, flags, *path), = net["edges"]
                self.assertEqual([net["nodes"][k]["name"] for k in (a, b)], ["top.mem", "top.q"])
                self.assertFalse(flags & (1 | 8 | 64))
                steps = ["top.selected_0", "top.q"] if via else ["top.q"]
                self.assertEqual(self.path_names(net, path[0]), steps)
                self.assertEqual(self.path_names(net, *path), steps)
                ref, = net["edge_bits"]
                item = net["bit_maps"][ref]
                if item.get("more"):
                    refs = net["more_paths"]["0"]
                    for route in [refs] if isinstance(refs, int) else refs:
                        self.assertEqual(self.path_names(net, route), steps)
                mapped = list(self.mapping_pins(item))
                actual = set(mapped)
                self.assertEqual(len(actual), len(mapped))
                self.assertEqual(len(expected - actual), 0)
                if exact:
                    self.assertEqual(len(actual - expected), 0)
                else:
                    # A conservative answer must retain all writes and
                    # stay inside the read mask, even after a late rollback.
                    allowed = ram_overlaps.labels(("x" * len(read),), read, descending)
                    self.assertTrue(actual == expected or actual == allowed)

    def test_repeated_ram_reads_keep_all_capture_paths_at_the_origin_limit(self):
        for copies in (15, 16):
            variants = ((ram_overlaps.LIMIT_MASK,), ram_overlaps.OVERLAP_LIMIT)
            for writes, via in product(variants, (False, True)):
                with self.subTest(writes=writes, copies=copies, via=via):
                    rtl = ram_overlaps.design(writes, ram_overlaps.EVEN, True, via, copies)
                    rows, net = self.run_case(rtl, "--extended-checks")
                    self.assertEqual([r["source"] for r in rows if r["rule"] == "Ac_cdc01"], ["top.mem"])
                    (_, b, flags, *path), = net["edges"]
                    self.assertFalse(flags & 64)
                    self.assertFalse(net["nodes"][b].get("trace_issues"))
                    ref, = net["edge_bits"]
                    item = net["bit_maps"][ref]
                    # Input address ports also count against the 4096 slots.
                    self.assertEqual(item["count"], copies * (256 if copies == 15 else 1))
                    if copies == 15:
                        pins = ram_overlaps.labels(writes, ram_overlaps.EVEN, True)
                        self.assertEqual(set(self.mapping_pins(item)),
                                         {(s, i, role) for s, _, role in pins for i in range(copies)})
                        continue
                    reports = [item[k] for k in ("primary", "alternate") if k in item]
                    refs = net["more_paths"]["0"]
                    for j, lane in enumerate(reports + item["more"]):
                        self.assertEqual(lane["dest"], [j, j + 1])
                        self.assertEqual(lane["source"], [3, 262140])
                        self.assertEqual(lane["source_repeat"], {"stride": 8, "count": 32768, "aligned": True})
                        if j < len(reports):
                            steps = self.path_names(net, *(path if j else path[:1]))
                        else:
                            steps = self.path_names(net, refs if isinstance(refs, int) else refs[j - len(reports)])
                        self.assertEqual(steps, [f"top.selected_{j}", "top.q"] if via else ["top.q"])

    def test_uneven_ram_groups_can_share_one_bounded_read(self):
        for writes, read, fits in ram_overlaps.uneven():
            for descending, via in product((False, True), repeat=2):
                with self.subTest(read=read, descending=descending, via=via):
                    rtl = ram_overlaps.design(writes, read, descending, via)
                    alerts, net = self.run_case(rtl, "--extended-checks")
                    self.assertEqual([r["source"] for r in alerts if r["rule"] == "Ac_cdc01"], ["top.mem"])
                    (_, _, flags, *path), = net["edges"]
                    self.assertFalse(flags & (1 | 8 | 64))
                    steps = ["top.selected_0", "top.q"] if via else ["top.q"]
                    self.assertEqual(self.path_names(net, path[0]), steps)
                    ref, = net["edge_bits"]
                    item = net["bit_maps"][ref]
                    self.assertLessEqual(item["count"], 256)
                    raw = list(self.mapping_pins(item))
                    actual = set(raw)
                    expected = ram_overlaps.labels(writes, read, descending)
                    self.assertEqual(len(raw), len(actual))
                    self.assertEqual(len(expected - actual), 0)
                    if not fits:
                        expected = ram_overlaps.labels(("x" * len(read),), read, descending)
                    self.assertEqual(len(actual ^ expected), 0)

    def test_uneven_ram_groups_retain_prior_ranges_under_origin_pressure(self):
        writes, read = ram_overlaps.PRESSURE_WRITES, ram_overlaps.PRESSURE_READ
        exact = ram_overlaps.labels(writes, read, True)
        # Six groups require 20 lanes each under a 16-lane share.
        # If all refinements cannot fit, these groups alone stay broad.
        broad = exact | {(4 * ((group << 10) + row) + 3, 0, "data")
                         for group in (0, 2, 4, 8, 10, 12) for row in range(512)}
        for copies, via in product((16, 17), (False, True)):
            with self.subTest(copies=copies, via=via):
                rtl = ram_overlaps.design(writes, read, True, via, copies)
                rows, net = self.run_case(rtl, "--extended-checks")
                self.assertEqual([r["source"] for r in rows if r["rule"] == "Ac_cdc01"], ["top.mem"])
                (_, b, flags, *_), = net["edges"]
                self.assertFalse(flags & 64)
                self.assertFalse(net["nodes"][b].get("trace_issues"))
                ref, = net["edge_bits"]
                item = net["bit_maps"][ref]
                self.assertEqual(item["count"], copies * (232 if copies == 16 else 118))
                wanted = exact if copies == 16 else broad
                actual = list(self.mapping_pins(item))
                self.assertEqual(len(actual), len(wanted) * copies)
                self.assertEqual(set(actual), {(s, i, role) for s, _, role in wanted for i in range(copies)})

    def test_uneven_ram_groups_keep_data_control_and_blocked_paths(self):
        writes, read = ram_overlaps.PRESSURE_WRITES, ram_overlaps.PRESSURE_READ
        rtl = ram_overlaps.design(writes, read, True, True)
        rtl = rtl.replace("output logic q);", "output logic q,ctrl,gate,off, output logic [3:0] copies);")
        rtl = rtl.replace("endmodule", """always @(posedge b) begin
        ctrl <= selected_0 ? d[0][1] : d[0][0];
        if (selected_0) gate <= d[0][1];
        off <= selected_0 & 1'b0;
        copies <= {4{selected_0}};
    end
endmodule""")
        rows, net = self.run_case(rtl, "--extended-checks")
        roles = {"q": "data", "ctrl": "control", "gate": "control", "copies": "data"}
        pins = ram_overlaps.labels(writes, read, True)
        self.assertCountEqual([r["dest"] for r in rows if r["rule"] == "Ac_cdc01"], ["top." + k for k in roles])
        self.assertEqual(len(net["edges"]), len(roles))
        for (_, b, flags, path, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
            dest = net["nodes"][b]["name"]
            signal = dest.removeprefix("top.")
            self.assertFalse(flags & 64)
            self.assertEqual(self.path_names(net, path), ["top.selected_0", dest])
            width = 4 if signal == "copies" else 1
            expected = {(s, i, roles[signal]) for s, _, _ in pins for i in range(width)}
            self.assertEqual(set(self.mapping_pins(net["bit_maps"][ref])), expected)

    def test_a_full_word_read_keeps_each_writers_live_columns(self):
        rtl = """module top(input logic a,b, input logic [10:0] wa,wb, input logic [3:0] d, output logic [3:0] q);
    logic [3:0] mem [2047:0];
    always @(posedge a) begin
        mem[0][1:0] <= d[1:0];
        mem[1][3:2] <= d[3:2];
        mem[{wa[10:2],2'b10}] <= d;
    end
    always @(posedge b) begin
        mem[0][3:2] <= d[3:2];
        mem[1][1:0] <= d[1:0];
        mem[{wb[10:2],2'b11}] <= d;
    end
    always @(posedge b) q <= mem[0];
endmodule
"""
        _, net = self.run_case(rtl)
        actual = [(net["nodes"][a]["clock"], *p)
                  for (a, _, *_), ref in zip(net["edges"], net["edge_bits"], strict=True)
                  for p in self.mapping_pins(net["bit_maps"][ref])]
        self.assertCountEqual(actual, [("top.a" if j < 2 else "top.b", j, j, "data") for j in range(4)])

    def test_an_unrestricted_ram_row_or_column_preserves_a_live_writer(self):
        for target in ("mem[wa][3]", "mem[{wa[10:2],2'b00}][col]", "mem[wa]"):
            rtl = f"""module top(input logic a,b, input logic [10:0] wa, input logic [1:0] col,
           input logic [3:0] d, output logic q);
    logic [3:0] mem [2047:0];
    always @(posedge a) begin
        mem[0][1:0] <= d[1:0];
        mem[1][3:2] <= d[3:2];
        mem[{{wa[10:2],2'b10}}] <= d;
        {target} <= {"d" if target == "mem[wa]" else "d[3]"};
    end
    always @(posedge b) q <= mem[0][3];
endmodule
"""
            with self.subTest(target=target):
                rows, net = self.run_case(rtl)
                self.assertEqual([r["dest"] for r in rows if r["rule"] == "Ac_cdc01"], ["top.q"])
                self.assertEqual([net["nodes"][a]["clock"] for a, *_ in net["edges"]], ["top.a"])

    def test_deep_ram_folding_excludes_fixed_address_register_updates(self):
        for n in (2, 4, 16):
            for shared in (False, True):
                with self.subTest(n=n, shared=shared):
                    rows, net = self.run_case(ram_reads.fixed_bank(n, shared))
                    sources = [r["source"] for r in rows if r["rule"] == "Ac_cdc01"]
                    self.assertEqual(sources, ["top.payload"])
                    ref, = net["edge_bits"]
                    expected = {(i % 8 if shared else i, i, "data") for i in range(8 * n)}
                    actual = set(self.mapping_pins(net["bit_maps"][ref]))
                    self.assertEqual((len(expected - actual), len(actual - expected)), (0, 0))

    def test_deep_ram_nested_packed_count_cannot_repeat_a_fixed_row(self):
        for row in (0, 1):
            rtl = f"""module top(input logic a, b, wa, sel, j, input logic [7:0] data, output logic [1:0] q);
    logic [1:0][3:0] mem [0:1];
    always_ff @(posedge a) mem[wa] <= data;
    always_ff @(posedge b) q <= mem[{row}][sel][{{j,1'b0}} +: 2];
endmodule
"""
            _, net = self.run_case(rtl)
            ref, = net["edge_bits"]
            expected = {((1 - row) * 8 + bit, bit % 2, "data") for bit in range(8)}
            self.assertEqual(set(self.mapping_pins(net["bit_maps"][ref])), expected)

    def test_deep_ram_nested_windows_keep_address_and_column_roles(self):
        self.check_nested_windows(masked=False)

    def test_deep_ram_masked_windows_keep_address_and_column_roles(self):
        self.check_nested_windows(masked=True)

    def check_nested_windows(self, *, masked):
        for depth, alias, width, starts, rtl in ram_reads.windows(masked=masked):
            with self.subTest(depth=depth, alias=alias, width=width, index=rtl.splitlines()[-2]):
                # This cohort checks structural pins. Bound the separate data-hold search.
                rows, net = self.run_case(rtl, "--data-hold-max-steps", "64")
                self.assertCountEqual([r["source"] for r in rows if r["rule"] == "Ac_cdc01"],
                                      ["top.mem", "top.sel", "top.row"])
                # The rightmost word of [0:depth-1] starts at offset zero.
                offsets = range(1, depth, 2) if masked else range(depth)
                expected = {
                    "top.mem": {(row * 8 + start + j, j, "data") for row in offsets
                                for start in starts for j in range(width)},
                    "top.sel": {(0, j, "control") for j in range(width)},
                    "top.row": {(i, j, "control") for i in range(int(masked), (depth - 1).bit_length())
                                for j in range(width)},
                }
                for (a, b, flags, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
                    src = net["nodes"][a]["name"]
                    self.assertEqual(net["nodes"][b]["name"], "top.q")
                    self.assertEqual(flags & (64 | 32 | 16), 0 if src == "top.mem" else 16)
                    want = expected.pop(src)
                    mapping = net["bit_maps"][ref]
                    got = set(self.mapping_pins(mapping))
                    self.assertEqual((len(want - got), len(got - want)), (0, 0), src)
                    if depth > 256 and src == "top.mem":
                        self.assertEqual(mapping["count"], 2)
                self.assertFalse(expected)

    def test_deep_ram_split_column_join_matches_the_written_lane(self):
        for depth, bit, capture, rtl in ram_reads.split_joins():
            with self.subTest(depth=depth, bit=bit, registered=capture):
                rows, _ = self.run_case(rtl)
                sources = [r["source"] for r in rows if r["rule"] == "Ac_cdc03"]
                self.assertCountEqual(sources, ["top.s1", "top.s2"] if bit == 3 else [])

    def test_deep_ram_split_writers_have_distinct_clocks_and_columns(self):
        low, high = "top.mem[3:0]", "top.mem[7:4]"
        for depth, lo, fixed, alias, first, rtl in ram_reads.split_cases():
            with self.subTest(depth=depth, column=lo, fixed=fixed, alias=alias, high_first=first):
                rows, net = self.run_case(rtl, *(("--extended-checks",) if first else ()))
                expected = [("top.r", low), ("top.r", high)]
                if lo < 4:
                    expected.append((low, "top.q"))
                self.assertCountEqual([(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"], expected)
                actual = {}
                for (a, b, flags, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
                    self.assertFalse(flags & 64)
                    edge = net["nodes"][a]["name"], net["nodes"][b]["name"]
                    actual[edge] = set(self.mapping_pins(net["bit_maps"][ref]))
                want = {}
                # Explicitly split small writers use local Q offsets. A repeated
                # range in a deep memory retains its declared array coordinates.
                for start, writer in ((0, low), (4, high)):
                    def offset(row, i, base=start, packed=depth <= 256):
                        return row * 4 + i - base if packed else row * 8 + i

                    columns = range(start, start + 4)
                    want["top.r", writer] = {(i, offset(row, i), "data") for row in range(depth) for i in columns}
                    read_rows = [depth - 1 - depth // 2] if fixed else range(depth)
                    pairs = {(offset(row, i), i - lo, "data") for row in read_rows
                             for i in columns if lo <= i < lo + 4}
                    if pairs:
                        want[writer, "top.q"] = pairs
                self.assertEqual(set(want), set(actual))
                for key, pins in want.items():
                    self.assertEqual((len(pins - actual[key]), len(actual[key] - pins)), (0, 0), key)

    def test_deep_ram_independent_read_and_write_addresses(self):
        rows, net = self.run_case(ram_reads.copy())
        self.assertEqual([(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"],
                         [("top.mem", "top.second")])
        (a, b, flags, *_), = net["edges"]
        self.assertEqual((net["nodes"][a]["name"], net["nodes"][b]["name"]), ("top.mem", "top.second"))
        self.assertFalse(flags & 64)
        item = net["bit_maps"][net["edge_bits"][0]]
        self.assertEqual(item["count"], 1)
        self.assertEqual(item["primary"], {
            "source": [0, 4 * 257], "dest": [0, 4 * 512], "kind": "dependency",
            "source_repeat": {"stride": 4, "count": 257, "aligned": True},
            "repeat": {"stride": 4, "count": 512, "aligned": True}})
        self.assertEqual(sum(1 for i, j, role in self.mapping_pins(item)
                             if i % 4 == j % 4 and role == "data"), 257 * 512 * 4)

    def test_deep_ram_both_writers_feed_either_read_port(self):
        rows, net = self.run_case(ram_reads.dual())
        self.assertCountEqual([(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"],
                              [("top.mem[wa]", "top.qb"), ("top.mem[wb]", "top.qa")])
        found = []
        for (a, b, flags, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
            found.append((net["nodes"][a]["name"], net["nodes"][b]["name"]))
            self.assertFalse(flags & 64)
            self.assertEqual(set(self.mapping_pins(net["bit_maps"][ref])),
                             {(i, i % 4, "data") for i in range(2048)})
        self.assertCountEqual(found, [(f"top.mem[w{a}]", f"top.q{b}") for a in "ab" for b in "ab"])

    def test_deep_ram_reset_on_read_never_points_outside_the_receiver(self):
        rows, _ = self.run_case(ram_reads.reset(), "--extended-checks")
        rdc, = [r for r in rows if r["rule"] == "Rdc_crossing"]
        self.assertEqual(rdc["rationale"].split(" path with asynchronous resets ")[0],
                         "Same-clock [2:1] every 4 bits (257 words, aligned) -> [1:0] data")

    def test_deep_ram_dynamic_alias_does_not_change_a_fixed_read_of_the_first_word(self):
        rtl = ram_limits.design(1, 512, group=8, loop=False).replace(
            "    assign q", """    logic [7:0] fixed, selected, both;
    wire [7:0] first = mem[511];
    wire [7:0] word = mem[idx];
    always_ff @(posedge src) begin
        fixed <= first;
        selected <= word;
        both <= first ^ word;
    end
    assign q""")
        for text in [rtl, rtl.replace("fixed <= first;", "fixed <= word;").replace("selected <= word;", "selected <= first;")]:
            _, net = self.run_case(text)
            actual = {}
            for (a, b, flags, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
                if net["nodes"][a]["name"] != "top.mem":
                    continue
                self.assertFalse(flags & 64)
                dst = net["nodes"][b]["name"].removeprefix("top.")
                item = net["bit_maps"][ref]
                self.assertEqual(item["count"], 2 if dst == "both" else 1)
                actual[dst] = set(self.mapping_pins(item))
            fixed = {(i, i, "data") for i in range(8)}
            dynamic = {(i, i % 8, "data") for i in range(8 * 512)}
            self.assertEqual(set(actual), {"fixed", "selected", "both"})
            for name, seen in actual.items():
                expected = fixed if f"{name} <= first;" in text else dynamic
                self.assertEqual((len(expected - seen), len(seen - expected)), (0, 0))

    def test_deep_ram_masked_reads_intersect_written_bands_and_columns(self):
        for depth in (1024, 65536):
            for descending, fixed, join, rtl in ram_joins.masked_reads(depth):
                for args in ((), ("--extended-checks",)):
                    with self.subTest(depth=depth, descending=descending, fixed=fixed, join=join, args=args):
                        rows, net = self.run_case(rtl, *args)
                        selected = [r for r in rows if r["source"] in ("top.s1", "top.s2")]
                        self.assertCountEqual([r["source"] for r in selected], ["top.s1", "top.s2"])
                        self.assertEqual({r["rule"] for r in selected}, {"Ac_cdc03" if join else "Ac_cdc01"})
                        self.assertFalse(any(flags & 64 for _, _, flags, *_ in net["edges"]))

    def test_deep_ram_runtime_reads_distinguish_separate_columns_from_reductions(self):
        for depth in ram_joins.DEPTHS:
            for kind, alias, rtl in ram_joins.runtime_reads(depth):
                for args in ((), ("--extended-checks",)):
                    with self.subTest(depth=depth, kind=kind, alias=alias, args=args):
                        rows, net = self.run_case(rtl, *args)
                        selected = [r for r in rows if r["source"] in ("top.s1", "top.s2")]
                        self.assertCountEqual([r["source"] for r in selected], ["top.s1", "top.s2"])
                        join = kind in ("same", "reduce")
                        for r in selected:
                            self.assertEqual(r["rule"], "Ac_cdc03" if join else "Ac_cdc01")
                            self.assertNotIn("Incomplete reconvergence", r["rationale"])
                            if join:
                                self.assertIn("join=top.y[0]", r["rationale"])
                        edge, = [(flags, net["bit_maps"][ref]) for (a, b, flags, *_), ref
                                 in zip(net["edges"], net["edge_bits"], strict=True)
                                 if net["nodes"][a]["name"] == "top.mem" and net["nodes"][b]["name"] == "top.y"]
                        flags, item = edge
                        self.assertFalse(flags & 64)
                        if depth > 256:
                            self.assertEqual(item["count"], 1)
                            lane = item["primary"]
                            if kind != "reduce":
                                self.assertEqual(lane.get("source_repeat"),
                                                 {"count": depth, "stride": 2, "aligned": True})
                        pairs = {"same": [(0, 0)], "other": [(1, 0)],
                                 "split": [(0, 0), (1, 1)], "reduce": [(0, 0), (1, 0)]}[kind]
                        expected = {(row * 2 + x, y, "data") for row in range(depth) for x, y in pairs}
                        actual = set(self.mapping_pins(item))
                        self.assertEqual((len(expected - actual), len(actual - expected)), (0, 0))

    def test_deep_ram_joins_follow_written_columns_through_later_reads(self):
        for depth in ram_joins.DEPTHS:
            for row, join, rtl in ram_joins.crossings(depth):
                for args in ((), ("--extended-checks",)):
                    with self.subTest(depth=depth, row=row, join=join, args=args):
                        rows, _ = self.run_case(rtl, *args)
                        selected = [r for r in rows if r["source"] in ("top.s1", "top.s2")]
                        self.assertCountEqual([r["source"] for r in selected], ["top.s1", "top.s2"])
                        for r in selected:
                            self.assertEqual(r["rule"], "Ac_cdc03" if join else "Ac_cdc01")
                            self.assertEqual(r["category"], "CAUTION" if join else "INFO")
                            self.assertNotIn("Incomplete reconvergence", r["rationale"])
                            if join:
                                site = "top.mem[0]" if row is None else "top.y[0]"
                                self.assertIn("join=" + site, r["rationale"])

    def test_deep_ram_joins_respect_the_static_writer_row_in_either_order(self):
        for depth in ram_joins.DEPTHS:
            for first, join, rtl in ram_joins.mixed(depth):
                with self.subTest(depth=depth, fixed_first=first, join=join):
                    rows, _ = self.run_case(rtl)
                    selected = [r for r in rows if r["source"] in ("top.s1", "top.s2")]
                    self.assertCountEqual([r["source"] for r in selected], ["top.s1", "top.s2"])
                    for r in selected:
                        self.assertEqual(r["rule"], "Ac_cdc03" if join else "Ac_cdc01")
                        if join:
                            self.assertIn(f"join=top.mem[{2 * (depth - 1 - depth // 2)}]", r["rationale"])

    def test_deep_ram_reset_ranges_show_only_the_written_bits(self):
        for depth in ram_joins.DEPTHS:
            for width in (1, 2):
                with self.subTest(depth=depth, width=width):
                    rows, _ = self.run_case(ram_joins.reset(depth, width), "--extended-checks")
                    rdc, = [r for r in rows if r["rule"] == "Rdc_crossing"]
                    self.assertEqual((rdc["source"], rdc["dest"]), ("top.d", "top.mem"))
                    src = "[0]" if width == 1 else "[1:0]"
                    if depth > 256:
                        dest = "[1]" if width == 1 else "[2:1]"
                        ranges = f" {src} -> {dest} every 4 bits ({depth} words, aligned) data"
                    else:
                        ranges = "".join(f" {src} -> " + (f"[{4*i+1}]" if width == 1 else f"[{4*i+2}:{4*i+1}]")
                                         + " data" for i in range(depth))
                    actual = rdc["rationale"].split(" path with asynchronous resets ")[0]
                    self.assertEqual(actual, "Same-clock" + ranges)

    def test_deep_ram_reset_tracks_a_single_asynchronous_source_bit(self):
        for bit in (0, 1):
            with self.subTest(bit=bit):
                rows, _ = self.run_case(ram_joins.reset(257, 2, bit), "--extended-checks")
                rdc, = [r for r in rows if r["rule"] == "Rdc_crossing"]
                expected = f"Same-clock [{bit}] -> [{bit+1}] every 4 bits (257 words, aligned) data"
                self.assertEqual(rdc["rationale"].split(" path with asynchronous resets ")[0], expected)

    def test_deep_ram_reset_scores_exclude_unwritten_columns(self):
        for depth in (256, 257, 512):
            for width in (1, 2):
                with self.subTest(depth=depth, width=width):
                    _, net = self.run_case(ram_joins.reset(depth, width), "--extended-checks")
                    expected = {(i, row * 4 + i + 1, "data") for i in range(width) for row in range(depth)}
                    widths = {"top.d": width, "top.mem": 4 * depth}
                    result = measure(net, widths, {("top.d", "top.mem"): expected}, roles=True)
                    self.assertEqual(result["counts"], {"tp": width * depth, "fp": 0, "fn": 0,
                                                       "tn": 7 * width * depth})

    def test_deep_ram_repeats_preserve_pins_without_per_row_allocations(self):
        for n, depth, group, loop, ascending in ram_limits.DEEP:
            rtl = ram_limits.design(n, depth, 1, group, loop, ascending)
            width = n * group
            for args in ((), ("--extended-checks",)):
                with self.subTest(n=n, depth=depth, args=args):
                    rows, net = self.run_case(rtl, *args)
                    self.assertCountEqual([(r["rule"], r["source"]) for r in rows],
                                          [("Ac_cdc01", "top." + s) for s in ("idx", "mask", "d")])
                    actual = set()
                    for (a, b, flags, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
                        src = net["nodes"][a]["name"].removeprefix("top.")
                        self.assertEqual(net["nodes"][b]["name"], "top.mem")
                        self.assertNotIn("trace_issues", net["nodes"][b])
                        self.assertFalse(flags & 64)
                        item = net["bit_maps"][ref]
                        self.assertLessEqual(item["count"], n)
                        lanes = [item[k] for k in ("primary", "alternate") if k in item] + item.get("more", [])
                        self.assertEqual(len(lanes), item["count"])
                        for lane in lanes:
                            lo, hi = lane["dest"]
                            self.assertEqual(lane["kind"], "dependency" if src == "d" else "control")
                            if "repeat" in lane:
                                self.assertEqual(lane["repeat"], {"stride": width, "count": depth, "aligned": src == "d"})
                                hi -= (depth - 1) * width
                                self.assertTrue(0 <= lo < hi <= width)
                            else:
                                self.assertNotEqual(src, "d")
                                self.assertEqual((lo, hi), (0, depth * width))
                                hi = width
                            source = range(*lane["source"])
                            if src == "d":
                                actual.update((src, x, y) for x, y in zip(source, range(lo, hi), strict=True))
                            else:
                                actual.update((src, x, y) for x in source for y in range(lo, hi))
                    expected = {("d", col, col) for col in range(width)}
                    expected.update(("mask", n - 1 - col // group if ascending else col // group, col)
                                    for col in range(width))
                    expected.update(("idx", i, col) for i in range((depth - 1).bit_length()) for col in range(width))
                    self.assertEqual(actual, expected)

    def test_deep_ram_does_not_fill_unaddressed_rows(self):
        for loop in (True, False):
            rtl = ram_limits.design(1, 512, group=8, loop=loop)
            for selector in ("{idx[8:1], 1'b0}", "idx[7:0]"):
                with self.subTest(loop=loop, selector=selector):
                    text = rtl.replace("mem[idx]", "mem[" + selector + "]")
                    rows, net = self.run_case(text, "--extended-checks")
                    row, = [r for r in rows if r["rule"] == "Setup_trace"]
                    self.assertEqual(row["trace_issues"], [{"kind": "storage_row_limit", "limit": 256}])
                    self.assertTrue(all(e[2] & 64 for e in net["edges"]))
                    self.assertNotIn('"repeat"', json.dumps(net["bit_maps"]))

    def test_ram_loops_keep_distinct_controls_without_repeating_full_coverage_per_row(self):
        for name, rtl, pins in shared_controls():
            with self.subTest(name=name):
                _, net = self.run_case(rtl)
                actual = {source: set() for source in pins}
                for (a, b, flags, *path), ref in zip(net["edges"], net["edge_bits"], strict=True):
                    self.assertEqual(net["nodes"][b]["name"], "top.mem")
                    self.assertFalse(flags & 64)
                    src = net["nodes"][a]["name"].removeprefix("top.")
                    item = net["bit_maps"][ref]
                    actual[src].update(self.mapping_pins(item))
                    if src == "en":
                        self.assertEqual(item["count"], 2)
                        self.assertEqual(len(path), 3)
                        examples = [self.path_names(net, *p) for p in (path[:1], path)]
                        self.assertCountEqual(examples, [["top.g", "top.mem"], ["top.word", "top.mem"]])
                    elif src != "d":
                        self.assertEqual(item["count"], 1)
                self.assertEqual(actual, pins)

    def test_storage_address_and_guard_do_not_evict_a_complete_data_word(self):
        for groups, rtl in storage_pressure():
            with self.subTest(groups=groups):
                _, net = self.run_case(rtl)
                width = groups * 256
                expected = {"top.idx", "top.src", "top.check"}
                for (a, b, flags, *_), index in zip(net["edges"], net["edge_bits"], strict=True):
                    name = net["nodes"][a]["name"]
                    expected.remove(name)
                    self.assertEqual(net["nodes"][b]["name"], "top.mem")
                    bits = net["bit_maps"][index]
                    if name == "top.src":
                        self.assertEqual(flags & 48, 32)
                        self.assertEqual(bool(flags & 64), groups > 64)
                        if groups <= 64:
                            self.assertEqual(bits["count"], groups * 128 + 1)
                        self.assertEqual(bits["primary"], {"source": [0, 2], "dest": [0, 2], "kind": "aligned"})
                        self.assertEqual(bits["alternate"], {"source": [0, 1], "dest": [0, width], "kind": "control"})
                    else:
                        self.assertEqual(flags & 112, 16)
                        self.assertEqual(bits, {"count": 1, "primary": {
                            "source": [0, 1 if name == "top.idx" else 4], "dest": [0, width], "kind": "control"}})
                self.assertFalse(expected)

    def test_partial_writes_keep_distinct_storage_bits_on_duplicate_sync_checks(self):
        for name, rtl, duplicate in field_writes():
            _, shape, pair = name.rsplit("_", 2)
            stride = {"scalar": 1, "partial": 2, "full": 4}[shape]
            lo = 1 if shape == "full" else 0
            other = lo + {"same": 0, "rows": stride, "lanes": 1}[pair]
            for options in ((), ("--extended-checks",)):
                with self.subTest(name=name, options=options):
                    rows, net = self.run_case(rtl, *options)
                    chains = [r for r in rows if r["dest"] in ("top.ff0", "top.ff1")]
                    self.assertCountEqual([r["dest"] for r in chains], ["top.ff0", "top.ff1"])
                    for row in chains:
                        self.assertEqual(row["sync_type"], "two_ff")
                        self.assertEqual("duplicate=" in row["rationale"], duplicate)
                        if options or not duplicate:
                            self.assertEqual(row["rule"], "Ac_cdc03" if duplicate else "Ac_cdc04")
                    mem, = [n for n in net["nodes"] if n["name"].startswith("top.mem")]
                    self.assertEqual(mem["width"], 2 * stride)
                    links = {(net["nodes"][a]["name"], net["nodes"][b]["name"]): net["bit_maps"][i]
                             for (a, b, *_), i in zip(net["edges"], net["edge_bits"], strict=True)}
                    for dst, bit in (("top.ff0", lo), ("top.ff1", other)):
                        self.assertEqual(links[mem["name"], dst], {"count": 1, "primary": {
                            "source": [bit, bit + 1], "dest": [0, 1], "kind": "aligned"}})
                    data = links["top.d", mem["name"]]
                    self.assertEqual(data["count"], 2)
                    self.assertEqual(data["primary"]["dest"], [lo, lo + min(stride, 2)])
                    self.assertEqual(data["alternate"]["dest"], [lo + stride, lo + stride + min(stride, 2)])

    def test_selected_extension_is_a_copy_or_a_replication_of_the_sign_bit(self):
        for key, rtl, signed in extensions():
            for args in ((), ("--extended-checks",)):
                with self.subTest(key=key, args=args):
                    rows, net = self.run_case(rtl, *args)
                    expected = {"top.lo": ("aligned", [0, 1], [0, 1])}
                    if signed:
                        expected.update({"top.hi": ("aligned", [2, 3], [0, 1]),
                                         "top.pad": ("broadcast", [2, 3], [0, 3])})
                    self.assertCountEqual([(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"],
                                          [("top.word", dst) for dst in expected])
                    for (src, dst, flags, *_), index in zip(net["edges"], net["edge_bits"], strict=True):
                        self.assertEqual(net["nodes"][src]["name"], "top.word")
                        self.assertFalse(flags & 64)
                        kind, bits, out = expected.pop(net["nodes"][dst]["name"])
                        self.assertEqual(net["bit_maps"][index], {"count": 1, "primary": {
                            "source": bits, "dest": out, "kind": kind}})
                    self.assertFalse(expected)

    def test_enabled_second_stage_recognizes_only_value_preserving_self_reads(self):
        for name, rtl, role in enabled_stages():
            for options in ((), ("--extended-checks",)):
                with self.subTest(name=name, options=options):
                    rows, net = self.run_case(rtl, *options)
                    expected = ("INFO", "two_ff", 2) if role == "copy" else ("VIOLATION", "none", None)
                    row, = [r for r in rows if r["source"] == "top.src" and r["dest"] == "top.first"]
                    self.assertEqual(row["rule"], "Ac_cdc01")
                    self.assertEqual((row["category"], row["sync_type"], row.get("sync_stages")), expected)
                    if role == "copy" and not name.startswith("implicit"):
                        self.assertIn("top.q copies top.first when enabled", row["rationale"])
                    nodes = net["nodes"]
                    self.assertTrue(any(nodes[a]["name"] == "top.first" and nodes[b]["name"] == "top.q"
                                        for a, b, *_ in net["edges"]))

    def test_enabled_second_stage_keeps_downstream_reconvergence_visible(self):
        for name, rtl, role in enabled_stages():
            if role != "copy":
                continue
            rtl = rtl.replace("output logic q", "output logic pair").replace(
                "logic src, first, en, side;", "logic src, first, en, side, q, other, ff, qq;")
            rtl = rtl.replace("endmodule", """
    always_ff @(posedge src_clk) other <= side_i;
    always_ff @(posedge dst_clk) begin
        ff <= other;
        qq <= ff;
        pair <= qq ^ q;
    end
endmodule""")
            with self.subTest(name=name):
                rows, _ = self.run_case(rtl)
                self.assertCountEqual([(r["source"], r["rule"], r["category"]) for r in rows],
                                      [(s, "Ac_cdc03", "CAUTION") for s in ("top.src", "top.other")])

    def test_enabled_copy_does_not_credit_overrides_or_hide_taps(self):
        base = (CASES / "enable/top.sv").read_text()

        def variant(statement):
            return base.replace("if (en) q <= first;", statement)

        for body in ("q <= first; q <= q;", "if (en) q <= first; else q <= ~q;",
                     "q <= en ? ~first : q;", "q <= en ? (first ^ side) : q;",
                     "q <= en ? first : ~q;", "q <= en ? first : q; if (side) q <= ~first;",
                     "q <= first & en;"):
            with self.subTest(body=body):
                rows, _ = self.run_case(variant(body))
                row, = rows
                self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))
        tapped = variant("q <= en ? first : q;").replace("output logic q", "output logic q, debug")
        rows, _ = self.run_case(tapped.replace("endmodule", "assign debug = first; endmodule"))
        row, = rows
        self.assertEqual((row["rule"], row["category"]), ("Ac_cdc05", "VIOLATION"))
        explicit = variant("q <= en ? first : q;")
        rows, _ = self.run_case(explicit, "--sync-stages", "3")
        row, = rows
        self.assertEqual((row["category"], row["sync_stages"]), ("VIOLATION", 2))
        for clock in ("posedge src_clk", "negedge dst_clk"):
            with self.subTest(clock=clock):
                design = explicit.replace("en <= enable_i;", "").replace(
                    "endmodule", f"always_ff @({clock}) en <= enable_i; endmodule")
                rows, _ = self.run_case(design)
                row, = [r for r in rows if r["source"] == "top.src"]
                self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))

    @staticmethod
    def first_stage(rtl):
        """Move the load of the second stage to the first one. Its role stays the same."""
        load = rtl[rtl.rindex("    always_ff"):]
        moved = re.sub(r"\b(q|first)\b", lambda m: {"q": "first", "first": "src"}[m[0]], load)
        plain = "    always_ff @(posedge dst_clk) q <= first;\n"
        return rtl.replace(load, plain + moved).replace("        first <= src;\n", "")

    def test_first_stage_that_holds_its_value_in_writing_is_an_enabled_one(self):
        for name, rtl, role in enabled_stages():
            for options in ((), ("--extended-checks",)):
                with self.subTest(name=name, options=options):
                    rows, _ = self.run_case(self.first_stage(rtl), *options)
                    row, = [r for r in rows if r["source"] == "top.src" and r["dest"] == "top.first"]
                    self.assertEqual((row["rule"], row["category"], row["sync_type"], row.get("sync_stages")),
                                     ("Ac_cdc01", "INFO", "two_ff", 2) if role == "copy"
                                     else ("Ac_cdc01", "VIOLATION", "none", None))

    def test_first_stage_hold_needs_a_copy_and_a_local_enable(self):
        base = (CASES / "enable/top.sv").read_text()
        late = "endmodule", "always_ff @({}) pause <= enable_i; endmodule"
        for body, expected, *clock in (
            ("q <= en && !side ? first : q;", "INFO"),
            ("if (en) begin if (side) q <= first; else q <= q; end else q <= q;", "INFO"),
            ("q <= side ? 1'b0 : en ? first : q;", "INFO"),
            ("q <= pause ? first : q;", "INFO", "posedge dst_clk"),
            ("q <= pause ? first : q;", "VIOLATION", "posedge src_clk"),
            ("q <= pause ? first : q;", "VIOLATION", "negedge dst_clk"),
            ("q <= en && enable_i ? first : q;", "VIOLATION"),
            ("q <= q ? first : q;", "VIOLATION"),
            ("q <= first ? first : q;", "VIOLATION"),
            ("if (en) q <= first; else q <= ~q;", "VIOLATION"),
            ("q <= en ? (first ^ side) : q;", "VIOLATION"),
            ("q <= en ? first : q; if (side) q <= ~first;", "VIOLATION"),
            ("q <= en ? first : side ? other : q;", "VIOLATION"),
        ):
            with self.subTest(body=body, clock=clock):
                rtl = self.first_stage(base.replace("if (en) q <= first;", body)).replace(
                    "en, side;", "en, side, pause, other;\n    always_ff @(posedge src_clk) other <= side_i;")
                rows, _ = self.run_case(rtl.replace(late[0], late[1].format(*clock)) if clock else rtl)
                self.assertIn(expected, [r["category"] for r in rows if r["source"] == "top.src"])
                self.assertEqual(expected == "INFO", all(r["category"] == "INFO" for r in rows
                                                         if r["dest"] == "top.first"))

    def test_first_stage_holds_a_word_or_a_field(self):
        for load, expected in (
            ("s <= en ? v : s;", [("top.v", "CAUTION", "Ac_cdc04")]),
            ("s <= en ? {v[2:0], v[3]} : s;", [("top.v", "CAUTION", "Ac_cdc04")]),
            ("if (en) s[1:0] <= v[1:0]; else s[1:0] <= s[1:0]; s[3:2] <= v[3:2];", [("top.v", "CAUTION", "Ac_cdc04")]),
            ("s <= en ? v : {s[2:0], s[3]};", [("top.v", "VIOLATION", "Ac_cdc01")]),
            ("s <= en ? v : side ? {v[0], v[3:1]} : s;", [("top.v", "VIOLATION", "Ac_cdc01")]),
        ):
            with self.subTest(load=load):
                rows, _ = self.run_case(f"""
module top(input logic src_clk, dst_clk, enable_i, side_i, input logic [3:0] d, output logic [3:0] q);
    logic [3:0] v, s;
    logic en, side;
    always_ff @(posedge src_clk) v <= d;
    always_ff @(posedge dst_clk) begin en <= enable_i; side <= side_i; {load} q <= s; end
endmodule
""")
                self.assertEqual([(r["source"], r["category"], r["rule"]) for r in rows if r["dest"] == "top.s"],
                                 expected)

    def test_first_stage_hold_keeps_what_decides_the_load(self):
        for load, expected in (
            ("s <= en && !other ? v[0] : s;", "two_ff"),
            ("s <= reset_done ? v[0] : s;", "none"),
            ("if (reset_done && en) s <= v[0]; else s <= s;", "none"),
            # A net hides what selects from the routes, but not from the logic.
            ("always_comb begin n = s; if (en) n = v[0]; end", "two_ff"),
            ("always_comb begin n = s; if (v[1] && en) n = v[0]; end", "none"),
            ("always_comb begin n = s; if (v[0]) n = en ? ~v[0] : s; end", "none"),
            ("assign n = v[0] ? s : v[0];", "none"),
        ):
            net = "n =" in load
            for options in ((), ("--extended-checks",)):
                with self.subTest(load=load, options=options):
                    rows, _ = self.run_case(f"""
module top(input logic src_clk, dst_clk, enable_i, reset_done, input logic [1:0] d, output logic q);
    logic [1:0] v;
    logic en, other, n, s;
    {load if net else ""}
    always_ff @(posedge src_clk) v <= d;
    always_ff @(posedge dst_clk) begin en <= enable_i; other <= en; {"s <= n;" if net else load} q <= s; end
endmodule
""", *options)
                    row, = [r for r in rows if r["source"] == "top.v" and r["dest"] == "top.s"]
                    self.assertEqual(row["sync_type"], expected)

    def test_second_stage_hold_may_take_logic_of_local_registers_as_enable(self):
        for load, expected in (("a & b ? s : q", "two_ff"), ("a | b ? s : q", "two_ff"),
                               ("a & port ? s : q", "none"), ("a & s ? s : q", "none"), ("b ? s & a : q", "none")):
            with self.subTest(load=load):
                rows, _ = self.run_case(f"""
module top(input logic src_clk, dst_clk, port, d, output logic q);
    logic v, s, a, b;
    always_ff @(posedge src_clk) v <= d;
    always_ff @(posedge dst_clk) begin a <= port; b <= a; s <= v; q <= {load}; end
endmodule
""")
                self.assertEqual([r["sync_type"] for r in rows if r["source"] == "top.v"], [expected])

    def test_first_stage_hold_of_a_fifo_word_stays_part_of_the_fifo(self):
        for load in ("s <= ne ? mem[0] : s;", "if (ne) s <= mem[0]; else s <= s;"):
            with self.subTest(load=load):
                rows, _ = self.run_case(f"""
module top(input logic src_clk, dst_clk, rst_n, put, input logic [7:0] d, output logic [7:0] q);
    logic [7:0] mem[1], s;
    logic [1:0] wg, rg, w1, w2, r1, r2;
    wire ne = rg != w2;
    wire push = put && wg != ~r2;
    always_ff @(posedge src_clk or negedge rst_n)
        if (!rst_n) begin wg <= 0; r1 <= 0; r2 <= 0; end
        else begin r1 <= rg; r2 <= r1; if (push) wg <= {{wg[0], ~wg[1]}}; end
    always_ff @(posedge src_clk) if (push) mem[0] <= d;
    always_ff @(posedge dst_clk or negedge rst_n)
        if (!rst_n) begin rg <= 0; w1 <= 0; w2 <= 0; end
        else begin w1 <= wg; w2 <= w1; if (ne) rg <= {{rg[0], ~rg[1]}}; end
    always_ff @(posedge dst_clk) begin {load} q <= s; end
endmodule
""", "--sync-stages", "3")
                self.assertEqual([(r["category"], r["sync_type"]) for r in rows if r["dest"] == "top.s"],
                                 [("INFO", "async_fifo")])

    def test_first_stage_hold_under_a_synchronized_request_stays_a_mux_synchronizer(self):
        for load in ("if (r2) s <= v;", "if (r2) s <= v; else s <= s;", "s <= r2 ? v : s;"):
            with self.subTest(load=load):
                rows, _ = self.run_case(f"""
module top(input logic src_clk, dst_clk, go, input logic [3:0] d, output logic [3:0] q);
    logic [3:0] v, s;
    logic req, r1, r2;
    always_ff @(posedge src_clk) if (go) begin v <= d; req <= ~req; end
    always_ff @(posedge dst_clk) begin r1 <= req; r2 <= r1; {load} end
    assign q = s;
endmodule
""")
                self.assertEqual([r["sync_type"] for r in rows if r["dest"] == "top.s"], ["mux_sync"])

    def test_task_wrappers_and_local_rewrites_fit_after_folding(self):
        for rtl, _, kind, limit, data in task_limits():
            expected = ("p", "t") if data == "xor" else ("p",)
            for options in ((), ("--extended-checks",)):
                with self.subTest(kind=kind, limit=limit, options=options):
                    rows, _ = self.run_case(rtl, *options)
                    self.assertCountEqual([(r["source"], r["dest"], r["category"]) for r in rows],
                                          [("top." + name, "top.q", "VIOLATION") for name in expected])

    def test_task_expansion_limits_explain_missing_receivers_at_the_call_site(self):
        for case in bounded_tasks():
            if not case.limit:
                continue
            task, rtl = case.task, case.rtl
            kind, limit = case.limit
            for options in ((), ("--extended-checks",)):
                with self.subTest(kind=kind, limit=limit, options=options):
                    rows, _ = self.run_case(rtl, *options)
                    self.assertEqual(len(rows), 1)
                    row = rows[0]
                    self.assertEqual((row["rule"], row["category"], row["source"]),
                                     ("Setup_task", "INFO", "top." + task))
                    self.assertEqual(row["task_limit"], {"kind": kind, "limit": limit})
                    self.assertEqual(Path(row["source_file"]).name, "top.sv")
                    self.assertIn(task + "(p, t)", rtl.splitlines()[row["source_line"] - 1])
                    self.assertEqual(Path(row["dest_file"]).name, "top.sv")
                    self.assertLess(row["dest_line"], row["source_line"])
                    self.assertGreater(row["dest_column"], 0)
                    self.assertIn("may be missing", row["rationale"])

    def test_reused_task_expansion_reports_each_call_site_once(self):
        rtl = next(case.rtl for case in bounded_tasks() if case.name == "expanding_reads")
        rtl = rtl.replace("mix(p, t);", "begin mix(p, t); mix(t, p); end")
        rows, _ = self.run_case(rtl)
        self.assertEqual([r["rule"] for r in rows], ["Setup_task", "Setup_task"])
        self.assertEqual(len({r["id"] for r in rows}), 2)
        calls = [rtl.splitlines()[r["source_line"] - 1][r["source_column"] - 1:] for r in rows]
        self.assertCountEqual([line.split(";")[0] for line in calls], ["mix(p, t)", "mix(t, p)"])
        self.assertEqual(len({(r["dest_line"], r["dest_column"]) for r in rows}), 1)

    def test_task_updates_keep_only_the_last_value_scheduled_for_capture(self):
        for name, rtl, data, sync in task_updates():
            sources = ("p", "t") if data == "xor" else (data,)
            for options in ((), ("--extended-checks",)):
                with self.subTest(name=name, options=options):
                    rows, net = self.run_case(rtl, *options)
                    nodes = net["nodes"]
                    self.assertCountEqual(
                        [(nodes[a]["name"], bool(route)) for a, b, _, *route in net["edges"]
                         if nodes[b]["name"] == "top.q"],
                        [("top." + src + ("_sync" if sync else ""), True) for src in sources])
                    if sync:
                        rule, category = ("Ac_cdc03", "CAUTION") if data == "xor" else ("Ac_cdc01", "INFO")
                        wanted = [("top.p", "top.f", rule, category), ("top.t", "top.g", rule, category)]
                    else:
                        wanted = [("top." + s, "top.q", "Ac_cdc01", "VIOLATION") for s in sources]
                    self.assertCountEqual(
                        [(r["source"], r["dest"], r["rule"], r["category"]) for r in rows], wanted)

    def test_mux_keeps_only_the_lanes_that_reach_the_capture(self):
        for name, rtl, labels in mux_cases():
            self.check_projection(name, rtl, labels, f"top.{name}.first_q")

    def test_loop_indices_preserve_the_selected_endpoint(self):
        for name, rtl, labels in cone_cases():
            self.check_projection(name, rtl, labels, "top.first_q")

    def test_restricted_command_loops_use_only_live_slots(self):
        for name, rtl, labels in window_cases():
            self.check_projection(name, rtl, labels, "top.q")

    def test_each_pattern_copy_preserves_the_producer_at_the_selected_lane(self):
        for name, offset, rtl, labels in repeated_cases():
            inputs = {f"tx.{p}": "data" if labels[offset] == p else "absent" for p in "ab"}
            self.check_projection(f"{name}[{offset}]", rtl, inputs, "top.rx.q")

    def test_selector_projection_preserves_gaps_roles_and_individual_paths(self):
        controls = ((5000, "tap"), (8193, "aliases"), (17500, "repeat"), (19456, "tap"),
                    (19456, "repeat"), (24577, "tap"), (32768, "tap"))
        for count, layout, mode in chain(((n, k, "control") for n, k in controls), selector_data_cases):
            with self.subTest(count=count, layout=layout, mode=mode):
                rows, net = self.run_case(selector_design(count, layout, mode), "--extended-checks")
                expected = set(selector_pins(count, layout, mode))
                actual, partial = set(), set()
                for i, (a, b, flags, *path) in enumerate(net["edges"]):
                    name = net["nodes"][a]["name"].removeprefix("top.")
                    self.assertEqual(net["nodes"][b]["name"], "top.q")
                    if flags & 64:
                        partial.add(name)
                    item = net["bit_maps"][net["edge_bits"][i]]
                    actual.update((name, *p) for p in self.mapping_pins(item))
                    if not name.startswith("a"):
                        continue
                    examples = [item[k] for k in ("primary", "alternate") if k in item]
                    refs = net.get("more_paths", {}).get(str(i), [])
                    for j, lane in enumerate(examples + item.get("more", [])):
                        if layout == "tap" and lane["dest"] != [1, 2]:
                            continue
                        src, hi = lane["source"]
                        self.assertEqual(hi, src + 1)
                        index = int(name[1:])
                        position = selector_columns(min(64, count - 64 * index)).index(src)
                        if j < len(examples):
                            steps = self.path_names(net, *(path if j else path[:1]))
                        else:
                            ref = refs if isinstance(refs, int) else refs[j - len(examples)] if refs else path[0]
                            steps = self.path_names(net, ref)
                        lo, end = lane["dest"]
                        alias = layout == "aliases" and lane["dest"] == [1, 2]
                        if layout == "alternating":
                            self.assertEqual(end, lo + 1)
                            alias = lo % 2 == 1
                        if layout == "gaps":
                            alias = lo in (3, 4)
                        prefix = [f"top.s{index}_{position}", f"top.t{index}", "top.d"]
                        suffix = ["top.d1", *([] if alias else ["top.d2"]), "top.q"]
                        branch = ["top.first"] if layout in ("forks", "fork_fanout") else []
                        self.assertEqual(steps, prefix + branch + suffix)
                        if branch and j == 0:
                            self.assertTrue(flags & 8)  # reconvergent
                            self.assertEqual(self.path_names(net, *path), prefix + ["top.second"] + suffix)
                self.assertFalse(actual - expected, next(iter(actual - expected), None))
                missing = expected - actual
                self.assertTrue({p[0] for p in missing} <= partial)
                self.assertEqual(any(r["rule"] == "Setup_trace" for r in rows), bool(partial))
                if layout == "alternating":
                    self.assertTrue(missing)
                    dest, = [n for n in net["nodes"] if n["name"] == "top.q"]
                    self.assertEqual(dest["trace_issues"], [{"kind": "origin_limit", "limit": 4096}])
                elif count <= 24577:
                    self.assertEqual(len(missing), 0)
                    self.assertFalse(partial)

    def test_selector_forks_retain_both_rtl_branches_for_the_same_pin(self):
        n = 5000
        rows, net = self.run_case(selector_design(n, "forks"), "--extended-checks")
        actual = set()
        for i, (a, b, flags, *path) in enumerate(net["edges"]):
            name = net["nodes"][a]["name"].removeprefix("top.")
            self.assertEqual(net["nodes"][b]["name"], "top.q")
            item = net["bit_maps"][net["edge_bits"][i]]
            actual.update((name, *p) for p in self.mapping_pins(item))
            if not name.startswith("a"):
                continue
            index = int(name[1:])
            self.assertEqual(item["primary"]["source"], [0, 1])
            self.assertEqual(len(path), 3)
            for branch, ref in (("first", path[:1]), ("second", path)):
                self.assertEqual(self.path_names(net, *ref), [
                    f"top.s{index}_0", f"top.t{index}", "top.d", "top." + branch, "top.d1", "top.d2", "top.q"
                ])
            self.assertFalse(flags & 64)
        self.assertFalse(any(r["rule"] == "Setup_trace" for r in rows))
        self.assertEqual(actual, set(selector_pins(n, "forks")))

    def test_repeated_groups_keep_both_producers_beyond_the_projection_limit(self):
        for copies in (4, 256, 257):
            rtl = f"""module top(input logic src_clk, dst_clk, x, y, output logic [{2*copies-1}:0] q);
                logic a, b;
                always_ff @(posedge src_clk) begin a <= x; b <= y; end
                wire [{2*copies-1}:0] data = '{{{copies}{{a,b}}}};
                always_ff @(posedge dst_clk) q <= data;
            endmodule"""
            with self.subTest(copies=copies):
                rows, net = self.run_case(rtl)
                self.assertCountEqual([(r["source"], r["category"]) for r in rows],
                                      [("top.a", "VIOLATION"), ("top.b", "VIOLATION")])
                self.assertEqual(len(net["edges"]), 2)
                for (a, b, flags, *steps), ref in zip(net["edges"], net["edge_bits"], strict=True):
                    self.assertEqual(net["nodes"][b]["name"], "top.q")
                    self.assertTrue(steps)
                    self.assertEqual(flags & 16, 0)
                    bits = net["bit_maps"][ref]
                    if copies > 256:
                        self.assertEqual(bits["primary"]["kind"], "dependency")
                        self.assertEqual(bits["primary"]["dest"], [0, 2 * copies])
                    else:
                        self.assertEqual(bits["count"], copies)
                        low = int(net["nodes"][a]["name"] == "top.a")
                        self.assertEqual(bits["primary"]["dest"], [low, low + 1])
                        self.assertEqual(bits["alternate"]["dest"], [low + 2, low + 3])

    def test_each_pad_can_capture_every_peripheral_but_only_its_own_controls(self):
        for name, rtl, labels in retention_cases():
            with self.subTest(name=name):
                rows, net = self.run_case(rtl, "--extended-checks")
                nodes = net["nodes"]
                sink, = [j for j, n in enumerate(nodes) if n["name"] == "top.q"]
                expected = [(f"top.{src}", "top.q", "Ac_cdc01", "VIOLATION")
                            for src, (role, _) in labels.items() if role == "data"]
                self.assertCountEqual([(r["source"], r["dest"], r["rule"], r["category"]) for r in rows
                                       if r["rule"].startswith("Ac_cdc")], expected)
                self.assertFalse(nodes[sink].get("trace_issues"))
                found = []
                for (a, b, flags, *path), ref in zip(net["edges"], net["edge_bits"], strict=True):
                    if b != sink:
                        continue
                    src = nodes[a]["name"].removeprefix("top.")
                    found.append(src)
                    role, offsets = labels[src]
                    self.assertTrue(path, src)
                    self.assertFalse(flags & (32 | 64), src)
                    self.assertEqual(bool(flags & 16), role == "control", src)
                    mapping = net["bit_maps"][ref]
                    self.assertEqual(mapping["count"], len(offsets), src)
                    kind = "control" if role == "control" else "dependency"
                    for key in (("primary", "alternate") if len(offsets) > 1 else ("primary",)):
                        bits = mapping[key]
                        self.assertEqual(bits["kind"], kind, src)
                        start, end = bits["dest"]
                        self.assertIn(start, offsets, src)
                        self.assertEqual(end, start + 1, src)
                self.assertCountEqual(found, [s for s, (_, offsets) in labels.items() if offsets])

    def mapping_pins(self, item):
        lanes = [item[k] for k in ("primary", "alternate") if k in item] + item.get("more", [])
        self.assertEqual(len(lanes), item["count"])
        for lane in lanes:
            role = "control" if lane["kind"] == "control" else "data"
            def spans(interval, repeat):
                lo, hi = interval
                stride, count = repeat.get("stride", 0), repeat.get("count", 1)
                for row in range(count):
                    yield range(lo + row * stride, hi - (count - row - 1) * stride)

            read, write = lane.get("source_repeat", {}), lane.get("repeat", {})
            for left in spans(lane["source"], read):
                for right in spans(lane["dest"], write):
                    if lane["kind"] == "aligned" or lane.get("aligned") or read.get("aligned") or write.get("aligned"):
                        yield from ((i, j, role) for i, j in zip(left, right, strict=True))
                    else:
                        yield from ((i, j, role) for i in left for j in right)

    def check_q_pins(self, net, expected):
        actual = {src: set() for src in expected}
        for (a, b, flags, *path), ref in zip(net["edges"], net["edge_bits"], strict=True):
            source = net["nodes"][a]["name"].removeprefix("top.")
            self.assertIn(source, expected)
            self.assertEqual(net["nodes"][b]["name"], "top.q")
            self.assertFalse(flags & 64)
            self.assertTrue(path)
            self.assertEqual(self.path_names(net, path[0])[-1], "top.q")
            actual[source].update(self.mapping_pins(net["bit_maps"][ref]))
        self.assertEqual(actual, expected)

    def test_blocking_snapshot_masks_only_lanes_definitely_replaced_before_a_permutation(self):
        rtl = """module top(input logic a,b,input logic [3:0] src,input logic g_i,d_i,
           output logic [3:0] q);
  logic [3:0] p, x; logic g, d;
  always_ff @(posedge a) begin p<=src; g<=g_i; d<=d_i; end
  always_ff @(posedge b) begin
    x=p;
    WRITES
    x={x[1:0],x[3:2]};
    q<=x;
  end
endmodule"""
        for writes, prior, data, select in (
            ("x[3]=1'b0;", {0, 1, 2}, set(), set()),
            ("x[3]=d;", {0, 1, 2}, {3}, set()),
            ("x[3:2]='0; x[1]='1;", {0}, set(), set()),
            ("x[2:1]={d,d}; x[1]='1;", {0, 3}, {2}, set()),
            ("if (g) x[2]=d;", {0, 1, 2, 3}, {2}, {2}),
            ("if (g) x[2:1]='1; x[1]=d;", {0, 2, 3}, {1}, {2}),
            ("if (g) x[1]=d; x[1]=1'b0;", {0, 2, 3}, set(), set()),
            ("x[1]^=d;", {0, 1, 2, 3}, {1}, set()),
            ("x[{g,g}]=d; x[3:1]='1;", {0}, {0}, {0}),
        ):
            expected = {"p": {(i, i ^ 2, "data") for i in prior},
                        "d": {(0, i ^ 2, "data") for i in data},
                        "g": {(0, i ^ 2, "control") for i in select}}
            for args in ((), ("--extended-checks",)):
                with self.subTest(writes=writes, args=args):
                    _, net = self.run_case(rtl.replace("WRITES", writes), *args)
                    self.check_q_pins(net, expected)

    def test_blocking_snapshot_disjoint_writes_keep_their_pin_budget(self):
        width = 3072
        writes = "".join(f"x[{i}]=p[{i}];" for lane in range(2) for i in range(lane, width, 2))
        rtl = f"""module top(input logic a,b, input logic [{width - 1}:0] src,
                            output logic [{width - 1}:0] q);
          logic [{width - 1}:0] p, x;
          always_ff @(posedge a) p<=src;
          always_ff @(posedge b) begin x='0; {writes} q<=x; end
        endmodule"""
        _, net = self.run_case(rtl)
        mapping, = net["edge_bits"]
        bits = net["bit_maps"][mapping]
        self.assertEqual(bits["count"], width)
        self.check_q_pins(net, {"p": {(i, i, "data") for i in range(width)}})

    def test_blocking_address_columns_preserve_sparse_lanes_and_word_order(self):
        rtl = """module top(input logic a,b,input logic [3:0] src,input logic g_i,d_i,
           input logic [1:0] addr, input logic [1:0] payload, output logic [3:0] q);
  logic [3:0] p, x; logic g, d; logic [1:0] z, w, sel;
  always_ff @(posedge a) begin p<=src; g<=g_i; d<=d_i; z<=addr; w<=payload; end
  always_ff @(posedge b) begin
    x=p;
    WRITES
    x={x[1:0],x[3:2]};
    q<=x;
  end
endmodule"""
        cases = []
        for index, lanes in (("{1'b0,z[0]}", (0, 1)), ("{z[0],1'b0}", (0, 2)), ("{z[0],1'b1}", (1, 3))):
            controls = {(0, i ^ 2, "control") for i in lanes}
            cases.append((f"if (g) x[{index}]=d;",
                          {"d": {(0, i ^ 2, "data") for i in lanes}, "z": controls, "g": controls}))
        for select in ("{g,1'b0} +: 2", "{g,1'b1} -: 2"):
            cases.append((f"x[{select}]=w;",
                          {"w": {(i % 2, i ^ 2, "data") for i in range(4)},
                           "g": {(0, i, "control") for i in range(4)}}))
        for args in ((), ("--extended-checks",)):
            for writes, mapping in cases:
                with self.subTest(writes=writes, args=args):
                    _, net = self.run_case(rtl.replace("WRITES", writes), *args)
                    self.check_q_pins(net, {"p": {(i, i ^ 2, "data") for i in range(4)}, **mapping})

    def test_blocking_index_snapshot_carries_local_control_sources(self):
        rtl = """module top(input logic a,b,input logic [3:0] src,input logic g_i,d_i,
           input logic [1:0] addr, input logic [1:0] payload, output logic [3:0] q);
  logic [3:0] p, x; logic g, d; logic [1:0] z, w, sel;
  always_ff @(posedge a) begin p<=src; g<=g_i; d<=d_i; z<=addr; w<=payload; end
  always_ff @(posedge b) begin
    x=p;
    WRITES
    x={x[1:0],x[3:2]};
    q<=x;
  end
endmodule"""
        data = {(0, i, "data") for i in range(4)}
        controls = {(0, i, "control") for i in range(4)}
        high = {(1, i, "control") for i in range(4)}
        both = {"z": high | controls, "d": data}
        cases = [
            ("x[z]=d;", both),
            ("sel=z; x[sel]=d;", both),
            ("sel=z; x[sel]=d; sel='0;", both),
            ("sel=z; sel={sel[0],sel[1]}; x[sel]=d;", both),
            ("sel=z; if (g) sel='0; x[sel]=d;", {**both, "g": controls}),
            ("sel=z; sel[0]=g; x[sel]=d;", {"z": high, "g": controls, "d": data}),
            ("sel=z; x[sel[0]]=d;", {"z": {(0, i, "control") for i in (2, 3)},
                                     "d": {(0, i, "data") for i in (2, 3)}}),
            ("sel=z; x[{sel[1],1'b0}+:2]=w;", {"z": high, "w": {(i % 2, i, "data") for i in range(4)}}),
        ]
        for args in ((), ("--extended-checks",)):
            for writes, mapping in cases:
                with self.subTest(writes=writes, args=args):
                    _, net = self.run_case(rtl.replace("WRITES", writes), *args)
                    self.check_q_pins(net, {"p": {(i, i ^ 2, "data") for i in range(4)}, **mapping})

    def test_blocking_known_address_survives_only_definite_assignments(self):
        rtl = """module top(input logic a,b,input logic [3:0] src,input logic g_i,d_i,
           input logic [1:0] addr, input logic [1:0] payload, output logic [3:0] q);
  logic [3:0] p, x; logic g, d; logic [1:0] z, w, sel;
  always_ff @(posedge a) begin p<=src; g<=g_i; d<=d_i; z<=addr; w<=payload; end
  always_ff @(posedge b) begin
    x=p;
    WRITES
    x={x[1:0],x[3:2]};
    q<=x;
  end
endmodule"""
        data = {(0, i, "data") for i in range(4)}
        controls = {(0, i, "control") for i in range(4)}
        narrow = {"z": {(0, i, "control") for i in (2, 3)}, "d": {(0, i, "data") for i in (2, 3)}}
        cases = [
            ("sel={1'b0,z[0]}; x[sel]=d;", narrow),
            ("sel=z; sel[1]=1'b0; x[sel]=d;", narrow),
            ("sel={1'b0,z[0]}; x[sel]=d; sel[1]=g;", narrow),
            ("sel={1'b0,z[0]}; if (g) x[sel]=d;", {**narrow, "g": narrow["z"]}),
            ("sel={1'b0,z[0]}; if (g) sel[1]=1'b1; x[sel]=d;",
             {"z": controls, "g": controls, "d": data}),
            ("sel={1'b0,z[0]}; sel[g]=d; x[sel]=w[0];",
             {"z": controls, "g": controls, "d": controls, "w": data}),
            ("sel={1'bx,z[0]}; x[sel]=d;", {"z": controls, "d": data}),
            ("sel=2'b11; if (g) x[sel]=d;", {"g": {(0, 1, "control")}, "d": {(0, 1, "data")}}),
        ]
        for args in ((), ("--extended-checks",)):
            for writes, mapping in cases:
                with self.subTest(writes=writes, args=args):
                    _, net = self.run_case(rtl.replace("WRITES", writes), *args)
                    self.check_q_pins(net, {"p": {(i, i ^ 2, "data") for i in range(4)}, **mapping})

    def test_blocking_known_address_hides_only_the_literal_target(self):
        rtl = """module top(input logic a,b,input logic [3:0] src,input logic g_i,d_i,
           input logic [1:0] addr, input logic [1:0] payload, output logic [3:0] q);
  logic [3:0] p, x; logic g, d; logic [1:0] z, w, sel;
  always_ff @(posedge a) begin p<=src; g<=g_i; d<=d_i; z<=addr; w<=payload; end
  always_ff @(posedge b) begin
    x=p;
    sel=2'b11; x[sel]=d;
    x={x[1:0],x[3:2]};
    q<=x;
  end
endmodule"""
        for decl in ("[3:0]", "[0:3]"):
            replaced = 3 if decl == "[3:0]" else 0
            with self.subTest(decl=decl):
                _, net = self.run_case(rtl.replace("logic [3:0] p, x;", f"logic [3:0] p; logic {decl} x;")
                                       .replace("{x[1:0],x[3:2]}", "x"))
                self.check_q_pins(net, {"p": {(i, i, "data") for i in range(4) if i != replaced},
                                        "d": {(0, replaced, "data")}})

    def test_word_lookup_keeps_matching_columns(self):
        for name, rtl, pins in selected_words():
            if not name.startswith("lookup_"):
                continue
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = self.run_case(rtl, *args)
                    self.check_q_pins(net, pins)
                    self.assertCountEqual([r["source"] for r in rows if r["dest"] == "top.q"
                                           and r["rule"] == "Ac_cdc01" and r["category"] != "INFO"],
                                          ["top.words", "top.addr_q"])

    def test_register_readback_copies_shared_fields_before_private_writes(self):
        self.check_register_pins(check_snapshot)

    def test_spi_filter_columns_follow_the_opcode_window(self):
        self.check_register_pins(check_filter)

    def check_register_pins(self, reference):
        widths = {"top." + name: n for name, n in (reference.SOURCES | reference.SINKS).items()}
        for name, rtl, pins in reference.cases():
            truth = {("top." + s, "top." + d): p for (s, d), p in pins.items()}
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = self.run_case(rtl, *args)
                    self.assertEqual(measure(net, widths, truth, roles=True)["differences"], [])
                    actual = [(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"
                              and r["category"] == "VIOLATION"]
                    self.assertCountEqual(actual, [pair for pair, active in truth.items() if active])

    def test_masked_indexed_writes_match_mapped_pins(self):
        for split in (False, True):
            for name, rtl, pins in indexed_writes(split=split, view="mapped"):
                with self.subTest(name=name, split=split):
                    rows, net = self.run_case(rtl)
                    self.check_q_pins(net, pins)
                    self.assertCountEqual([r["source"] for r in rows if r["dest"] == "top.q"
                                           and r["rule"] == "Ac_cdc01" and r["category"] != "INFO"],
                                          ["top." + src for src, lanes in pins.items() if lanes])

    def test_only_a_later_fixed_write_can_remove_a_scheduled_column(self):
        for guard in ("", "if (enable) "):
            for bounds, index in (("3:0", 1), ("0:3", 2)):
                for lhs in ("q[(addr & 2'b10) +: 2]", "q"):
                    fixed = lhs == "q"
                    count = 4 if fixed else 2
                    rtl = f"""module top(input logic ca, cb, e, x, input logic [1:0] a, input logic [3:0] d,
           output logic [{bounds}] q);
    logic [1:0] addr;
    logic [3:0] payload;
    logic enable, final_bit;
    always_ff @(posedge ca) begin addr <= a; payload <= d; enable <= e; final_bit <= x; end
    always_ff @(posedge cb) begin
        {lhs} <= payload[{count - 1}:0];
        {guard}q[{index}] <= final_bit;
    end
endmodule"""
                    with self.subTest(guard=guard, bounds=bounds, lhs=lhs):
                        columns = set(range(4)) if guard else {0, 2, 3}
                        _, net = self.run_case(rtl, "--extended-checks")
                        self.check_q_pins(net, {
                            "addr": set() if fixed else {(1, j, "control") for j in columns},
                            "payload": {(j % count, j, "data") for j in columns},
                            "final_bit": {(0, 1, "data")},
                            "enable": {(0, 1, "control")} if guard else set(),
                        })

    def test_part_select_reads_keep_columns_in_both_declaration_orders(self):
        for bounds in ("3:0", "0:3"):
            for select in ("(addr & 2'b10) +: 2", "(addr | 2'b01) -: 2"):
                rtl = f"""module top(input logic ca, cb, input logic [1:0] a, input logic [3:0] p, output logic [1:0] q);
    logic [1:0] addr;
    logic [{bounds}] payload;
    always_ff @(posedge ca) begin addr <= a; payload <= p; end
    always_ff @(posedge cb) q <= payload[{select}];
endmodule"""
                with self.subTest(bounds=bounds, select=select):
                    _, net = self.run_case(rtl, "--extended-checks")
                    self.check_q_pins(net, {
                        "addr": {(1, j, "control") for j in range(2)},
                        "payload": {(i, i % 2, "data") for i in range(4)},
                    })

    def test_part_select_reads_follow_slang_mux_inputs_in_both_register_layouts(self):
        for split in (False, True):
            for name, rtl, pins in indexed_reads(split=split, view="slang"):
                for args in ((), ("--extended-checks",)):
                    with self.subTest(name=name, split=split, args=args):
                        rows, net = self.run_case(rtl, *args)
                        self.check_q_pins(net, pins)
                        self.assertCountEqual([r["source"] for r in rows if r["dest"] == "top.q"
                                               and r["rule"] == "Ac_cdc01" and r["category"] == "VIOLATION"],
                                              ["top." + src for src, lanes in pins.items() if lanes])

    def test_part_select_reads_cannot_drop_inputs_on_a_partial_window(self):
        for select in ("{addr[1],addr[0],1'b1} +: 2", "{addr[1],addr[0],1'b0} -: 2"):
            rtl = f"""module top(input logic ca, cb, input logic [1:0] a, input logic [7:0] p, output logic [1:0] q);
    logic [1:0] addr;
    logic [7:0] payload;
    always_ff @(posedge ca) begin addr <= a; payload <= p; end
    always_ff @(posedge cb) q <= payload[{select}];
endmodule"""
            with self.subTest(select=select):
                _, net = self.run_case(rtl, "--extended-checks")
                self.check_q_pins(net, {
                    "addr": {(i, j, "control") for i in range(2) for j in range(2)},
                    "payload": {(i, j, "data") for i in range(8) for j in range(2)},
                })

    def test_guarded_padding_keeps_prior_and_competing_controls(self):
        for name, rtl, pins in padded_writes():
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = self.run_case(rtl, *args)
                    self.check_q_pins(net, pins)
                    self.assertCountEqual([r["source"] for r in rows if r["dest"] == "top.q"
                                           and r["rule"] == "Ac_cdc01" and r["category"] != "INFO"],
                                          ["top." + src for src, lanes in pins.items() if lanes])

    def test_snapshot_before_an_indexed_overwrite_uses_only_prior_columns(self):
        examples = {name: (rtl, pins) for name, rtl, pins in padded_writes()}
        for name, expected, statement in (
            ("last_bit", "zero_flip", "words[1][2] = prior;"),
            ("last_word", "zero_match", "words[0] = {4{prior}};"),
        ):
            with self.subTest(name=name):
                rtl, _ = examples[name]
                rtl = rtl.replace("always_comb", "logic [7:0] snap; always_comb")
                rtl = rtl.replace(statement, "snap = words; " + statement).replace("q <= words;", "q <= snap;")
                rows, net = self.run_case(rtl)
                self.check_q_pins(net, examples[expected][1])
                self.assertFalse(any(r["source"] == "top.prior" for r in rows))

    def test_padding_only_read_needs_a_real_default_to_remove_the_crossing(self):
        rtl = next(rtl for name, rtl, _ in padded_writes() if name == "guard")
        rtl = rtl.replace("q <= words;", "q <= {8{words[0][3]}};")
        for init in ("'0", "'1", "'x"):
            with self.subTest(init=init):
                rows, net = self.run_case(rtl.replace("words = '0;", f"words = {init};"))
                expected = set() if init == "'0" else {"top.idx", "top.en"}
                self.assertEqual({net["nodes"][a]["name"] for a, *_ in net["edges"]}, expected)
                self.assertCountEqual([(r["source"], r["category"]) for r in rows if r["dest"] == "top.q"
                                       and r["rule"] == "Ac_cdc01"], [(s, "VIOLATION") for s in expected])

    def test_word_select_controls_only_columns_that_can_change(self):
        for name, rtl, pins in selected_words():
            if not name.startswith("flags_"):
                continue
            width = int(name[-1])
            all_bits = {(i, j, "control") for i in range(width) for j in range(8 * (1 << width))}
            for default in ("'0", "'1", "'x", None):
                init = f"words = {default};" if default else ""
                reference = pins if default == "'0" else dict(pins, select_q=all_bits)
                for args in ((), ("--extended-checks",)):
                    with self.subTest(name=name, default=default, args=args):
                        rows, net = self.run_case(rtl.replace("words = '0;", init), *args)
                        self.check_q_pins(net, reference)
                        self.assertCountEqual([r["source"] for r in rows if r["dest"] == "top.q"
                                               and r["rule"] == "Ac_cdc01" and r["category"] != "INFO"],
                                              ["top.select_q", "top.value_q"])

    def test_byte_loop_keeps_the_selected_payload_and_mask_bits(self):
        for name, rtl, pins in selected_words():
            if name.startswith(("flags_", "lookup_")):
                continue
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = self.run_case(rtl, *args)
                    self.check_q_pins(net, pins)
                    # The read_guard data pin is present even when both Boolean
                    # enables cannot be true in the same settled evaluation.
                    warnings = [r for r in rows if r["rule"] == "Ac_cdc01"
                                and r["dest"] == "top.q" and r["category"] != "INFO"]
                    self.assertCountEqual([r["source"] for r in warnings], ["top." + src for src in pins])
                    for row in warnings:
                        check = row.get("hold_check") or {}
                        self.assertEqual(bool(check.get("settled_data_independent")), name == "read_guard")
                        if name == "read_guard":
                            self.assertEqual(check["status"], "unproven")

    def test_byte_loop_row_budget_never_installs_a_prefix(self):
        # Two write indices and one read index per driver. 85*16*3 fits
        # in 4096 bindings. One more row requires the whole dependency.
        for n in (85, 86):
            rtl = f"""module top(input logic ca, cb, input logic [6:0] sel, input logic [15:0] din, output logic q);
    logic [6:0] slot;
    logic [15:0] data;
    logic [{n-1}:0][15:0] word;
    always_ff @(posedge ca) begin slot<=sel; data<=din; end
    always_comb begin
        word='0;
        for(int i=0; i<16; i++) word[slot][i]=data[i];
    end
    always_ff @(posedge cb) q<=word[0][0];
endmodule
"""
            with self.subTest(rows=n):
                _, net = self.run_case(rtl)
                self.check_q_pins(net, {
                    "data": {(i, 0, "data") for i in range(1 if n == 85 else 16)},
                    "slot": {(i, 0, "control") for i in range(7)},
                })

    def test_counted_loop_keeps_the_last_pass_or_falls_back_in_full(self):
        # Opposite packed directions and descending iteration. At 257
        # passes even the first row must revert to the conservative cone.
        for size in (2, 256, 257):
            rtl = f"""module top(input logic ca, cb, d, e, output logic q);
    logic a, b;
    always_ff @(posedge ca) begin a <= d; b <= e; end
    wire [{size-1}:0] src = {{{{{size-1}{{b}}}}, a}};
    logic [0:{size-1}] dst;
    always_comb for (int i = {size-1}; i >= 0; i--) dst[i] = src[i];
    always_ff @(posedge cb) q <= dst[0];
endmodule"""
            with self.subTest(size=size):
                rows, net = self.run_case(rtl)
                sources = {net["nodes"][a]["name"] for a, *_ in net["edges"]}
                self.assertEqual(sources, {"top.a", "top.b"} if size > 256 else {"top.a"})
                self.assertIn("top.a", {r["source"] for r in rows if r["category"] == "VIOLATION"})

    def test_runtime_loop_select_keeps_both_lanes_and_the_selector(self):
        rtl = """module top(input logic ca, cb, d, e, sel, output logic q);
    logic a, b, s;
    always_ff @(posedge ca) begin a <= d; b <= e; s <= sel; end
    wire [1:0] src = {b,a};
    logic [1:0] dst;
    always_comb for (int i = 0; i < 2; i++) dst[i] = src[i ^ s];
    always_ff @(posedge cb) q <= dst[0];
endmodule"""
        self.check_projection("runtime", rtl, {"a": "data", "b": "data", "s": "control"}, "top.q")

    def test_dynamic_indices_do_not_mix_struct_members(self):
        for name, rtl, labels in page_cases():
            self.check_projection(name, rtl, labels, "top.first_q")

    def test_indexed_writes_only_reach_the_selected_field(self):
        for name, rtl, labels in page_writes():
            self.check_projection(name, rtl, labels, "top.first_q")

    def test_dynamic_row_budget_counts_the_product_of_dimensions(self):
        for columns in (16, 17):
            # Each candidate record carries the same launch data in both
            # cases. Beyond the projection budget keep a conservative cone.
            rtl = f"""module top(input logic ca, cb, d, c, input logic [4:0] x, y, output logic q);
    logic a, b;
    logic [4:0] i, j;
    always_ff @(posedge ca) begin i <= x; j <= y; a <= d; b <= c; end
    typedef struct packed {{logic unused, keep;}} rec;
    wire rec [15:0][{columns-1}:0] rows = {{{16*columns}{{b,a}}}};
    always_ff @(posedge cb) q <= rows[i][j].keep;
endmodule"""
            with self.subTest(columns=columns):
                _, net = self.run_case(rtl)
                found = {net["nodes"][a]["name"] for a, *_ in net["edges"]}
                expected = {"top.a", "top.i", "top.j"}
                if columns > 16:
                    expected.add("top.b")
                self.assertEqual(found, expected)

    def test_guard_intervals_can_join_only_adjacent_output_bits(self):
        base = (CASES / "pages/guards.sv").read_text()
        sparse = base.replace("[addr] = {2{data[j]}}", "[addr][0] = data[j]")
        for rtl, partial in ((base, False), (sparse, True)):
            with self.subTest(sparse=partial):
                rows, net = self.run_case(rtl)
                self.assertFalse(rows)
                nodes = net["nodes"]
                receiver, = [n for n in nodes if n["name"] == "top.q"]
                self.assertEqual(receiver.get("trace_issues", []),
                                 [{"kind": "origin_limit", "limit": 4096}] if partial else [])
                expected = {"top.addr", "top.data"} | {f"top.g[{i}].valid" for i in range(18)}
                self.assertCountEqual((nodes[e[0]]["name"] for e in net["edges"]), expected)
                for i, (a, b, flags, *path) in enumerate(net["edges"]):
                    self.assertTrue(path)
                    self.assertEqual(nodes[b]["name"], "top.q")
                    self.assertEqual(bool(flags & 64), partial)
                    self.assertEqual(bool(flags & 16), nodes[a]["name"] != "top.data")
                    bits = net["bit_maps"][net["edge_bits"][i]]
                    if partial:
                        lo, hi = bits["primary"]["dest"]
                        self.assertEqual((lo % 2, hi - lo), (0, 1))
                    elif nodes[a]["name"] == "top.data":
                        self.assertEqual(bits["count"], 256)

    def test_masked_parity_retains_all_live_bits_and_drops_fully_blocked_sources(self):
        for name, rtl, labels in parity_cases():
            with self.subTest(name=name):
                rows, net = self.run_case(rtl, "--extended-checks")
                expected = {"top." + src: pairs for src, pairs in labels.items() if pairs}
                self.assertCountEqual([(r["source"], r["dest"], r["category"]) for r in rows
                                       if r["rule"] == "Ac_cdc01"],
                                      [(src, "top.q", "VIOLATION") for src in expected])
                self.assertFalse([r for r in rows if r["rule"] == "Setup_trace"])
                for (a, b, flags, *steps), ref in zip(net["edges"], net["edge_bits"], strict=True):
                    self.assertTrue(steps)
                    self.assertFalse(flags & (16 | 32 | 64))
                    self.assertEqual(net["nodes"][b]["name"], "top.q")
                    pairs = expected.pop(net["nodes"][a]["name"])
                    bits = net["bit_maps"][ref]
                    self.assertEqual(bits["count"], len(pairs))
                    for key, (i, j) in zip(("primary", "alternate"), pairs):
                        self.assertEqual(bits[key], {"source": [i, i + 1], "dest": [j, j + 1], "kind": "dependency"})
                self.assertFalse(expected)

    def test_large_parity_sampling_must_mark_every_truncated_map(self):
        for name, rtl, labels in parity_pressure():
            with self.subTest(name=name):
                rows, net = self.run_case(rtl, "--extended-checks")
                expected = {"top." + src: len(pairs) for src, pairs in labels.items()}
                self.assertCountEqual([r["source"] for r in rows if r["category"] == "VIOLATION"], expected.keys())
                partial = False
                for (a, b, flags, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
                    self.assertEqual(net["nodes"][b]["name"], "top.q")
                    count = net["bit_maps"][ref]["count"]
                    total = expected.pop(net["nodes"][a]["name"])
                    self.assertTrue(0 < count <= total)
                    if count < total:
                        self.assertTrue(flags & 64)
                        partial = True
                self.assertFalse(expected)
                self.assertEqual(any(r["rule"] == "Setup_trace" for r in rows), partial)

    def test_reduction_folds_overlapping_dependencies_before_the_final_route_limit(self):
        for group in (syndrome_cases, syndrome_pressure):
            for name, rtl, labels in group():
                with self.subTest(name=name):
                    rows, net = self.run_case(rtl, "--extended-checks")
                    expected = {"top." + src: (role, bits) for src, (role, bits) in labels.items() if bits}
                    self.assertCountEqual([r["source"] for r in rows
                                           if r["rule"] == "Ac_cdc01" and r["category"] == "VIOLATION"],
                                          expected.keys())
                    self.assertFalse(any(r["rule"] == "Setup_trace" for r in rows))
                    for (a, b, flags, *steps), ref in zip(net["edges"], net["edge_bits"], strict=True):
                        self.assertTrue(steps)
                        src = net["nodes"][a]["name"]
                        role, positions = expected.pop(src)
                        self.assertEqual(net["nodes"][b]["name"], "top.q")
                        self.assertFalse(flags & 64)
                        self.assertEqual(bool(flags & 16), role == "control")
                        bits = net["bit_maps"][ref]
                        kind = "control" if role == "control" else "aligned" if src == "top.payload" else "dependency"
                        self.assertEqual(bits["primary"]["kind"], kind)
                        self.assertEqual(bits["count"], len(positions))
                        self.assertEqual(set(self.mapping_pins(bits)), {(i, 0, role) for i in positions})
                        for key in ("primary", "alternate"):
                            if key in bits:
                                lo, hi = bits[key]["source"]
                                self.assertIn(lo, positions)
                                self.assertEqual(hi, lo + 1)
                                self.assertEqual(bits[key]["dest"], [0, 1])
                    self.assertFalse(expected)

    def test_reduction_cache_never_changes_a_positional_reader_of_the_same_net(self):
        writes = ["reduced <= ^encoded;", "whole <= encoded;"]
        for order in (writes, writes[::-1]):
            rtl = f"""module top(input logic src_clk, dst_clk, input logic [1:0] x, y,
                                  output logic [3:0] whole, output logic reduced);
                logic [1:0] a, b;
                always_ff @(posedge src_clk) begin a <= x; b <= y; end
                wire [3:0] encoded = {{b, a}};
                always_ff @(posedge dst_clk) begin {' '.join(order)} end
            endmodule"""
            with self.subTest(order=order):
                _, net = self.run_case(rtl)
                observed = []
                for (a, b, _, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
                    item = net["bit_maps"][ref]["primary"]
                    self.assertEqual(item["source"], [0, 2])
                    observed.append((net["nodes"][a]["name"], net["nodes"][b]["name"], item["kind"], item["dest"]))
                self.assertCountEqual(observed, [
                    ("top.a", "top.whole", "aligned", [0, 2]), ("top.b", "top.whole", "aligned", [2, 4]),
                    ("top.a", "top.reduced", "dependency", [0, 1]), ("top.b", "top.reduced", "dependency", [0, 1])])

    def test_settled_fsm_influence_does_not_waive_path_delay_risk(self):
        for name, rtl, labels in fsm_influence_cases():
            for options in ((), ("--extended-checks",)):
                with self.subTest(case=name, options=options):
                    rows, net = self.run_case(rtl, *options)
                    nodes = net["nodes"]
                    self.assertCountEqual([(nodes[a]["name"], nodes[b]["name"]) for a, b, *_ in net["edges"]],
                                          [("top." + src, "top.event_q")
                                           for src, (_, path, _) in labels.items() if path])
                    wanted = {"top." + src: active for src, (clock, path, active) in labels.items()
                              if clock == "src_clk" and path}
                    self.assertCountEqual([r["source"] for r in rows], wanted.keys())
                    for row in rows:
                        check = row["hold_check"]
                        self.assertEqual(row["rule"], "Ac_cdc01")
                        self.assertEqual(row["dest"], "top.event_q")
                        if wanted[row["source"]]:
                            self.assertEqual((row["category"], check["status"]), ("VIOLATION", "violated"))
                            self.assertNotIn("settled_data_independent", check)
                        elif name.startswith("priority_"):
                            self.assertEqual((row["category"], check["status"]), ("INFO", "proven"))
                            self.assertIn("arrive separately", row["rationale"])
                        else:
                            self.assertEqual((row["category"], check["status"]), ("VIOLATION", "unproven"))
                            self.assertTrue(check.get("settled_data_independent"), check)
                            self.assertIn("settled D", check["reason"])
                            self.assertIn("glitch", check["reason"])
                            self.assertIn("arrival", row["recommendation"])
                            self.assertNotIn("search limits", row["recommendation"])
                            self.assertFalse(check["trace"])

        rtl = next(rtl for name, rtl, _ in fsm_influence_cases() if name == "start_lead")
        (row,), _ = self.run_case(rtl, "--data-hold-bdd-nodes", "1")
        self.assertEqual(row["hold_check"]["resource_limit"]["kind"], "bdd_nodes")
        self.assertNotIn("settled_data_independent", row["hold_check"])
        self.assertNotIn("arrival skew", row["recommendation"])

    def test_prefix_budget_counts_only_active_inputs_per_capture(self):
        for suite in (prefix_cases, prefix_pressure):
            for name, rtl, labels in suite():
                with self.subTest(name=name):
                    rows, net = self.run_case(rtl, "--extended-checks", "--data-hold-depth", "1",
                                              "--data-hold-bdd-nodes", "256")
                    expected = {"top." + src: pairs for src, pairs in labels.items() if pairs}
                    self.assertCountEqual([r["source"] for r in rows
                                           if r["rule"] == "Ac_cdc01" and r["category"] == "VIOLATION"],
                                          expected.keys())
                    self.assertFalse(any(r["rule"] == "Setup_trace" for r in rows))
                    for (a, b, flags, *steps), ref in zip(net["edges"], net["edge_bits"], strict=True):
                        self.assertEqual(net["nodes"][b]["name"], "top.q")
                        self.assertTrue(steps)
                        src = net["nodes"][a]["name"]
                        pairs = expected.pop(src)
                        self.assertFalse(flags & 16)
                        bits = net["bit_maps"][ref]
                        self.assertFalse(flags & 64, src)
                        self.assertEqual(bits["count"], len(pairs))
                        self.assertEqual(set(self.mapping_pins(bits)), {(i, j, "data") for i, j in pairs})
                        for key in ("primary", "alternate"):
                            if key not in bits:
                                continue
                            item = bits[key]
                            self.assertEqual(item["kind"], "aligned" if src == "top.extra" else "dependency")
                            lo, hi = item["source"]
                            first, last = item["dest"]
                            self.assertEqual((hi - lo, last - first), (1, 1))
                            self.assertIn((lo, first), pairs)
                    self.assertFalse(expected)

    def check_projection(self, name, rtl, labels, target):
        wanted = {"top." + src: role for src, role in labels.items() if role != "absent"}
        for options in ((), ("--extended-checks",)):
            with self.subTest(name=name, options=options):
                rows, net = self.run_case(rtl, *options)
                nodes = net["nodes"]
                actual = {}
                for a, b, flags, *route in net["edges"]:
                    self.assertEqual(nodes[b]["name"], target)
                    source = nodes[a]["name"]
                    self.assertNotIn(source, actual)
                    actual[source] = ("control" if flags & 16 else "data") if route else "missing"
                    self.assertFalse(flags & (32 | 64))
                self.assertEqual(actual, wanted)
                self.assertCountEqual(
                    [(r["source"], r["dest"], r["category"]) for r in rows if r["rule"] == "Ac_cdc01"],
                    [(source, target, "VIOLATION") for source in wanted])

    def test_incomplete_trace_names_each_cause_and_only_its_affected_inputs(self):
        rtl = (CASES / "limits.sv").read_text()
        for flags in ((), ("--extended-checks",)):
            with self.subTest(flags=flags):
                rows, net = self.run_case(rtl, *flags)
                nodes = {n["name"]: n for n in net["nodes"]}
                setup = [r for r in rows if r["rule"] == "Setup_trace"]
                issues = {"top.feedback_q": [{"kind": "feedback"}],
                          "top.wide_q": [{"kind": "origin_limit", "limit": 4096}]}
                for name, expected in issues.items():
                    n = nodes[name]
                    self.assertEqual(n.get("trace_issues"), expected)
                    site = n["trace_site"]
                    self.assertEqual(site["file"].split("/")[-1], "top.sv")
                    self.assertIn("feedback ^" if "feedback" in name else "spread, tag_q",
                                  rtl.splitlines()[site["line"] - 1])
                self.assertNotIn("trace_issues", nodes["top.clean_q"])
                self.assertNotIn("trace_site", nodes["top.clean_q"])
                self.assertEqual(len(setup), 2 if flags else 0)
                if flags:
                    self.assertEqual(len({r["id"] for r in setup}), 2)
                    self.assertEqual({r["path"][0]: r["trace_issues"] for r in setup}, issues)
                    self.assertTrue(all(len(r["path"]) == 1 and r["category"] == "INFO" for r in setup))
                    self.assertTrue(any("4096" in r["rationale"] for r in setup))
                    self.assertTrue(any("feedback" in r["rationale"] for r in setup))
                self.assertEqual(len([r for r in rows if r["category"] == "VIOLATION"]), 4)

    def test_projection_charges_only_distinct_surviving_dependencies(self):
        rtl = (CASES / "project.sv").read_text()
        expected = {("top.tag_q" if bit == "t" else "top.word_q", "top." + name)
                    for name, bits in projection_labels() for bit in set().union(*bits)}
        for flags in ((), ("--extended-checks",)):
            with self.subTest(flags=flags):
                rows, net = self.run_case(rtl, *flags)
                self.assertEqual({(r["source"], r["dest"]) for r in rows if r["category"] == "VIOLATION"}, expected)
                nodes = net["nodes"]
                traced = {(nodes[a]["name"], nodes[b]["name"])
                          for a, b, flags_, *route in net["edges"] if route and not flags_ & 64}
                self.assertEqual(traced, expected)
                self.assertFalse([r for r in rows if r["rule"] == "Setup_trace"])

    def test_projection_does_not_credit_an_unrelated_second_stage(self):
        for rtl, label, lane in captures():
            with self.subTest(label=label, lane=lane):
                rows, _ = self.run_case(rtl)
                crossing, = [r for r in rows if r["source"] == "top.tag_q"]
                expected = ("INFO", "two_ff") if label == "tag" else ("VIOLATION", "none")
                self.assertEqual((crossing["category"], crossing["sync_type"]), expected)

    def test_selected_lanes_need_a_shared_interval_or_complete_control_coverage(self):
        for form, width, n, rtl in sampled_selects():
            split = form in ("mixed", "sliced")
            for args in ((), ("--extended-checks",)):
                with self.subTest(form=form, n=n, args=args):
                    rows, net = self.run_case(rtl, *args)
                    expected = {("top." + a, "top." + b) for a in ("src", "tag")
                                for b in ("wide", "seen", "guarded")}
                    self.assertCountEqual([(r["source"], r["dest"]) for r in rows
                                           if r["category"] == "VIOLATION"], expected)
                    for (a, b, flags, *steps), ref in zip(net["edges"], net["edge_bits"], strict=True):
                        src, dst = net["nodes"][a]["name"], net["nodes"][b]
                        expected.remove((src, dst["name"]))
                        self.assertTrue(steps)
                        self.assertEqual(bool(dst.get("trace_issues")), n >= 32)
                        bits = net["bit_maps"][ref]
                        wide = dst["name"] == "top.wide"
                        varies = split and src == "top.src"
                        limited = n >= 32 and (varies or (wide and not split))
                        control = dst["name"] == "top.guarded"
                        if control and varies and n == 33:
                            # The last 128 bits restore all three select pins.
                            self.assertEqual(bits["count"], width)
                            self.assertEqual(bits["primary"]["kind"], "control")
                            limited = False
                        self.assertEqual(bool(flags & 64), limited, (src, dst["name"]))
                        if wide:
                            continue
                        self.assertEqual(bool(flags & 16), control)
                        if not varies:
                            self.assertEqual(bits["count"], 1)
                            self.assertEqual(bits["primary"], {
                                "kind": "control" if control else "dependency",
                                "source": [0, width if src == "top.src" else 1], "dest": [0, 1]})
                        else:
                            self.assertEqual(bits["count"], 2 if n == 32 else 3)
                            if n == 32:
                                self.assertEqual([bits[k]["source"] for k in ("primary", "alternate")],
                                                 [[0, 1], [2, 3]])
                    self.assertFalse(expected)

    def test_complete_control_pin_coverage_survives_a_selector_cut(self):
        for name, rtl, pins in control_selectors():
            with self.subTest(name=name):
                rows, net = self.run_case(rtl, "--extended-checks")
                expected = {pair for pair, roles in pins.items() if roles}
                asynchronous = {(f"top.{a}", f"top.{b}") for a, b in expected if not a.startswith("rows[")}
                self.assertCountEqual([(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"],
                                      asynchronous)
                sampled = int(name.split("_")[-1]) > 4096
                self.assertEqual(any(r["rule"] == "Setup_trace" for r in rows), sampled)
                for (a, b, flags, *_), index in zip(net["edges"], net["edge_bits"], strict=True):
                    src, dst = (net["nodes"][k]["name"].removeprefix("top.") for k in (a, b))
                    expected.remove((src, dst))
                    if src.startswith("rows["):
                        continue
                    with self.subTest(src=src, dst=dst):
                        # The 4,097-bit selector loses src[1] -> hole[0] only.
                        # The extra row at 4,225 supplies that exact pair again.
                        partial = sampled and (src == "tag_q" or src == "src" and (
                            name.startswith("sparse_") or dst in ("mixed", "updated")
                            or (name == "roles_4097" and dst == "hole")))
                        self.assertEqual(bool(flags & 64), partial)
                        if not partial and all(role == "control" for _, _, role in pins[src, dst]):
                            self.assertEqual(net["bit_maps"][index]["primary"]["kind"], "control")
                        if sampled and src == "src" and dst != "last_wins":
                            self.assertEqual(net["nodes"][b]["trace_issues"],
                                             [{"kind": "origin_limit", "limit": 4096}])
                self.assertFalse(expected)

    def test_small_sources_keep_their_own_data_and_control_routes(self):
        for name, rtl, pins in grouped_reads():
            labels = grouped_pins(pins)
            sampled = not name.endswith("_4096")
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = self.run_case(rtl, *args)
                    expected = {(f"top.{s}", f"top.{d}") for s in labels for d in ("q", "replay")}
                    self.assertCountEqual([(r["source"], r["dest"]) for r in rows
                                           if r["category"] == "VIOLATION"], expected)
                    self.assertEqual(any(r["rule"] == "Setup_trace" for r in rows), bool(args) and sampled)
                    for (a, b, flags, *path), ref in zip(net["edges"], net["edge_bits"], strict=True):
                        src, dst = net["nodes"][a], net["nodes"][b]
                        expected.remove((src["name"], dst["name"]))
                        self.assertTrue(path)
                        self.assertEqual(self.path_names(net, path[0])[-1], dst["name"])
                        s = src["name"].removeprefix("top.")
                        self.assertEqual(dst.get("trace_issues", []),
                                         [{"kind": "origin_limit", "limit": 4096}] if sampled else [])
                        actual = set(self.mapping_pins(net["bit_maps"][ref]))
                        roles = {r for _, _, r in labels[s]}
                        self.assertEqual(flags & 48, 32 if len(roles) == 2 else 16 if "control" in roles else 0)
                        self.assertTrue(actual and actual <= labels[s], s)
                        self.assertEqual(bool(flags & 64), actual != labels[s], s)
                        if s != "payload" or not sampled:
                            self.assertEqual(actual, labels[s], s)
                    self.assertFalse(expected)

    def test_sampled_bus_keeps_complete_tag_routes_per_pair(self):
        for mode, n, rtl, lo, repeat in sampled_pairs():
            for args in ((), ("--extended-checks",)):
                with self.subTest(position=mode, n=n, repeat=repeat, args=args):
                    rows, net = self.run_case(rtl, *args)
                    sources = ("top.tag", "top.word_q")
                    dests = ("top.first_q", "top.second_q")
                    expected = {(a, b) for a in sources for b in dests}
                    self.assertCountEqual([(r["source"], r["dest"]) for r in rows
                                           if r["category"] == "VIOLATION"], expected)
                    self.assertEqual(any(r["rule"] == "Setup_trace" for r in rows), bool(args))
                    for (a, b, flags, *steps), ref in zip(net["edges"], net["edge_bits"], strict=True):
                        src, dst = net["nodes"][a], net["nodes"][b]
                        expected.remove((src["name"], dst["name"]))
                        self.assertEqual(dst["trace_issues"], [{"kind": "origin_limit", "limit": 4096}])
                        self.assertTrue(steps)
                        bits = net["bit_maps"][ref]
                        total = (1 if repeat else n) if src["name"] == "top.tag" else 4096
                        self.assertTrue(0 < bits["count"] <= total)
                        self.assertEqual(bool(flags & 64), bits["count"] < total)
                        if src["name"] == "top.tag":
                            self.assertEqual(bits["count"], total)
                            if repeat and n > 1:
                                self.assertEqual(bits["primary"], {"source": [0, 1], "dest": [lo, lo + n],
                                                                   "kind": "broadcast"})
                                continue
                            for key in ("primary", "alternate"):
                                if key in bits:
                                    lane = bits[key]
                                    self.assertEqual(lane["source"], [0, 1])
                                    self.assertIn(lane["dest"], [[i, i + 1] for i in range(lo, lo + n)])
                    self.assertFalse(expected)

    def test_saturated_lane_examples_are_independent_of_ff_allocation_order(self):
        spread = "yyxx" * 1024
        pins = spread + "z" + spread
        first = None
        for rtl in declaration_orders():
            _, net = self.run_case(rtl)
            routes = {}
            for edge, ref in zip(net["edges"], net["edge_bits"], strict=True):
                src = net["nodes"][edge[0]]["name"]
                self.assertIsNotNone(ref, src)
                routes[src] = (edge[2], net["bit_maps"][ref])
            self.assertEqual(set(routes), {"top.x", "top.y", "top.z"})
            for src, (flags, item) in routes.items():
                expected = {(0, j, "data") for j, s in enumerate(pins) if s == src[-1]}
                actual = set(self.mapping_pins(item))
                self.assertTrue(actual and actual <= expected, src)
                self.assertEqual(bool(flags & 64), actual != expected, src)
                self.assertEqual(bool(flags & 64), src != "top.z", src)
            if first is None:
                first = routes
            self.assertEqual(routes, first)

    def test_live_data_and_select_survive_masked_siblings_at_the_route_limit(self):
        for rtl, n, data, select in roles():
            with self.subTest(n=n, data=data, select=select):
                rows, net = self.run_case(rtl)
                self.assertEqual(any(r["category"] == "VIOLATION" for r in rows), data or select)
                got = set()
                for edge, ref in zip(net["edges"], net["edge_bits"], strict=True):
                    if net["nodes"][edge[0]]["name"] != "top.tag_q" or ref is None:
                        continue
                    self.assertGreater(len(edge), 3)
                    mapping = net["bit_maps"][ref]
                    for key in ("primary", "alternate"):
                        if key in mapping:
                            bit = mapping[key]
                            self.assertEqual(bit["source"], [0, 1])
                            got.add((bit["kind"], *bit["dest"]))
                low = n * 128
                expected = set()
                if data:
                    expected.add(("aligned", low + 1, low + 2))
                if select:
                    expected.add(("control", low + 2, low + 3))
                self.assertEqual(got, expected)

    def test_a_mask_on_one_write_cannot_exclude_an_untraced_source_on_another(self):
        for rtl, first in crowded_mask():
            with self.subTest(live_first=first):
                rows, net = self.run_case(rtl)
                crossing, = [r for r in rows if r["source"] == "top.tag_q"]
                self.assertEqual((crossing["category"], crossing["dest"]), ("VIOLATION", "top.first_q"))
                self.assertTrue(any(net["nodes"][a]["name"] == "top.tag_q" for a, *_ in net["edges"]))

    def test_unmapped_input_requires_proof_of_the_actual_copy(self):
        for rtl, copies in distinct():
            with self.subTest(copies=copies):
                rows, net = self.run_case(rtl)
                crossing, = [r for r in rows if r["source"] == "top.tag_q"]
                expected = ("INFO", "two_ff") if copies else ("VIOLATION", "none")
                self.assertEqual((crossing["category"], crossing["sync_type"]), expected)
                self.assertIn("first-stage bit offset 0", crossing["rationale"])
                if not copies:
                    self.assertIn("different bit", crossing["rationale"])
                # There were too many distinct FFs to retain every source.
                self.assertTrue(all(f & 64 for _, b, f, *_ in net["edges"]
                                    if net["nodes"][b]["name"] == "top.first_q"))
                first, = [node for node in net["nodes"] if node["name"] == "top.first_q"]
                self.assertEqual(first["trace_issues"], [{"kind": "origin_limit", "limit": 4096}])

    def test_wide_pad_mux_checks_every_output_clock_set(self):
        expected = {f"top.{name}[{i}]": {"top.held"} | {f"top.g[{k}].q_{clk}" for k, clk in drivers.items()}
                    for name, i, drivers in pads() if len(set(drivers.values())) > 1}
        rows, _ = self.run_case((CASES / "pads.sv").read_text(), "--extended-checks")
        ports = [r for r in rows if r["rule"] == "Port_output"]
        self.assertEqual({r["dest"] for r in ports}, set(expected))
        self.assertEqual(len(ports), len(expected))
        for r in ports:
            self.assertEqual(set(r["path"]), expected[r["dest"]])
        self.assertFalse([r for r in rows if r["rule"] == "Setup_trace"])

    def test_ordered_updates_keep_their_inputs_and_external_cycles(self):
        with (CASES / "accum.csv").open() as stream:
            labels = list(csv.DictReader(stream))
        for design in sorted({r["design"] for r in labels}):
            group = [r for r in labels if r["design"] == design]
            pairs = {("top." + bit.split("[")[0], "top." + r["destination"])
                     for r in group for bit in r["source_bits"].split()}
            cycles = {"top." + r["destination"] for r in group if r["feedback"] == "1"}
            for flags in ((), ("--extended-checks",)):
                with self.subTest(design=design, flags=flags):
                    rows, net = self.run_case((CASES / f"{design}.sv").read_text(), *flags)
                    nodes = net["nodes"]
                    self.assertEqual({(nodes[e[0]]["name"], nodes[e[1]]["name"]) for e in net["edges"]}, pairs)
                    self.assertEqual({n["name"] for n in nodes if n.get("trace_issues")}, cycles)
                    self.assertEqual({nodes[e[1]]["name"] for e in net["edges"] if e[2] & 64}, cycles)
                    setup = [r for r in rows if r["rule"] == "Setup_trace"]
                    self.assertEqual({ff for r in setup for ff in r["path"]}, cycles if flags else set())
                    for r in setup:
                        self.assertEqual(r["trace_issues"], [{"kind": "feedback"}])

    def test_other_launches_and_duplicate_assignments_are_not_extra_readers(self):
        for expr in ("{f[4:2],f[2:0]}", "{f[4],f[3],f[2],f[2],f[1],f[0]}"):
            rtl = (CASES / "fanout.sv").read_text().replace("{f[4:2],f[2:0]}", expr)
            with self.subTest(readers=expr):
                rows, _ = self.run_case(rtl, "--extended-checks")
                actual = {r["source"]: (r["rule"], r["category"]) for r in rows if r["dest"] == "top.f"}
                self.assertEqual(actual, {"top.s": ("Ac_cdc03", "CAUTION"), "top.t": ("Ac_cdc05", "VIOLATION")})
                self.assertIn("chains=4", next(r["rationale"] for r in rows if r["source"] == "top.s"))
        for i in range(4):
            first = "{" + ",".join("s" if j == i else "x" for j in reversed(range(4))) + "}"
            rtl = f"""
                module top(input logic a,b,en,d,x,output logic [3:0] q);
                    logic s;
                    logic [3:0] f;
                    always_ff @(posedge a) s <= d;
                    always_ff @(posedge b) begin
                        f <= {first};
                        if (en) q <= f; else q <= {{f[3:1], f[0]}};
                    end
                endmodule
            """
            with self.subTest(lane=i):
                rows, _ = self.run_case(rtl, "--extended-checks")
                row, = [r for r in rows if r["source"] == "top.s" and r["dest"] == "top.f"]
                self.assertEqual((row["category"], row["sync_type"]), ("INFO", "two_ff"))

    def test_each_mixed_reader_is_qualified_at_the_launched_bit(self):
        expected = {"mixed": ("Ac_cdc01", "VIOLATION", "none"),
                    "copy": ("Ac_cdc01", "INFO", "two_ff"),
                    "tap": ("Ac_cdc05", "VIOLATION", "two_ff")}
        for name, rtl, role in readers():
            with self.subTest(name=name, role=role):
                rows, _ = self.run_case(rtl)
                row, = [r for r in rows if r["source"] == "top.s" and r["dest"] == "top.f"]
                self.assertEqual((row["rule"], row["category"], row["sync_type"]), expected[role])
                _, lane, lo, _, _ = name.split("_")
                evidence = {"reader": "top.q", "first_offset": int(lane), "reader_offset": int(lane),
                            "kind": "shared" if role == "mixed" else "copy"}
                if role == "mixed":
                    evidence["other_first_offset"] = int(lo)
                if role == "tap":
                    evidence["other_reader_offset"] = int(lo) + 1
                self.assertEqual(row.get("stage_read"), evidence)
                self.assertIn("top.q", row["rationale"])
                self.assertNotIn("coherent bus", row["rationale"])
                self.assertNotIn("multi-bit CDC scheme", row.get("recommendation", ""))

    def test_a_replacement_value_or_enable_is_not_an_identity_copy(self):
        for other in ("~f[0]", "f[1]", "1'b0", "d", "f[0] & x", "f[0] | x", "q[0]", "f[en]", "f[0] ^ f[2]"):
            rtl = f"""
                module top(input logic a,b,en,d,x,output logic [3:0] q);
                    logic s;
                    logic [3:0] f;
                    always_ff @(posedge a) s <= d;
                    always_ff @(posedge b) begin
                        f <= {{x,x,x,s}};
                        if (en) q <= f; else q <= {{{{3{{f[1]}}}},{other}}};
                    end
                endmodule
            """
            with self.subTest(other=other):
                rows, _ = self.run_case(rtl, "--extended-checks")
                row, = [r for r in rows if r["source"] == "top.s" and r["dest"] == "top.f"]
                self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))

    def test_same_source_at_different_broadcast_offsets_is_not_a_mux(self):
        for word, part in (("{{3{f[0]}},f[3]}", "{2{f[0]}}"),
                           ("{f[0],f[0],f[0],f[3]}", "{f[0],f[0]}")):
            rtl = f"""
                module top(input logic a,b,en,d,x,output logic [3:0] q);
                    logic s;
                    logic [3:0] f;
                    always_ff @(posedge a) s <= d;
                    always_ff @(posedge b) begin
                        f <= {{s,x,x,x}};
                        q <= {word};
                        if (en) q[3:2] <= {part};
                    end
                endmodule
            """
            with self.subTest(word=word):
                rows, _ = self.run_case(rtl, "--extended-checks")
                row, = [r for r in rows if r["source"] == "top.s" and r["dest"] == "top.f"]
                self.assertEqual((row["category"], row["sync_type"]), ("INFO", "two_ff"))

    def test_extra_synchronizer_stages_must_copy_every_lane(self):
        for name, rtl, _, depth in stages():
            with self.subTest(name=name):
                for flags in ((), ("--extended-checks",)):
                    rows, _ = self.run_case(rtl, "--sync-stages", "3", *flags)
                    row, = [r for r in rows if r["source"] == "top.launch_q" and r["dest"] == "top.first_q"]
                    self.assertEqual(row["sync_stages"], depth)
                    self.assertEqual(row["sync_type"], "three_ff" if depth == 3 else "two_ff")
                    self.assertEqual(row["category"], "CAUTION" if depth == 3 else "VIOLATION")

    def test_replication_keeps_each_launch_and_its_actual_first_stage_consumers(self):
        expected = {"raw": ("VIOLATION", "Ac_cdc01", "none"),
                    "tap": ("VIOLATION", "Ac_cdc05", "two_ff"),
                    "copy": ("INFO", "Ac_cdc01", "two_ff")}
        for name, rtl, labels in designs():
            for flags in ((), ("--extended-checks",)):
                rows, net = self.run_case(rtl, *flags)
                with self.subTest(name=name, flags=flags):
                    targets = [(r["source"].split(".")[-1], (r["category"], r["rule"], r["sync_type"]))
                               for r in rows if r["dest"] == "top.first_q" and r["rule"].startswith("Ac_cdc")]
                    self.assertCountEqual(targets, [(k, expected[v]) for k, v in labels.items() if v != "absent"])
                    self.assertFalse(any(e[2] & 64 for e in net["edges"]))
                    self.assertNotIn(None, net["edge_bits"])
                    self.assertNotIn("Setup_trace", [r["rule"] for r in rows])

    def test_reduced_replication_does_not_evict_a_different_source(self):
        for expr in ("tag_q | (|spread)", "(|spread) | tag_q"):
            rtl = (CASES / "wide.sv").read_text().split("    wire [High:0] combined")[0] + f"""
                always_ff @(posedge dst_clk) q <= {expr};
                assign debug_o = 1'b0;
            endmodule
            """
            with self.subTest(expr=expr):
                rows, net = self.run_case(rtl, "--extended-checks")
                self.assertEqual(len(net["edges"]), 2)
                self.assertNotIn(None, net["edge_bits"])
                self.assertFalse(any(e[2] & 64 for e in net["edges"]))
                self.assertNotIn("Setup_trace", [r["rule"] for r in rows])

    def test_replicated_input_counts_only_distinct_first_lanes_that_reach_a_copy(self):
        for capture, copies in (("first_q", 512), ("{first_q[511],first_q[0]}", 2),
                                ("{first_q[511],first_q[511]}", 1), ("first_q[7:0]", 8)):
            width = 2 if capture.startswith("{") else copies
            rtl = f"""
                module top(input logic a,b,d,output logic [{width-1}:0] q);
                    logic s;
                    logic [511:0] first_q;
                    always_ff @(posedge a) s <= d;
                    always_ff @(posedge b) begin
                        first_q <= {{512{{s}}}};
                        q <= {capture};
                    end
                endmodule
            """
            with self.subTest(capture=capture):
                rows, net = self.run_case(rtl, "--extended-checks")
                row, = [r for r in rows if r["source"] == "top.s" and r["dest"] == "top.first_q"]
                if copies == 1:
                    self.assertEqual(row["rule"], "Ac_cdc05")
                    self.assertNotIn("duplicate=", row["rationale"])
                else:
                    self.assertEqual(row["rule"], "Ac_cdc03")
                    self.assertIn(f"duplicate=top.s[0] chains={copies}.", row["rationale"])
                self.assertTrue(any(m["primary"]["kind"] == "broadcast" for m in net["bit_maps"]))

    def test_bypass_has_only_the_sources_and_roles_of_its_selected_arm(self):
        with (CASES / "bypass.csv").open() as file:
            cases = list(csv.DictReader(file))
        self.assertEqual(len(cases), 8)
        expected = {"control": ("VIOLATION", "Ac_cdc01", "none"),
                    "logic": ("CAUTION", "Ac_cdc02", "two_ff"),
                    "copy": ("INFO", "Ac_cdc01", "two_ff")}
        for flags in ((), ("--extended-checks",)):
            rows, net = self.run_case((CASES / "bypass.sv").read_text(), *flags)
            nodes = [n["name"] for n in net["nodes"]]
            edges = {(nodes[a], nodes[b]): bits for (a, b, *_), bits in zip(net["edges"], net["edge_bits"], strict=True)}
            for case in cases:
                pair = "top." + case["launch"], "top." + case["first"]
                role = case["role"]
                with self.subTest(pair=pair, flags=flags):
                    found = [(r["category"], r["rule"], r["sync_type"]) for r in rows
                             if (r["source"], r["dest"]) == pair and r["rule"].startswith("Ac_cdc")]
                    if role == "absent":
                        self.assertEqual(found, [])
                        self.assertNotIn(pair, edges)
                    else:
                        self.assertEqual(found, [expected[role]])
                        mapping = net["bit_maps"][edges[pair]]
                        self.assertEqual(mapping["primary"]["kind"] == "control", role == "control")
                        self.assertNotIn("alternate", mapping)


if __name__ == "__main__":
    unittest.main()
