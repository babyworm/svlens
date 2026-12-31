"""Optional offline Chromium checks. Run with Python Playwright and a built svlens.

    python3 tests/test_network_explorer.py build-release/svlens -v
"""

import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from playwright.sync_api import expect, sync_playwright

BIN = Path(sys.argv.pop(1)).resolve()
BENCH = Path(__file__).resolve().parents[1] / "bench/agent_review"
sys.path.insert(0, str(BENCH.parents[1]))
from bench.data_hold.capture_roles.check_roles import cases as capture_roles

sys.path.insert(0, str(BENCH.parent / "cdc_structural"))
from routes.bit_maps.check_maps import RTL as mapped_rtl
from routes.bit_maps.check_maps import with_wires
from routes.fsm_influence.check_fsm import cases as fsm_influence_cases
from routes.index_reads.check_reads import cases as indexed_cases
from routes.storage import check_port_writes as port_writes
from routes.storage import check_ram_addresses as ram_addresses
from routes.storage import check_ram_limits as ram_limits
from routes.storage import check_ram_reads as ram_reads
from tasks.bindings.boundaries.arrivals.check_arrivals import designs as arrival_cases
from tasks.bindings.boundaries.check_labels import undriven
from tasks.bindings.branch_effects.correlated.designs import Sample as Correlated
from tasks.bindings.branch_effects.dynamic_index import nested_write
from tasks.bindings.effects.check_labels import order_probes
from tasks.bindings.flow.check_flow import dynamic_loop_cases
from tasks.bounded.check_labels import cases as bounded_tasks
from tasks.guard_domains.designs import Sample as GuardedCapture
from tasks.guard_domains.logic.designs import Sample as ComputedGuard
from tasks.stage_order.designs import Sample as OrderedStages


class NetworkExplorer(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        playwright = sync_playwright().start()
        self.addCleanup(playwright.stop)
        browser = playwright.chromium.launch()
        self.addCleanup(browser.close)
        self.page = browser.new_page(offline=True, viewport={"width": 1440, "height": 900})
        self.page.set_default_timeout(3000)
        self.errors = []
        self.page.on("pageerror", lambda err: self.errors.append(str(err)))
        self.page.on("request", lambda req: self.errors.append(req.url) if req.url.startswith("http") else None)
        self.scene = self.page.locator("#nx-scene")
        self.inspector = self.page.locator("#nx-inspector")

    def tearDown(self):
        self.assertEqual(self.errors, [])

    def open_report(self, mode, top, *args, rtl=None, path=None):
        if rtl:
            path = self.work / (top + ".sv")
            path.write_text(rtl)
        elif path is None:
            path = BENCH / "rtl" / (top + ".sv")
        cmd = [BIN, mode, path, "--top", top, "--format", "all", "-o", ".", *args]
        env = dict(os.environ, PATH=str(self.work), DISPLAY="", WAYLAND_DISPLAY="")
        run = subprocess.run(cmd, check=False, cwd=self.work, env=env, text=True, capture_output=True, timeout=30)
        self.assertIn(run.returncode, range(255), run.stderr)
        report = self.work / ("connect_report" if mode == "conn" else "cdc_report")
        self.page.goto(report.with_suffix(".html").as_uri())
        self.assertTrue(self.page.locator("#nx").is_visible(), "Expected the network view on initial load")
        return json.loads(report.with_suffix(".json").read_bytes())

    def finding(self, text, key):
        self.page.locator("#nx-search").fill(text)
        rows = self.page.locator("#nx-list [data-finding]")
        expect(rows).to_have_count(1)
        expect(rows).to_have_attribute("data-finding", key)
        rows.click()

    def signal(self, name):
        self.page.locator("#nx-signals").click()
        self.page.locator("#nx-search").fill(name)
        rows = self.page.locator("#nx-list [data-signal]")
        expect(rows).to_have_count(1)
        rows.click()
        expect(self.page.locator("#nx-current")).to_have_text(name)

    def test_unknown_dependency_identifies_the_output_with_missing_input_routes(self):
        path = BENCH.parent / "conn_arrays/instances/through.sv"
        for depth in ("0", "1"):
            self.open_report("conn", "top", "--depth", depth, path=path)
            self.signal("top.wrap.q")
            if depth == "0":
                expect(self.inspector).to_contain_text("Input dependencies unknown")
                expect(self.inspector).to_contain_text("Fan-in · Unknown")
                expect(self.inspector).not_to_contain_text("No recorded links")
                expect(self.page.locator("#nx-list")).to_contain_text("Fan-in unknown")
                expect(self.inspector).to_contain_text("--depth")
                expect(self.inspector).to_contain_text("top.wrap")
            else:
                expect(self.inspector).not_to_contain_text("Input dependencies unknown")

    def test_gui_opens_selected_finding_without_losing_filtered_results(self):
        self.open_report("cdc", "birch", "--gui", "--sgdc", BENCH / "receiver.sgdc",
                         "--extended-checks", "--data-delivery", BENCH / "source.yaml")
        expect(self.scene).to_be_hidden()
        expect(self.page.locator("#nx-list button").first).to_contain_text("VIOLATION")
        self.page.locator("#nx-source-clock").select_option("src")
        self.page.locator("#nx-dest-clock").select_option("dst")
        self.page.locator("#nx-level").select_option("VIOLATION")
        self.page.locator("#nx-search").fill("VIOLATION-1")
        result = self.page.locator("#nx-list button")
        expect(result).to_have_count(1)
        expect(result).to_contain_text("birch.result")
        with self.page.expect_popup() as popup:
            result.click()
        detail = popup.value
        detail.on("pageerror", lambda err: self.errors.append(str(err)))
        expect(detail.locator("#nx-current")).to_contain_text("VIOLATION-1")
        expect(detail.locator('[data-node="birch.result"]')).to_contain_text("dst")
        detail.locator("#nx-evidence-tabs button", has_text="Events").click()
        expect(detail.locator("#nx-details li")).to_have_count(5)
        detail.locator('[data-node="birch.result"]').click()
        detail.locator('[data-follow="birch.synced"]').click()
        expect(detail.locator('[data-node="birch.meta"]')).to_be_visible()
        detail.close()
        expect(result).to_have_count(1)
        expect(self.page.locator("#nx-level")).to_have_value("VIOLATION")
        expect(self.page.locator("#nx-source-clock")).to_have_value("src")
        expect(self.page.locator("#nx-dest-clock")).to_have_value("dst")
        expect(self.page.locator("#nx-search")).to_have_value("VIOLATION-1")
        expect(self.scene).to_be_hidden()

    def test_gui_conn_error_and_popup_fallback(self):
        self.open_report("conn", "atlas", "--gui")
        result = self.page.locator('#nx-list [data-finding="0"]')
        expect(result).to_contain_text("ERROR")
        with self.page.expect_popup() as popup:
            result.click()
        detail = popup.value
        expect(detail.locator("#nx-details")).to_contain_text("bits [7:3] lost")
        expect(detail.locator('[data-node="atlas.u_route.tag"]')).to_be_visible()
        detail.close()
        self.page.evaluate("window.open = () => null")
        result.click()
        expect(self.scene).to_be_visible()
        expect(self.inspector).to_contain_text("bits [7:3] lost")
        self.page.locator("#nx-results").click()
        expect(self.scene).to_be_hidden()

    def test_gui_clean_run_can_explore_signals(self):
        self.open_report("conn", "birch", "--gui")
        expect(self.page.locator("#nx-list")).to_contain_text("No findings")
        self.page.locator("#nx-results").click()
        expect(self.scene).to_be_visible()
        expect(self.page.locator("#nx-signals")).to_have_attribute("aria-pressed", "true")
        expect(self.page.locator("#nx-list [data-signal]").first).to_be_visible()

    def test_back_restores_evidence_clock_filters_and_graph(self):
        self.open_report("cdc", "birch", "--sgdc", BENCH / "receiver.sgdc",
                         "--extended-checks", "--data-delivery", BENCH / "source.yaml")
        self.page.locator("#nx-source-clock").select_option("src")
        self.finding("VIOLATION-1", "VIOLATION-1")
        self.page.locator("#nx-depth").select_option("2")
        self.page.locator("#nx-in").click()
        zoom = self.page.locator("#nx-fit").inner_text()
        self.inspector.locator("button", has_text="Events").click()
        # The event timeline changes the canvas height. Flush resize observers.
        self.page.evaluate("() => new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)))")
        self.assertEqual(self.page.locator("#nx-fit").inner_text(), zoom)
        self.signal("birch.meta")
        self.page.locator("#nx-depth").select_option("1")
        self.page.locator("#nx-back").click()
        expect(self.inspector.locator("li")).to_have_count(5)
        expect(self.page.locator("#nx-findings")).to_have_attribute("aria-pressed", "true")
        expect(self.page.locator("#nx-list [aria-current=true]")).to_have_attribute("data-finding", "VIOLATION-1")
        expect(self.page.locator("#nx-search")).to_have_value("VIOLATION-1")
        expect(self.page.locator("#nx-source-clock")).to_have_value("src")
        expect(self.page.locator("#nx-depth")).to_have_value("2")
        expect(self.page.locator("#nx-fit")).to_have_text(zoom)
        self.page.locator("#nx-forward").click()
        expect(self.page.locator("#nx-search")).to_have_value("birch.meta")
        expect(self.page.locator("#nx-depth")).to_have_value("1")
        expect(self.page.locator("#nx-list [aria-current=true]")).to_have_attribute("data-signal", "birch.meta")

    def test_blocked_popup_restores_warning_page_and_scroll(self):
        self.open_report("conn", "many", "--gui", rtl="""
            module leaf(output logic result); assign result = 1'b0; endmodule
            module many();
                for (genvar i=0; i<103; i++) begin : blocks
                    leaf u(.result());
                end
            endmodule
        """)
        self.page.evaluate("window.open = () => null")
        self.page.locator("#nx-level").select_option("WARN")
        self.page.locator("#nx-next").click()
        row = self.page.locator("#nx-list button").nth(24)
        row.scroll_into_view_if_needed()
        source = row.locator("code").first.inner_text()
        scroll = self.page.locator("#nx-list").evaluate("el => el.scrollTop")
        self.assertGreater(scroll, 0)
        row.click()
        expect(self.inspector).to_contain_text(source)
        expect(self.page.locator("#nx-list [aria-current=true]")).to_have_attribute("data-row", "84")
        self.page.locator("#nx-results").click()
        expect(self.page.locator("#nx-page")).to_contain_text("61–103")
        self.assertEqual(self.page.locator("#nx-list").evaluate("el => el.scrollTop"), scroll)

    def test_back_restores_neighbour_filter(self):
        self.open_report("cdc", "fan", rtl="""
            module fan(input logic a, b, d, output logic [63:0] q);
                logic launch;
                always_ff @(posedge a) launch <= d;
                for (genvar i=0; i<64; i++) begin : cells
                    logic capture;
                    always_ff @(posedge b) capture <= launch;
                    assign q[i] = capture;
                end
            endmodule
        """)
        self.signal("fan.launch")
        query = self.page.get_by_placeholder("Filter fan-out")
        query.fill("cells[58]")
        target = self.inspector.locator('[data-follow="fan.cells[58].capture"]')
        target.click()
        self.page.locator("#nx-back").click()
        expect(query).to_have_value("cells[58]")
        expect(target).to_be_visible()
        target.click()
        self.inspector.locator('[data-follow="fan.launch"]').click()
        expect(self.scene.locator('[data-followed][data-to="fan.cells[58].capture"]')).to_have_count(1)
        expect(self.page.locator("#nx-hint")).to_contain_text("Partial view")

    def test_trace_returns_to_popup_finding_without_joining_search_results(self):
        self.open_report("cdc", "birch", "--gui", "--sgdc", BENCH / "receiver.sgdc",
                         "--extended-checks", "--data-delivery", BENCH / "source.yaml")
        with self.page.expect_popup() as popup:
            self.page.locator('#nx-list [data-finding="VIOLATION-1"]').click()
        detail = popup.value
        detail.set_default_timeout(3000)
        detail.locator("#nx-evidence-tabs button", has_text="Evidence").click()
        detail.locator('[data-node="birch.result"]').click()
        detail.locator('[data-follow="birch.synced"]').click()
        detail.locator('[data-node="birch.meta"]').click()
        trail = detail.locator("#nx-trail")
        self.assertEqual(trail.locator("[data-step]").all_inner_texts(), ["result", "synced", "meta"])
        expect(trail.locator('[data-hop="control"]')).to_contain_text("←")
        expect(trail.locator('[data-hop="data"]')).to_contain_text("←")
        trail.locator('[data-step="birch.synced"]').click()
        expect(detail.locator("#nx-current")).to_have_text("birch.synced")
        detail.locator("#nx-signals").click()
        detail.locator("#nx-search").fill("birch.meta")
        detail.locator('#nx-list [data-signal="birch.meta"]').click()
        expect(trail.locator("[data-hop]")).to_have_count(0)
        detail.locator("#nx-origin").click()
        expect(detail.locator("#nx-current")).to_contain_text("VIOLATION-1")
        expect(detail.locator("#nx-evidence-tabs [aria-pressed=true]")).to_have_text("Evidence")
        expect(detail.locator("#nx-list [aria-current=true]")).to_have_attribute("data-finding", "VIOLATION-1")
        detail.close()

    def test_trace_marks_disjoint_bit_ranges_and_drops_a_discarded_branch(self):
        top = "trace_lane_split"
        self.open_report("conn", top, path=Path(__file__).parent / "sv/trace_lane_split.sv")
        self.signal(top + ".u.d")
        self.inspector.locator('[data-follow="trace_lane_split.m.i"]').click()
        self.inspector.locator('[data-follow="trace_lane_split.m.hi"]').click()
        trail = self.page.locator("#nx-trail")
        expect(trail).to_contain_text("Disjoint bits")
        expect(trail).to_contain_text("[3:0]")
        expect(trail).to_contain_text("[7:4]")
        self.page.locator("#nx-back").click()
        self.inspector.locator('[data-follow="trace_lane_split.m.lo"]').click()
        expect(trail).not_to_contain_text("Disjoint bits")
        expect(trail.locator("[data-step]")).to_have_count(3)
        expect(trail.locator('[data-hop="copy"]')).to_contain_text("→")
        expect(self.page.locator("#nx-forward")).to_be_disabled()

    def test_trace_preserves_bits_across_full_width_copies_in_both_directions(self):
        top = "trace_copy_chain"
        self.open_report("conn", top, path=Path(__file__).parent / "sv/trace_lane_split.sv")
        trail = self.page.locator("#nx-trail")
        for end in ("m.hi", "m.lo"):
            path = ["u.d", "p.i", "p.o", "m.i", end]
            for walk in (path, path[::-1]):
                with self.subTest(walk=walk):
                    self.signal(f"{top}.{walk[0]}")
                    for pin in walk[1:]:
                        self.inspector.locator(f'[data-follow="{top}.{pin}"]').first.click()
                    gaps = trail.locator(".nx-gap").all_inner_texts()
                    self.assertEqual(len(gaps), int(end == "m.hi"))
                    if gaps:
                        self.assertIn("[3:0]", gaps[0])
                        self.assertIn("[7:4]", gaps[0])
                    self.assertEqual(trail.locator("[data-step]").all_inner_texts(), walk)

    def test_conn_edge_receives_a_real_pointer_click(self):
        report = self.open_report("conn", "atlas")
        self.finding("WIDTH_MISMATCH", "0")
        wire, = report["connections"]
        edge = self.scene.locator(f'[data-from="{wire["source"]}"][data-to="{wire["dest"]}"]')
        # A div over the graph used to swallow the click. A synthetic DOM event misses that.
        hit = edge.locator("path[data-hit]")
        hit.scroll_into_view_if_needed()
        x, y = hit.evaluate("""p => {
            const m = p.getPointAtLength(p.getTotalLength() / 2).matrixTransform(p.getScreenCTM());
            return [m.x, m.y];
        }""")
        previous = self.inspector.inner_text()
        self.page.mouse.click(x, y)
        expect(self.inspector).not_to_have_text(previous)
        expect(self.inspector).to_contain_text("record")
        expect(self.inspector).to_contain_text("tag")
        self.scene.locator('[data-node^="atlas.u_rx.record"]').click()
        self.inspector.locator('[data-follow^="atlas.u_rx.wire_data"]').click()
        expect(self.scene.locator('[data-node^="atlas.packet"]')).to_be_visible()
        self.page.locator("#nx-report").click()
        expect(self.page.locator("#nx")).to_be_hidden()
        self.page.locator("#nx-open").click()
        expect(self.scene).to_be_visible()

    def test_conn_follow_only_the_dependent_output_through_an_instance(self):
        self.open_report("conn", "trace_port_deps", path=Path(__file__).parent / "sv/trace_port_deps.sv")
        self.signal("trace_port_deps.u_wrap.i_a")
        expect(self.inspector.locator('[data-follow="trace_port_deps.u_wrap.o_live"]')).to_have_count(1)
        expect(self.inspector.locator('[data-follow="trace_port_deps.u_wrap.o_a"]')).to_have_count(0)
        self.signal("trace_port_deps.u_src.o_a")
        for target in ("u_mid.i_a", "u_mid.o_b1", "u_m1.i_x"):
            name = "trace_port_deps." + target
            self.inspector.locator(f'[data-follow="{name}"]').click()
            expect(self.page.locator("#nx-current")).to_have_text(name)
            # o_b2 is a copy of i_b, independent of i_a.
            expect(self.scene.locator('[data-node="trace_port_deps.u_mid.o_b2"]')).to_have_count(0)

    def test_selector_link_identifies_each_control_and_its_destination_ranges(self):
        self.open_report("conn", "top", "--rtl-context", path=BENCH.parent / "conn_arrays/loops/selectors.sv")
        for start, other in (("top.sel.q", "top.r.d"), ("top.r.d", "top.sel.q")):
            with self.subTest(start=start):
                self.signal(start)
                item = self.inspector.locator(f'[data-follow="{other}"]')
                expect(item).to_contain_text("Selector")
                edge = self.scene.locator('[data-from="top.sel.q[1:0]"][data-to="top.r.d[7:0]"]')
                expect(edge).to_have_count(1)
                self.assertTrue(edge.locator(".nx-wire").get_attribute("stroke-dasharray"))
                self.assertIn("Selector", edge.get_attribute("aria-label") or "")
                edge.press("Enter")
                expect(self.inspector).to_contain_text("Bit 0 can affect [1:0], [7:6]")
                expect(self.inspector).to_contain_text("Bit 1 can affect [5:2]")
                expect(self.inspector).not_to_contain_text("Bit offsets")
                expect(self.inspector).not_to_contain_text("Verify the index")

    def test_dynamic_index_never_appears_as_eight_definite_connections(self):
        top = "bit_flow_gaps_top"
        report = self.open_report("conn", top, path=Path(__file__).parent / "sv/bit_flow_gaps.sv")
        src = top + ".u_bit_source.o_data"
        self.signal(src)
        row, *_ = [r for r in report["connections"] if r["source"].startswith(src)]
        self.assertEqual(row["kind"], "approximate")
        wires = self.scene.locator(f'[data-from="{row["source"]}"][data-to="{row["dest"]}"]')
        expect(wires).to_have_count(8)
        expect(self.page.locator("#nx-hint")).to_contain_text("Approximate")
        expect(self.inspector).to_contain_text("Approximate")
        for wire in wires.all():
            self.assertTrue(wire.locator(".nx-wire").get_attribute("stroke-dasharray"))
        wires.first.press("Enter")
        expect(self.inspector).to_contain_text("Approximate mapping")

    def test_rtl_context_compares_possible_writes_in_the_popup(self):
        self.open_report("cdc", "birch", "--gui", "--rtl-context", "--sgdc", BENCH / "receiver.sgdc",
                         "--extended-checks", "--data-delivery", BENCH / "source.yaml")
        with self.page.expect_popup() as popup:
            self.page.locator('#nx-list [data-finding="VIOLATION-1"]').click()
        win = popup.value
        win.set_default_timeout(3000)
        win.on("pageerror", lambda err: self.errors.append(str(err)))
        expect(win.locator("#rtl-data")).to_have_count(0)
        win.locator('#nx-details [data-site="17"]').click()
        expect(win.locator("#nx-evidence-tabs [aria-pressed=true]")).to_have_text("RTL")
        panels = win.locator(".nx-code")
        expect(panels).to_have_count(2)
        expect(panels.first.locator('[aria-current=true]')).to_contain_text("if (offer) payload <= msg;")
        expect(panels.first).to_contain_text("Possible write")
        panels.last.locator("select").select_option(label="Possible write · 30:17")
        expect(panels.last.locator('[aria-current=true]')).to_contain_text("result <= payload;")
        win.locator('[data-node="birch.result"]').click()
        win.locator("#nx-back").click()
        expect(panels.first.locator('[aria-current=true]')).to_contain_text("payload <= msg;")
        expect(panels.last.locator('[aria-current=true]')).to_contain_text("result <= payload;")
        win.close()

    def test_rtl_context_distinguishes_instance_binding_and_declaration(self):
        top = "open_parent_pin"
        path = Path(__file__).parent / "sv/open_parent_pin.sv"
        report = self.open_report("conn", top, "--rtl-context", path=path)
        index, = [i for i, f in enumerate(report["issues"]) if f["type"] == "DANGLING_OUTPUT"]
        self.finding("DANGLING_OUTPUT", str(index))
        self.inspector.locator('[data-site="18"]', has_text="Instance").click()
        panel = self.inspector.locator(".nx-code")
        expect(panel.locator('[aria-current=true]')).to_contain_text(".status()")
        expect(panel.locator("mark")).to_have_text("u_block")
        expect(panel.locator("select")).not_to_contain_text("Binding")
        panel.locator("select").select_option(index=1)
        expect(panel.locator('[aria-current=true]')).to_contain_text("module pin_wrapper")
        expect(panel.locator("mark")).to_have_text("status")
        self.signal(top + ".u_block.data")
        self.inspector.locator('[data-site="18"]', has_text="Binding").click()
        expect(panel.locator('[aria-current=true]')).to_contain_text(".data(partial)")
        expect(panel.locator("mark")).to_have_text("partial")

    def test_open_pin_syntax_jumps_to_the_parent_connection(self):
        path = BENCH.parent / "conn_open/pins.sv"
        report = self.open_report("conn", "open_pins", "--rtl-context", path=path)
        for pin, title, source in (
            ("u_named.ready", "Explicitly open port", ".ready()"),
            ("u_named.payload", "Explicitly open port", ".payload( )"),
            ("u_missed.ready", "Port omitted from instance", "producer u_missed("),
            ("u_slot.payload", "Empty positional slot", "u_slot(d,,slot)"),
        ):
            with self.subTest(pin=pin):
                port = "open_pins." + pin
                index, = [i for i, f in enumerate(report["issues"]) if f["port"] == port]
                self.finding(port, str(index))
                self.inspector.get_by_role("button", name=title).click()
                panel = self.inspector.locator(".nx-code")
                expect(panel.locator("[aria-current=true]")).to_contain_text(source)
                expect(panel.locator("select")).not_to_contain_text("Binding")
                expect(panel.locator("select")).to_contain_text("Declaration")

    def test_rtl_context_prioritizes_the_unbound_instance_over_unrelated_ports(self):
        # Earlgrey has thousands of open outputs. Exhaust the excerpt budget
        # with unrelated input bindings that sort before the affected instance.
        filler = "<" * 4000
        bindings = "\n".join(f"    tap a{i}(.d(d)); // {filler}" for i in range(400))
        rtl = f"""module tap(input wire d); endmodule
module flag(output wire q); assign q = 1; endmodule
module crowded(input wire d);
{bindings}\n\n\n\n
    flag z(.q()); // repair here
endmodule"""
        self.open_report("conn", "crowded", "--rtl-context", rtl=rtl)
        expect(self.page.locator("#nx-totals")).to_contain_text("Partial RTL")
        self.assertEqual(self.page.locator("#nx-current").inner_text(), "DANGLING_OUTPUT")
        self.inspector.locator("#nx-rtl-tab").click()
        self.assertIn("repair here", self.inspector.inner_text())

    def test_rtl_context_keeps_diagnostic_paths_before_unrelated_logic(self):
        # Each escaped comment consumes 24 KB of the shared 8 MiB budget.
        filler = "<" * 4000
        unrelated = "\n".join(
            f"wire t{i} = launch & mask; // {filler}\nlogic r{i}; always_ff @(posedge a) r{i} <= t{i};"
            for i in range(400))
        for rule, finding, capture in [
            ("Ac_cdc01", "VIOLATION-1", "always_ff @(posedge b) q <= a1;"),
            ("Ac_cdc02", "CAUTION-1", "logic meta; always_ff @(posedge b) begin meta <= a1; q <= meta; end"),
        ]:
            with self.subTest(rule=rule):
                self.open_report("cdc", "crowded", "--rtl-context", rtl=f"""
                    module crowded(input logic a, b, d, mask, output logic q);
                      logic launch;
                      always_ff @(posedge a) launch <= d;
                      {unrelated}
                      wire a0 = launch;\n\n\n\n
                      wire selected = a0 & mask; // crossing site
                      \n\n\n\n
                      wire a1 = selected;
                      {capture}
                    endmodule
                """)
                self.finding(rule, finding)
                expect(self.page.locator("#nx-totals")).to_contain_text("Partial RTL")
                self.page.locator('[data-hop-name="crowded.selected"]').click()
                expect(self.inspector.locator(".nx-lines [aria-current=true]")).to_contain_text("crossing site")

    def test_rtl_context_follows_assignments_past_the_reported_crossing(self):
        self.open_report("cdc", "birch", "--rtl-context")
        self.signal("birch.synced")
        expect(self.inspector.locator('[data-site="27"]')).to_have_count(1)
        self.scene.locator('[data-from="birch.meta"][data-to="birch.synced"]').first.press("Enter")
        self.inspector.locator("#nx-rtl-tab").click()
        panels = self.inspector.locator(".nx-code")
        expect(panels).to_have_count(2)
        for panel, signal in [(panels.first, "meta"), (panels.last, "synced")]:
            expect(panel.locator("strong")).to_have_text(signal)
            picker = panel.locator("select")
            expect(picker.locator("option")).to_have_count(3)
            picker.select_option(index=2)
            expect(panel.locator("[aria-current=true]")).to_contain_text("{synced, meta} <= {meta, toggle}")

    def test_rtl_context_compares_overlapping_drivers(self):
        rtl = """module sink(input wire [3:0] a); endmodule
module drivers(input wire [3:0] a, b);
    wire [3:0] shared;
    assign shared = a;
    assign shared = b;
    sink u(.a(shared));
endmodule"""
        self.open_report("conn", "drivers", "--rtl-context", rtl=rtl)
        self.inspector.locator('[data-site="5"]').click()
        lines = self.inspector.locator(".nx-code [aria-current=true]")
        expect(lines).to_have_count(2)
        expect(lines.first).to_contain_text("assign shared = a")
        expect(lines.last).to_contain_text("assign shared = b")
        selected = self.inspector.locator(".nx-code option:checked")
        self.assertEqual(selected.all_text_contents(), ["Driver 1 · 4:12", "Driver 2 · 5:12"])

    def test_rtl_context_is_opt_in_offline_and_inert(self):
        literal = "</script><script>window.unwanted = 1</script>{{TOP_MODULE}}"
        rtl = f"""module tiny(input logic a,b,d, output logic y);
    logic q; // {literal}
    always_ff @(posedge a) q <= d;
    always_ff @(posedge b) y <= q;
endmodule"""
        plain = self.open_report("cdc", "tiny", rtl=rtl)
        html = self.work / "cdc_report.html"
        self.assertNotIn("window.unwanted", html.read_text())
        expect(self.page.locator("#rtl-data")).to_have_count(0)
        with_context = self.open_report("cdc", "tiny", "--rtl-context", rtl=rtl)
        self.assertEqual(plain, with_context)
        (self.work / "tiny.sv").unlink()
        self.page.reload()
        self.signal("tiny.q")
        self.inspector.locator('[data-site="2"]').click()
        expect(self.inspector.locator(".nx-code [aria-current=true]")).to_contain_text(literal)
        self.assertIsNone(self.page.evaluate("window.unwanted"))

    def test_open_output_retains_its_internal_reader(self):
        top = "open_parent_pin"
        report = self.open_report("conn", top, path=Path(__file__).parent / "sv/open_parent_pin.sv")
        port = top + ".u_block.status"
        index, = [i for i, f in enumerate(report["issues"]) if f["type"] == "DANGLING_OUTPUT"]
        self.finding("DANGLING_OUTPUT", str(index))
        node = self.scene.locator(f'[data-node="{port}"]')
        expect(node.locator("text")).to_contain_text(["OPEN OUTPUT"])
        expect(self.inspector).to_contain_text("Parent connection")
        expect(self.inspector).to_contain_text(port)
        reader = top + ".u_block.u_reader.status"
        links = self.scene.locator(f'[data-from="{port}"]')
        expect(links).to_have_count(1)
        expect(links).to_have_attribute("data-to", reader)
        node.click()
        expect(node.locator("text")).to_contain_text(["OPEN OUTPUT"])
        self.inspector.locator(f'[data-follow="{reader}"]').click()
        expect(self.page.locator("#nx-current")).to_have_text(reader)
        expect(self.scene.locator(f'[data-node="{reader}"]')).not_to_contain_text("OPEN OUTPUT")

    def test_partially_undriven_input_keeps_the_parent_binding(self):
        top = "open_parent_pin"
        report = self.open_report("conn", top, path=Path(__file__).parent / "sv/open_parent_pin.sv")
        port = top + ".u_block.data"
        index, = [i for i, f in enumerate(report["issues"]) if f["port"] == port]
        self.finding(port, str(index))
        node = self.scene.locator(f'[data-node="{port}"]')
        expect(node.locator("text")).to_contain_text(["BIT GAPS"])
        expect(self.inspector).to_contain_text("Undriven offsets [3:2]")
        expect(self.inspector).to_contain_text("open_parent_pin.partial")
        expect(self.inspector).to_contain_text("Binding")
        expect(node).not_to_contain_text("OPEN")
        expect(self.inspector).not_to_contain_text("Parent connection")
        cfg = top + ".u_block.cfg"
        self.signal(cfg)
        expect(self.scene.locator(f'[data-node="{cfg}"] text')).to_contain_text(["UNDRIVEN"])

    def test_cdc_clock_labels_follow_sgdc_findings_instead_of_clock_names(self):
        rtl = """module top(input logic clk_a, aclk, d, output logic q);
            logic s;
            always_ff @(posedge clk_a) s <= d;
            always_ff @(posedge aclk) q <= s;
        endmodule"""
        clocks = """current_design top
clock -name top.clk_a -domain D -period 10
clock -name aclk -domain D -period 10
"""
        tagged = clocks.replace("clk_a ", "clk_a -tag T1 ").replace("aclk ", "aclk -tag T2 ")
        sgdc = self.work / "top.sgdc"
        for constraints, relationships, labels in (
            (clocks, [], []),
            (clocks.replace("aclk -domain D", "aclk -domain B"), ["asynchronous"], ["CDC"]),
            (clocks.replace("aclk -domain D -period 10", "aclk -domain D -period 15"),
             ["same_source"], ["Same source"]),
            (tagged + "sg_clock_group -group1 T1 -group2 T2\n", ["asynchronous"], ["CDC"]),
        ):
            with self.subTest(sgdc=constraints):
                sgdc.write_text(constraints)
                report = self.open_report("cdc", "top", "--sgdc", sgdc, rtl=rtl)
                self.assertEqual([r["relationship"] for r in report["crossings"] if r["rule"] == "Ac_cdc01"],
                                 relationships)
                self.signal("top.s")
                edge = self.scene.locator('[data-from="top.s"][data-to="top.q"]')
                expect(edge).to_have_count(1)
                self.assertEqual(edge.locator("text").all_text_contents(), labels)
                self.assertEqual("Ac_cdc01" in (edge.locator("title").text_content() or ""), bool(labels))

    def test_cdc_clock_direction_filters_only_the_findings_list(self):
        report = self.open_report("cdc", "birch", "--sgdc", BENCH / "receiver.sgdc",
                                  "--extended-checks", "--data-delivery", BENCH / "source.yaml")
        rows = self.page.locator("#nx-list [data-finding]")
        source = self.page.get_by_label("Source clock", exact=True)
        dest = self.page.get_by_label("Destination clock", exact=True)
        either = self.page.locator("#nx-clock")

        def check(src=None, dst=None, either_side=None):
            expected = [r["id"] for r in report["crossings"]
                        if (src is None or r.get("source_domain", "") == src)
                        and (dst is None or r.get("dest_domain", "") == dst)
                        and (either_side is None or either_side in (r.get("source_domain"), r.get("dest_domain")))]
            self.assertEqual(rows.evaluate_all("rs => rs.map(r => r.dataset.finding)"), expected)

        dest.select_option("dst")
        check(dst="dst")
        source.select_option("src")
        check("src", "dst")
        self.page.get_by_role("button", name="Swap clocks").click()
        check("dst", "src")
        self.page.locator("#nx-signals").click()
        expect(source).to_be_hidden()
        expect(self.page.locator('#nx-list [data-signal="birch.payload"]')).to_be_visible()
        self.page.locator("#nx-findings").click()
        check("dst", "src")
        source.select_option(label="Unknown")
        check("", "src")
        self.page.get_by_role("button", name="Swap clocks").click()
        check("src", "")
        self.page.get_by_role("button", name="Clear clocks").click()
        check()
        source.select_option("dst")
        check(src="dst")
        either.select_option("src")
        expect(source).to_have_value("")
        check(either_side="src")
        dest.select_option("dst")
        check(dst="dst")
        self.page.locator("#nx-report").click()
        self.page.get_by_text("Trace in network", exact=True).click()
        check()

    def test_cdc_follow_both_directions_across_clocks(self):
        self.open_report("cdc", "birch")
        self.finding("VIOLATION-1", "VIOLATION-1")
        for signal, clock in (("payload", "src"), ("result", "dst")):
            expect(self.scene.locator(f'[data-node="birch.{signal}"]')).to_contain_text(clock)
        self.scene.locator('[data-node="birch.result"]').click()
        for source, kind in (("payload", "data"), ("synced", "control")):
            edge = self.scene.locator(f'[data-from="birch.{source}"][data-to="birch.result"]')
            expect(edge).to_have_attribute("data-kind", kind)
        self.inspector.locator('[data-follow="birch.synced"]').click()
        expect(self.scene.locator('[data-node="birch.meta"]')).to_be_visible()
        self.inspector.locator('[data-follow="birch.receipt"]').click()
        expect(self.scene.locator('[data-node="birch.ret0"]')).to_be_visible()
        self.page.locator("#nx-back").click()
        expect(self.scene.locator('[data-node="birch.meta"]')).to_be_visible()
        self.page.locator("#nx-forward").click()
        expect(self.scene.locator('[data-node="birch.ret0"]')).to_be_visible()
        self.signal("birch.meta")
        receipt = self.scene.locator('[data-node="birch.receipt"]')
        expect(receipt).to_have_count(0)
        self.page.locator("#nx-depth").select_option("2")
        expect(receipt).to_be_visible()

    def open_path(self, case, *args):
        top = "cdc_path_" + case
        return self.open_report("cdc", top, *args, path=Path(__file__).parent / "sv" / (top + ".sv"))

    def path_bits(self, kind):
        labels = self.page.locator("#nx-path [data-hop-name] code").all_text_contents()
        evidence = self.page.locator("#nx-details .nx-bit-map")
        for text in (kind, labels[0], labels[-1]):
            expect(evidence).to_contain_text(text)
        for label in (labels[0], labels[-1]):
            if "[" in label:
                node = self.scene.locator(f'[data-node$=".{label.split("[")[0]}"]')
                expect(node.locator("text", has_text=label)).to_have_count(1)
        return labels[0], labels[-1]

    def test_follow_selected_lane_through_its_own_wires_and_switch_back_to_examples(self):
        report = self.open_report("cdc", "top", "--rtl-context", rtl=with_wires())
        strip = self.page.locator("#nx-path")
        steps = strip.locator("[data-hop-name]")
        for dest, bit, signal in (("again", 5, "via_again_5"), ("second", 5, "via_second_5"),
                                  ("mixed", 7, "choose_7")):
            with self.subTest(dest=dest):
                row, = [r for r in report["crossings"] if r["dest"] == f"top.{dest}"]
                self.finding(row["id"], row["id"])
                self.inspector.locator("#nx-bits-tab").click()
                if dest == "mixed":
                    self.page.set_viewport_size({"width": 900, "height": 700})
                role = "control" if dest == "mixed" else "data"
                self.inspector.locator("#nx-bits-role").select_option(role)
                self.inspector.get_by_label("Launch bit").fill(str(bit))
                lane = self.inspector.locator("[data-mapping]")
                expect(lane).to_have_count(1)
                expect(lane).not_to_contain_text("Pins only")
                lane.press("Enter")
                expect(steps).to_have_count(3)
                expect(steps.first).to_contain_text(f"word[{bit}]")
                expect(steps.nth(1)).to_have_attribute("data-hop-name", f"top.{signal}")
                expect(steps.last).to_contain_text(f"{dest}[{bit}]")
                self.assertEqual(strip.evaluate("e=>e.scrollWidth-e.clientWidth"), 0)
                if dest == "mixed":
                    expect(steps.last.locator(".nx-arrow")).to_be_visible()
                    expect(steps.last).to_have_accessible_name(re.compile("posedge dst_clk"))
                steps.nth(1).click()
                expect(self.inspector.locator(".nx-lines")).to_contain_text(f"wire {signal} = word[{bit}]")
                wire = self.scene.locator(f'[data-edge][data-to="top.{dest}"]')
                expect(wire).to_have_attribute("data-kind", role)
                wire.press("Enter")
                expect(steps.nth(1)).to_have_attribute("data-hop-name", f"top.{signal}")
                self.page.locator("#nx-back").click()
                expect(steps.nth(1)).to_have_attribute("aria-current", "true")
                picker = strip.locator("#nx-route-select")
                expect(picker.locator("option:checked")).to_contain_text(f"[{bit}]")
                picker.select_option(index=0)
                expect(strip.locator(f'[data-hop-name="top.{signal}"]')).to_have_count(0)
                expect(steps.first).not_to_contain_text(f"word[{bit}]")

    def test_bits_tab_follows_non_example_pins_without_borrowing_an_rtl_path(self):
        report = self.open_report("cdc", "top", "--rtl-context", rtl=mapped_rtl)
        # Earlier reports include the extra pin pairs without a path reference.
        graph = self.page.locator("#network-data").text_content() or ""
        network = json.loads(graph)
        network.pop("more_paths", None)
        html = self.work / "cdc_report.html"
        html.write_text(html.read_text().replace(graph, json.dumps(network)))
        self.page.reload()
        row, = [r for r in report["crossings"] if r["dest"] == "top.mixed"]
        self.finding(row["id"], row["id"])
        self.inspector.locator("#nx-bits-tab").click()
        mappings = self.inspector.locator("[data-mapping]")
        expect(mappings).to_have_count(8)
        self.inspector.locator("#nx-bits-role").select_option("control")
        expect(mappings).to_have_count(2)
        self.inspector.get_by_label("Capture bit").fill("7")
        expect(mappings).to_have_count(1)
        mappings.press("Enter")
        wire = self.scene.locator('[data-edge][data-to="top.mixed"]')
        expect(wire).to_have_attribute("data-kind", "control")
        for signal in ("word", "mixed"):
            expect(self.scene.locator(f'[data-node="top.{signal}"]')).to_contain_text(signal + "[7]")
        strip = self.page.locator("#nx-path")
        expect(strip).to_contain_text("No ordered RTL steps")
        expect(strip.locator("[data-hop-name]")).to_have_count(0)
        expect(self.inspector.locator("#nx-path-tab")).to_have_count(0)
        wire.press("Enter")
        expect(strip).to_contain_text("word[7]")
        self.page.locator("#nx-back").click()
        expect(mappings).to_have_count(1)
        expect(mappings).to_have_attribute("aria-pressed", "true")
        self.inspector.get_by_label("Capture bit").fill("3")
        expect(mappings).to_have_count(1)
        mappings.click()
        expect(strip.locator("[data-hop-name]").last).to_contain_text("mixed[3:2]")
        expect(self.inspector.locator("#nx-path-tab")).to_have_count(1)
        self.inspector.locator("#nx-bits-role").select_option("data")
        self.inspector.get_by_label("Launch bit").fill("4")
        expect(mappings).to_have_count(0)
        self.inspector.get_by_label("Launch bit").fill("5")
        expect(mappings).to_have_count(1)
        self.inspector.get_by_label("Capture bit").fill("99")
        expect(self.inspector).to_contain_text("outside")

    def test_pair_focus_keeps_the_selected_bits_and_restores_the_neighbourhood(self):
        self.page.set_viewport_size({"width": 900, "height": 700})
        report = self.open_report("cdc", "top", rtl=mapped_rtl)
        row, = [r for r in report["crossings"] if r["dest"] == "top.mixed"]
        self.finding(row["id"], row["id"])
        self.inspector.locator("#nx-bits-tab").click()
        self.inspector.locator("[data-mapping]").last.click()
        self.page.locator("#nx-depth").select_option("2")
        nodes = self.scene.locator("[data-node]")
        expect(nodes).to_have_count(5)
        pair = self.page.get_by_role("button", name="Pair only", exact=True)
        pair.click()
        expect(pair).to_have_attribute("aria-pressed", "true")
        expect(self.page.locator("#nx-depth")).to_be_disabled()
        expect(nodes).to_have_count(2)
        expect(self.scene.locator("[data-edge]")).to_have_count(1)
        expect(self.page.locator("#nx-path")).to_contain_text("mixed[7]")
        self.scene.locator('[data-node="top.word"]').press("Enter")
        expect(pair).to_be_hidden()
        expect(self.page.locator("#nx-depth")).to_be_enabled()
        self.page.locator("#nx-back").click()
        expect(nodes).to_have_count(2)
        expect(pair).to_have_attribute("aria-pressed", "true")
        pair.press("Enter")
        expect(nodes).to_have_count(5)
        expect(self.page.locator("#nx-depth")).to_have_value("2")

    def test_bit_filters_use_rtl_indices_and_page_long_pin_lists(self):
        rtl = """module top(input logic a, b, input logic [0:95] d, output logic [100:5] q);
        logic [0:95] p;
        always_ff @(posedge a) p <= d;
        always_ff @(posedge b) q <= {BITS};
        endmodule""".replace("BITS", ",".join(f"p[{i}]" for i in reversed(range(96))))
        report = self.open_report("cdc", "top", rtl=rtl)
        row, = report["crossings"]
        self.finding(row["id"], row["id"])
        self.inspector.locator("#nx-bits-tab").click()
        rows = self.inspector.locator("[data-mapping]")
        expect(rows).to_have_count(32)
        self.inspector.get_by_label("Next mappings").click()
        expect(rows.first).to_have_attribute("data-mapping", "32")
        self.inspector.get_by_label("Previous mappings").click()
        expect(rows.first).to_have_attribute("data-mapping", "0")
        self.inspector.get_by_label("Capture bit").fill("[5]")
        expect(rows).to_have_count(1)
        expect(rows).to_contain_text("p[0]")
        rows.click()
        expect(self.page.locator("#nx-path")).to_contain_text("q[5]")

    def test_path_bits_use_declared_ranges_at_both_ffs(self):
        self.open_path("slices")
        self.page.locator('#nx-path [data-hop-name$=".payload"]').click()
        self.assertEqual(self.path_bits("Lane mapping"), ("launch_q[13:10]", "capture_q[1:4]"))
        expect(self.scene.locator('[data-node$=".launch_q"]')).to_contain_text("4 of 8 bits")
        expect(self.scene.locator('[data-node$=".capture_q"]')).to_contain_text("4 of 6 bits")

    def test_capture_selector_follows_the_foreign_input_of_a_mixed_guard(self):
        case = ComputedGuard("inline_case", "mixed", True)
        report = self.open_report("cdc", "top", "--rtl-context", rtl=case.rtl)
        data, = (r for r in report["crossings"] if r["source"] == "top.src")
        self.assertEqual(data["category"], "VIOLATION")
        self.finding(data["id"], data["id"])
        expect(self.inspector).to_contain_text("posedge ctrl_clk")
        self.inspector.get_by_role("button", name="Inspect selector · other → stage1").click()
        expect(self.page.locator("#nx-current")).to_have_text("top.other → top.stage1")
        expect(self.page.locator('#nx-path [data-hop-name="top.tap"]')).to_be_visible()
        self.page.locator("#nx-back").click()
        expect(self.page.locator("#nx-current")).to_contain_text(data["id"])

    def test_capture_selector_navigates_to_the_control_link_and_back(self):
        for case in (GuardedCapture("task_if", "ctrl_pos", True), GuardedCapture("inline_if", "dst_neg")):
            with self.subTest(case=case.name):
                report = self.open_report("cdc", "top", "--rtl-context", rtl=case.rtl)
                data, = (row for row in report["crossings"] if row["source"] == "top.src")
                self.finding(data["id"], data["id"])
                expect(self.inspector).to_contain_text(f"{case.selector_edge} {case.selector_clock}")
                link = self.inspector.get_by_role("button", name="Inspect selector · sel → stage1")
                link.click()
                expect(self.page.locator("#nx-current")).to_have_text("top.sel → top.stage1")
                expect(self.inspector).to_contain_text("top.sel")
                source = self.scene.locator('[data-node="top.sel"]')
                expect(source).to_have_accessible_name(re.compile(case.selector_edge))
                path = self.page.locator("#nx-path")
                expect(path.locator('[data-hop-name="top.sel"] small')).to_contain_text(case.selector_edge)
                expect(path.locator('[data-hop-name="top.stage1"] small')).to_contain_text("posedge")
                wire = self.scene.locator('[data-from="top.sel"][data-to="top.stage1"]')
                label = "Opposite edges" if case.domain == "dst_neg" else "CDC"
                expect(wire.locator("text")).to_have_text(label)
                self.page.locator("#nx-back").click()
                expect(self.page.locator("#nx-current")).to_contain_text(data["id"])
                expect(link).to_be_visible()
                gate, = (row for row in report["crossings"] if row["source"] == "top.sel")
                self.finding(gate["id"], gate["id"])
                expect(link).to_have_count(0)

    def test_same_edge_compare_marks_the_written_value_in_both_excerpts(self):
        for form, guard in (("copyout", True), ("blocking", False)):
            with self.subTest(form=form):
                rtl = OrderedStages(form, "write_first", guard).rtl
                report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
                row, = report["crossings"]
                self.finding(row["id"], row["id"])
                expect(self.page.locator('#nx-path [data-hop-name="top.stage1"]')).to_contain_text("blocking")
                self.inspector.get_by_role("button", name="Compare write and read · stage1").click()
                panels = self.inspector.locator(".nx-code")
                expect(panels).to_have_count(2)
                for i, label in enumerate(("Blocking write", "Same-edge read")):
                    expect(panels.nth(i)).to_contain_text(label)
                    expect(panels.nth(i).locator("[aria-current=true] mark")).to_have_text("stage1")
                expect(panels.first.locator("[aria-current=true]")).to_contain_text(
                    "capture(sel, src, stage1)" if guard else "stage1 = src")
                expect(panels.last.locator("[aria-current=true]")).to_contain_text("stage2 <= stage1")
                self.inspector.get_by_role("button", name="RTL", exact=True).click()
                expect(self.inspector.get_by_label("Destination RTL location")).to_be_visible()

    def test_same_edge_compare_requires_both_sites_and_a_snapshot(self):
        rtl = OrderedStages("copyout", "write_first").rtl
        self.open_report("cdc", "top", rtl=rtl)
        expect(self.inspector).to_contain_text("top.sv:8:22")
        expect(self.inspector).to_contain_text("top.sv:9:19")
        expect(self.inspector.get_by_role("button", name="Same edge")).to_have_count(0)
        self.open_report("cdc", "top", "--rtl-context", rtl=OrderedStages("copyout", "read_first").rtl)
        expect(self.inspector.get_by_role("button", name="Same edge")).to_have_count(0)

    def test_mixed_second_stage_links_to_its_actual_reader(self):
        base = (BENCH.parent / "cdc_structural/routes/readers.sv").read_text()
        for word, expected in (("{x,x,x,s}", "Additional use · f[0] → q[1]"),
                               ("{x,s,x,x}", "Shared D input · f[2] / f[0] → q[2]")):
            with self.subTest(word=word):
                report = self.open_report("cdc", "top", "--rtl-context", rtl=base.replace("{x,x,x,s}", word))
                alert, = [r for r in report["crossings"] if r["category"] == "VIOLATION"]
                self.finding(alert["id"], alert["id"])
                link = self.inspector.get_by_role("button", name=expected, exact=True)
                expect(link).to_have_count(1)
                self.page.locator('[data-hop-name="top.f"]').click()
                link.click()
                expect(self.page.locator("#nx-current")).to_have_text("top.q")
                expect(self.inspector).to_contain_text("top.f")
                self.inspector.locator("[data-site]").last.click()
                expect(self.inspector.locator('[aria-current=true]')).to_contain_text("q <= selected")
                self.page.locator("#nx-back").click()
                self.inspector.get_by_role("button", name="Inspect link · f → q").click()
                expect(self.page.locator("#nx-current")).to_have_text("top.f → top.q")
                self.page.locator('[data-hop-name="top.selected"]').click()
                expect(self.inspector.locator('[aria-current=true]')).to_contain_text("en ? f")

    def test_replicated_launch_shows_both_the_single_bit_and_the_capture_count(self):
        self.open_report("cdc", "sampled", "--extended-checks", "--rtl-context", rtl="""
            module sampled(input logic src_clk, dst_clk, input logic [1:0] d, output logic [7:0] copied_q);
                logic [1:0] payload_q;
                logic [7:0] first_q;
                always_ff @(posedge src_clk) payload_q <= d;
                always_ff @(posedge dst_clk) begin
                    first_q <= {8{payload_q[1]}};
                    copied_q <= first_q;
                end
            endmodule
        """)
        self.page.locator('#nx-path [data-hop-name$=".first_q"]').click()
        self.assertEqual(self.path_bits("Bit replication"), ("payload_q[1]", "first_q[7:0]"))
        expect(self.inspector).to_contain_text("Ac_cdc03")
        expect(self.inspector).to_contain_text("duplicate=sampled.payload_q[1] chains=8")
        expect(self.inspector.locator(".nx-lines [aria-current=true]")).to_contain_text("{8{payload_q[1]}}")

    def test_path_bits_distinguish_swapped_halves_on_the_same_route(self):
        self.open_path("permute")
        picker = self.page.locator("#nx-route-select")
        expect(picker.locator("option")).to_have_count(2)
        pairs = []
        for index in range(2):
            picker.select_option(index=index)
            self.page.locator('#nx-path [data-hop-name$=".capture_q"]').click()
            pairs.append(self.path_bits("Lane mapping"))
        self.assertCountEqual(pairs, [("launch_q[4:7]", "capture_q[11:8]"),
                                      ("launch_q[0:3]", "capture_q[7:4]")])

    def test_unpacked_offsets_follow_the_actual_word_and_bit_directions(self):
        report = self.open_path("memory", "--rtl-context")
        ids = {r["dest"].split(".")[-1]: r["id"] for r in report["crossings"]}
        for dest, source, width in (
                ("low", "rows[2][3:0]", "4 of 32 bits"),
                ("hi", "lanes[3][4:7]", "4 of 32 bits"),
                ("seen", "marks[-1]", "1 of 4 bits"),
                ("sub", "nested[0][1][3:0]", "4 of 16 bits")):
            with self.subTest(dest=dest):
                self.finding(ids[dest], ids[dest])
                self.page.locator(f'#nx-path [data-hop-name$=".{dest}"]').click()
                expected = dest if dest == "seen" else dest + "[3:0]"
                self.assertEqual(self.path_bits("Lane mapping"), (source, expected))
                node = self.scene.locator(f'[data-node$=".{source.split("[")[0]}"]')
                expect(node).to_contain_text(width)
        self.finding(ids["live"], ids["live"])
        self.page.locator('#nx-path [data-hop-name$=".live"]').click()
        self.assertEqual(self.path_bits("Possible dependency"), ("rows[3][3:0]", "live[3:0]"))
        expect(self.inspector).to_contain_text("Selection may vary")
        self.signal("cdc_path_memory.rows")
        expect(self.inspector).to_contain_text("4 words × 8 bits")

    def test_write_guard_names_the_selected_mux_pin_and_the_alternate_receiver(self):
        rtl = next(c for c in port_writes.cases() if c[0] == "twins_False_True")[2]
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        for dest, conditional in (("sink", True), ("second", False), ("sink", True)):
            with self.subTest(dest=dest):
                row, = [r for r in report["crossings"] if r["source"] == "top.data"
                        and r["dest"] == "top." + dest + ".mem"]
                self.finding(row["id"], row["id"])
                mux = self.page.locator('#nx-path [data-hop-name="top.din"]')
                mux.click()
                expect(mux).to_contain_text("MUX true input" if conditional else "MUX data", timeout=1000)
                expect(self.inspector.locator(".nx-lines [aria-current]")).to_contain_text("write ? data : other")
                why = self.inspector.locator(".nx-write-guard")
                if conditional:
                    expect(why).to_contain_text("top.write = 1")
                    expect(why).to_contain_text("true input")
                else:
                    expect(why).to_have_count(0)

    def test_write_guard_follows_the_enable_and_restores_the_data_step(self):
        for group, data, control in ((port_writes.cases, "data", "wr"),
                                     (port_writes.packed_cases, "bundle", "bundle")):
            with self.subTest(source=data):
                rtl = next(c for c in group() if c[0] == "wrapper_read")[2]
                report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
                row, = [r for r in report["crossings"] if r["source"] == "top." + data
                        and r["dest"] == "top.sink.u_ram.mem"]
                self.finding(row["id"], row["id"])
                mux = self.page.locator('#nx-path [data-hop-name="top.make.din"]')
                mux.click()
                link = self.inspector.get_by_role("button", name="Follow enable")
                expect(link).to_be_visible(timeout=1000)
                link.click()
                expect(self.page.locator("#nx-current")).to_have_text(f"top.{control} → top.sink.u_ram.mem")
                expect(self.page.locator('#nx-path [aria-current="true"]')).to_have_attribute(
                    "data-hop-name", "top.make.write")
                expect(self.inspector).to_contain_text("Control dependency")
                expect(self.inspector.locator(".nx-lines [aria-current]")).to_contain_text("assign write = wr;")
                if data == control:
                    expect(self.page.locator("#nx-path")).to_contain_text("bundle[0]")
                self.page.locator("#nx-back").click()
                expect(mux).to_have_attribute("aria-current", "true")
                expect(link).to_be_visible()
                if data == control:
                    expect(self.page.locator("#nx-path")).to_contain_text("bundle[4]")

    def test_write_guard_does_not_offer_an_unrecorded_path_to_a_primary_input(self):
        rtl = next(c for c in port_writes.cases() if c[0] == "wires_read")[2]
        rtl = rtl.replace("wire write = wr;", "wire write = v[0];")
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        row, = [r for r in report["crossings"] if r["source"] == "top.data"]
        self.finding(row["id"], row["id"])
        self.page.locator('#nx-path [data-hop-name="top.din"]').click()
        expect(self.inspector.locator(".nx-write-guard")).to_contain_text("top.write = 1")
        expect(self.inspector.get_by_role("button", name="Follow enable")).to_have_count(0)

    def test_path_bits_separate_runtime_data_from_address_control(self):
        report = self.open_path("index")
        for source, kind in [("payload_q[3:0]", "Possible dependency"), ("address_q[1:0]", "Control dependency")]:
            with self.subTest(source=source):
                name = source.split("[")[0]
                row, = [r for r in report["crossings"] if r["source"].endswith("." + name)]
                self.finding(row["id"], row["id"])
                self.page.locator(f'#nx-path [data-hop-name$=".{name}"]').click()
                self.assertEqual(self.path_bits(kind), (source, "capture_q"))

    def test_indexed_read_paths_explain_index_direction_and_possible_mapping_changes(self):
        designs = {k: rtl for k, rtl, _ in indexed_cases()}
        for name, src, expected, review in (
            ("carry", "payload", ("2 → [2:1]", "3 → [3:2]"), True),
            ("carry", "addr", ("2 → [2:1]", "3 → [3:2]"), True),
            ("spaced_up", "payload", ("1 → [1:2]", "5 → [5:6]"), False),
        ):
            with self.subTest(name=name, src=src):
                report = self.open_report("cdc", "top", "--rtl-context", rtl=designs[name])
                row, = [r for r in report["crossings"] if r["source"] == "top." + src]
                self.finding(row["id"], row["id"])
                self.page.locator('#nx-path [data-hop-name="top.q"]').click()
                panel = self.page.locator("#nx-details .nx-windows")
                expect(panel).to_contain_text("index -: 2" if name == "carry" else "index +: 2")
                for text in expected:
                    expect(panel).to_contain_text(text)
                expect(panel.locator(".nx-window-review")).to_have_count(int(review))
                if src == "addr":
                    expect(panel.locator("button")).to_have_count(0)
                else:
                    panel.get_by_role("button", name=expected[-1]).click()
                    self.assertEqual(self.path_bits("Possible dependency"),
                                     ("payload" + expected[-1].split()[-1], "q[1:0]"))
                expect(self.inspector.locator(".nx-lines")).to_contain_text("q <= payload[")
                self.page.locator('#nx-path [data-hop-name="top.' + src + '"]').click()
                expect(panel).to_have_count(0)

    def test_indexed_read_links_all_direct_filter_windows_to_the_selected_graph_lane(self):
        path = BENCH.parent / "opentitan/spi_filter/filter.sv"
        report = self.open_report("cdc", "top", path=path)
        row, = [r for r in report["crossings"] if r["source"] == "top.cfg_q" and r["rule"] == "Ac_cdc01"]
        self.finding(row["id"], row["id"])
        self.page.locator('#nx-path [data-hop-name="top.cmd_filter"]').click()
        picker = self.inspector.get_by_label("Candidate read index")
        expect(picker.locator("option")).to_have_count(128)
        for idx in (254, 2, 0, 54):
            picker.select_option(str(idx))
            expect(picker).to_have_value(str(idx))
            self.assertEqual(self.path_bits("Possible dependency"),
                             (f"cfg_q[{idx + 1}:{idx}]", "cmd_filter[1:0]"))
            expect(self.inspector.locator(".nx-windows")).to_contain_text(f"→ [{idx + 1}:{idx}]")
        self.page.locator("#nx-route-select").select_option(index=1)
        expect(picker).to_have_value("2")

    def test_indexed_read_preview_never_relabels_a_permuted_launch_bus(self):
        path = BENCH.parent / "opentitan/spi_filter/filter.sv"
        rtl = path.read_text().replace("    always_ff @(posedge dst_clk",
                                       "    wire [255:0] flipped = {cfg_q[127:0], cfg_q[255:128]};\n"
                                       "    always_ff @(posedge dst_clk").replace("<= cfg_q[", "<= flipped[")
        report = self.open_report("cdc", "top", rtl=rtl)
        row, = [r for r in report["crossings"] if r["source"] == "top.cfg_q" and r["rule"] == "Ac_cdc01"]
        self.finding(row["id"], row["id"])
        self.page.locator('#nx-path [data-hop-name="top.cmd_filter"]').click()
        panel = self.inspector.locator(".nx-windows")
        expect(panel).to_contain_text("Operand preview")
        original = self.path_bits("Possible dependency")
        panel.get_by_label("Candidate read index").select_option("254")
        expect(panel).to_contain_text("→ [255:254]")
        self.assertEqual(self.path_bits("Possible dependency"), original)

    def test_path_bits_keep_variable_selections_local_to_the_branch(self):
        self.open_path("candidates")
        self.finding("rows_q", "VIOLATION-1")
        expect(self.page.locator("#nx-path")).to_contain_text("Variable selection")
        expect(self.page.locator("#nx-route-select option").first).to_contain_text("Data · [0][3:0]")
        self.page.locator('#nx-path [data-hop-name$=".selected"]').click()
        self.assertEqual(self.path_bits("Possible dependency"), ("rows_q[0][3:0]", "nibble_q[3:0]"))
        expect(self.inspector).to_contain_text("4 bit mappings")
        self.finding("payload_q", "VIOLATION-2")
        picker = self.page.locator("#nx-route-select")
        options = picker.locator("option").all_text_contents()
        for suffix, kind, source in [("[0]", "Possible dependency", "[3:0]"), ("[1]", "Lane mapping", "[3]")]:
            label, = [s for s in options if s.endswith(suffix)]
            picker.select_option(label=label)
            self.page.locator('#nx-path [data-hop-name$=".pair_q"]').click()
            self.assertEqual(self.path_bits(kind), ("payload_q" + source, "pair_q" + suffix))

    def test_path_separates_mux_inputs_and_explains_the_selected_crossing(self):
        report = self.open_path("logic", "--gui", "--rtl-context")
        for source, role, names in [
            ("payload_q", "data", ["payload_q", "forwarded", "masked", "chosen", "capture_q"]),
            ("select_q", "control", ["select_q", "chosen", "capture_q"]),
        ]:
            row, = [r for r in report["crossings"] if r["source"].endswith("." + source)]
            with self.page.expect_popup() as opened:
                self.page.locator(f'#nx-list [data-finding="{row["id"]}"]').click()
            win = opened.value
            win.set_default_timeout(3000)
            win.on("pageerror", lambda err: self.errors.append(str(err)))
            path = win.locator("#nx-path")
            self.assertEqual(path.locator("[data-hop-name]").evaluate_all("a=>a.map(b=>b.dataset.hopName)"),
                             ["cdc_path_logic." + name for name in names])
            expect(path).to_contain_text(row["source_domain"])
            expect(path).to_contain_text(row["dest_domain"])
            expect(path).to_contain_text("MUX select" if role == "control" else "MUX data")
            expect(win.locator(f'[data-edge][data-from="{row["source"]}"]')).to_have_attribute("data-kind", role)
            details = win.locator("#nx-details")
            expect(details).to_contain_text(row["rationale"])
            expect(details).to_contain_text(row["hold_check"]["reason"])
            path.locator('[data-hop-name="cdc_path_logic.chosen"]').click()
            expect(details.locator(".nx-lines [aria-current=true]")).to_contain_text("assign chosen = select_q ?")
            if role == "data":
                path.locator('[data-hop-name$=".payload_q"]').click()
                expect(details.locator(".nx-lines [aria-current=true]")).to_contain_text("payload_q <= data_i")
                step = path.locator('[data-hop-name="cdc_path_logic.masked"]')
                expect(step).to_contain_text("AND")
                step.click()
                win.locator('[data-node="cdc_path_logic.capture_q"]').click()
                expect(path).to_be_hidden()
                win.locator("#nx-back").click()
                expect(details.locator(".nx-lines [aria-current=true]")).to_contain_text("forwarded & mask_i")
            win.close()

    def test_path_recovers_child_ports_and_the_child_logic_site(self):
        self.open_path("hierarchy", "--rtl-context")
        path = self.page.locator("#nx-path")
        expect(path.locator("#nx-route-select")).to_have_count(0)
        steps = path.locator("[data-hop-name]")
        self.assertEqual(steps.evaluate_all("a=>a.map(b=>b.dataset.hopName)"),
                         ["cdc_path_hierarchy." + n for n in
                          ("payload_q", "u_filter.din", "u_filter.gated", "u_filter.dout", "filtered", "capture_q")])
        steps.nth(2).click()
        expect(self.inspector).to_contain_text("cdc_path_hierarchy.sv:3:")
        expect(self.inspector.locator(".nx-lines [aria-current=true]")).to_contain_text("assign gated = din & enable")
        self.scene.locator("[data-edge]").first.press("Enter")
        expect(steps).to_have_count(6)

    def test_path_explains_a_glitch_warning_even_with_a_synchronizer(self):
        self.open_report("cdc", "glitch", rtl="""
            module glitch(input logic a, b, d, mask, output logic q);
                logic launch, meta;
                always_ff @(posedge a) launch <= d;
                wire gated = launch & mask;
                always_ff @(posedge b) begin meta <= gated; q <= meta; end
            endmodule
        """)
        self.finding("Ac_cdc02", "CAUTION-1")
        expect(self.inspector).to_contain_text("glitch risk")
        self.scene.locator('[data-edge][data-from="glitch.launch"]').click()
        self.page.locator('[data-hop-name="glitch.gated"]').click()
        expect(self.inspector).to_contain_text("Synchronization · two_ff")
        expect(self.inspector).to_contain_text("glitch risk")

    def test_path_keeps_the_selected_reset_rule_when_following_the_link(self):
        report = self.open_report("cdc", "reset_pair", "--extended-checks", rtl="""
            module reset_pair(input logic clk, ra, rb, d, output logic q);
                logic payload;
                always_ff @(posedge clk or negedge ra) if (!ra) payload <= 0; else payload <= d;
                always_ff @(posedge clk or negedge rb) if (!rb) q <= 0; else q <= payload;
            endmodule
        """)
        rdc, = [r for r in report["crossings"] if r["rule"] == "Rdc_crossing"]
        self.finding("Rdc_crossing", rdc["id"])
        self.scene.locator('[data-edge][data-from="reset_pair.payload"]').click()
        self.page.locator('[data-hop-name="reset_pair.q"]').click()
        expect(self.inspector).to_contain_text("Rdc_crossing")
        expect(self.inspector).to_contain_text(rdc["rationale"])

    def test_path_marks_incomplete_fanin_without_losing_the_live_branch(self):
        report = self.open_path("partial", "--extended-checks", "--rtl-context")
        trace, = [r for r in report["crossings"] if r["rule"] == "Setup_trace"]
        self.assertIn("cdc_path_partial.capture_q", trace["path"])
        self.finding("Ac_cdc01", "VIOLATION-1")
        path = self.page.locator("#nx-path")
        expect(path).to_contain_text("Partial trace")
        expect(path).not_to_contain_text("feedback")
        path.locator('[data-hop-name$=".forwarded"]').click()
        expect(self.inspector).to_contain_text("incomplete")
        expect(self.inspector).to_contain_text("No synchronizer identified")
        expect(self.inspector).to_contain_text("feedback")
        self.inspector.get_by_role("button", name="Trace stopped at", exact=False).click()
        expect(self.inspector.locator('[aria-current=true]').filter(has_text="feedback ^ mask_i")).to_have_count(1)

    def test_deep_ram_bit_filter_checks_column_and_row_instead_of_the_envelope(self):
        rtl = ram_limits.design(4, 512, group=8)
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        for source in ("d", "mask"):
            row, = [r for r in report["crossings"] if r["source"] == "top." + source and r["dest"] == "top.mem"]
            self.finding(row["id"], row["id"])
            self.inspector.locator("#nx-bits-tab").click()
            self.inspector.get_by_label("Launch bit").fill("9" if source == "d" else "1")
            dest = self.inspector.get_by_label("Capture bit")
            item = self.inspector.locator("[data-mapping]")
            for index in ("[0][9]", "[511][9]", "[329][9]"):
                dest.fill(index)
                expect(item).to_have_count(1)
                expect(item).to_contain_text("mem[*][15:8]")
            dest.fill("[329][10]")
            expect(item).to_have_count(0 if source == "d" else 1)
            dest.fill("[329][7]")
            expect(item).to_have_count(0)
            dest.fill("[329][9]")
            item.click()
            expect(self.page.locator("#nx-path")).to_contain_text("mem[*][15:8]")
            expect(self.inspector).to_contain_text("512 words")

    def test_deep_ram_read_and_write_bit_filters_track_independent_words(self):
        rtl = ram_reads.copy().replace("<= mem[ra];", "<= {1'b0, mem[ra][2:1], 1'b0};")
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        row, = [r for r in report["crossings"] if r["source"] == "top.mem" and r["dest"] == "top.second"]
        self.finding(row["id"], row["id"])
        self.inspector.locator("#nx-bits-tab").click()
        launch = self.inspector.get_by_label("Launch bit")
        capture = self.inspector.get_by_label("Capture bit")
        item = self.inspector.locator("[data-mapping]")
        for src in ("[0][1]", "[256][1]", "[23][1]"):
            launch.fill(src)
            capture.fill("[329][1]")
            expect(item).to_have_count(1)
            expect(item).to_contain_text("mem[*][2:1]")
            expect(item).to_contain_text("second[*][2:1]")
        capture.fill("[329][2]")
        expect(item).to_have_count(0)
        capture.fill("")
        launch.fill("[23][3]")
        expect(item).to_have_count(0)
        launch.fill("[257][1]")
        expect(launch).to_have_attribute("aria-invalid", "true")
        launch.fill("[23][1]")
        capture.fill("[329][1]")
        item.click()
        expect(self.page.locator("#nx-path")).to_contain_text("mem[*][2:1]")
        expect(self.inspector).to_contain_text("257 words")
        expect(self.inspector).to_contain_text("512 words")

    def test_deep_ram_masked_read_uses_rtl_rows_and_word_width(self):
        for descending, expr, label, included, absent in (
            (False, "{idx[9:1],1'b0}", "[0,2,…,1022]", (0, 666, 1022), (1, 665, 1023)),
            (True, "{idx[9:1],1'b1}", "[1023,1021,…,1]", (1, 665, 1023), (0, 666, 1022)),
            (False, "{1'b1,idx[8:0]}", "[512:1023]", (512, 777, 1023), (0, 511)),
        ):
            with self.subTest(descending=descending, expr=expr):
                rtl = ram_addresses.design(1024, expr, "net", descending)
                report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
                row, = [r for r in report["crossings"] if r["source"] == "top.mem" and r["dest"] == "top.q"]
                self.finding(row["id"], row["id"])
                pin = "mem" + label + "[7:0]"
                expect(self.page.locator("#nx-path")).to_contain_text(pin)
                node = self.page.locator('g[data-node="top.mem"]')
                self.assertIn(pin, node.get_attribute("aria-label") or "")
                self.assertIn(pin, node.locator("text").all_text_contents())
                self.inspector.locator("#nx-bits-tab").click()
                expect(self.inspector).not_to_contain_text("[*]")
                expect(self.inspector).to_contain_text("512 of 1,024 words")
                launch = self.inspector.get_by_label("Launch bit")
                capture = self.inspector.get_by_label("Capture bit")
                item = self.inspector.locator("[data-mapping]")
                capture.fill("5")
                for index in included:
                    launch.fill(f"[{index}][5]")
                    expect(item).to_have_count(1)
                    expect(item).to_contain_text(pin)
                for index in absent:
                    launch.fill(f"[{index}][5]")
                    expect(item).to_have_count(0)
                launch.fill(f"[{included[0]}][4]")
                expect(item).to_have_count(0)

    def test_deep_ram_single_read_mapping_has_a_launch_filter(self):
        rtl = ram_limits.design(1, 512, group=8, loop=False).replace(
            "assign q = mem[addr];", "always_ff @(posedge src) q <= mem[addr];")
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        row, = [r for r in report["crossings"] if r["source"] == "top.mem" and r["dest"] == "top.q"]
        self.finding(row["id"], row["id"])
        expect(self.page.locator("#nx-path")).to_contain_text("mem[*][7:0]")
        self.inspector.locator("#nx-bits-tab").click()
        self.inspector.get_by_label("Launch bit").fill("[185][4]")
        dest = self.inspector.get_by_label("Capture bit")
        dest.fill("4")
        item = self.inspector.locator("[data-mapping]")
        expect(item).to_have_count(1)
        expect(item).to_contain_text("Aligned")
        dest.fill("3")
        expect(item).to_have_count(0)

    def test_ram_limit_opens_the_masked_write_from_the_partial_crossing(self):
        report = self.open_report("cdc", "top", "--extended-checks", "--rtl-context", rtl=ram_limits.design(17, 256))
        row, = [r for r in report["crossings"] if r["source"] == "top.d" and r["dest"] == "top.mem"]
        self.finding(row["id"], row["id"])
        expect(self.page.locator("#nx-path")).to_contain_text("Partial trace")
        expect(self.inspector).to_contain_text("memory write projection limit of 4,096")
        self.inspector.get_by_role("button", name="Trace stopped at", exact=False).click()
        expect(self.inspector.locator("[aria-current=true]").filter(has_text="mem[idx]")).to_have_count(1)

    def test_partial_inputs_distinguish_retained_mappings_from_a_lossy_sibling(self):
        rtl = (BENCH.parent / "cdc_structural/routes/limits.sv").read_text()
        report = self.open_report("cdc", "top", "--extended-checks", "--rtl-context", rtl=rtl)
        row, = [r for r in report["crossings"] if r["source"] == "top.tag_q" and r["dest"] == "top.wide_q"]
        self.finding(row["id"], row["id"])
        path = self.page.locator("#nx-path")
        expect(path).to_contain_text("Example path")
        expect(path).not_to_contain_text("Partial trace")
        expect(self.inspector).to_contain_text("Bit mappings retained for this FF pair")
        self.inspector.locator("#nx-path-tab").click()
        expect(self.inspector).to_contain_text("Bit mappings retained for this FF pair")
        expect(self.inspector).not_to_contain_text("Multiple branches")
        tab = self.inspector.get_by_role("button", name="Partial inputs · 1", exact=True)
        tab.click()
        details = self.inspector.locator("#nx-details")
        expect(details).to_contain_text("top.wide_q")
        expect(details).not_to_contain_text("top.tag_q")
        source = details.get_by_role("button", name="top.word_q", exact=False)
        expect(source).to_contain_text("src_clk")
        expect(source).to_contain_text("FF data")
        expect(source).to_contain_text("2 mappings")
        source.click()
        expect(path).to_contain_text("Partial trace")
        expect(path).to_contain_text("word_q")
        expect(details).not_to_contain_text(row["id"])
        expect(details).not_to_contain_text("Bit mappings retained")
        self.page.locator("#nx-back").click()
        expect(tab).to_have_attribute("aria-pressed", "true")
        expect(path).to_contain_text("tag_q")
        details.get_by_role("button", name="Trace stopped at", exact=False).click()
        expect(details.locator("[aria-current=true]").filter(has_text="spread, tag_q")).to_have_count(1)

    def test_partial_inputs_preserve_a_control_filter_on_back(self):
        rtl = (BENCH.parent / "cdc_structural/routes/pages/guards.sv").read_text()
        rtl = rtl.replace("[addr] = {2{data[j]}}", "[addr][0] = data[j]")
        self.open_report("cdc", "top", "--extended-checks", rtl=rtl)
        self.signal("top.q")
        self.inspector.get_by_role("button", name="Partial inputs · 20", exact=True).click()
        query = self.inspector.get_by_placeholder("Filter partial inputs")
        query.fill("G[12]")
        source = self.inspector.get_by_role("button", name="top.g[12].valid", exact=False)
        expect(source).to_contain_text("FF control")
        expect(self.inspector.get_by_role("button", name="top.g[11].valid", exact=False)).to_have_count(0)
        source.click()
        expect(self.page.locator("#nx-path")).to_contain_text("Partial trace")
        self.page.locator("#nx-back").click()
        expect(query).to_have_value("G[12]")
        expect(source).to_be_visible()

    def test_arrival_probe_follows_the_trigger_and_replays_the_condition(self):
        report = self.open_report("cdc", "top", "--rtl-context", rtl=Correlated("inline", "closed_high").rtl)
        for source in ("top.d", "top.p", "top.u"):
            row, = [r for r in report["crossings"] if r["source"] == source and r["dest"] == "top.snapshot"]
            self.finding(row["id"], row["id"])
            tab = self.inspector.get_by_role("button", name="Arrivals", exact=True)
            if source == "top.u":
                expect(tab).to_have_count(0)
                continue
            tab.click()
            panel = self.inspector.locator(".nx-arrival")
            expect(panel).to_contain_text("unproven")
            expect(panel).to_contain_text("top.snapshot")
            expect(panel).to_contain_text("synthesized")
            expect(panel.locator(".nx-pulse-row")).to_have_count(2 if source == "top.d" else 1)
            expect(panel.locator(".nx-pulse-row").first.locator(".nx-level")).to_have_text(["1", "0", "1"])
            if source == "top.d":
                expect(panel.locator(".nx-pulse-row").last.locator(".nx-level")).to_have_text(["1", "1", "1"])
                expect(panel.locator('[data-follow="top.d"]')).to_contain_text("Condition")
            expect(panel.locator("output")).to_contain_text("@1=1")
            expect(panel.locator("output")).to_contain_text("@2=0")
            panel.locator('[data-arrival="2"]').click()
            expect(panel.locator("output")).to_contain_text("@2=1")
            trigger = panel.locator('[data-follow="top.p"]')
            expect(trigger).to_contain_text("Trigger")
            trigger.click()
            expect(self.page.locator("#nx-current")).to_have_text("top.p")
            self.page.locator("#nx-back").click()
            expect(tab).to_have_attribute("aria-pressed", "true")
            expect(panel.locator('[data-arrival="2"]')).to_have_attribute("aria-pressed", "true")

    def test_arrival_probe_shows_four_ordered_copies_and_the_full_report(self):
        report = self.open_report("cdc", "top", "--rtl-context", rtl=Correlated("inline", "guard").rtl)
        row, = [r for r in report["crossings"] if r["source"] == "top.a1" and r["dest"] == "top.snapshot"]
        self.finding(row["id"], row["id"])
        self.inspector.get_by_role("button", name="Arrivals", exact=True).click()
        panel = self.inspector.locator(".nx-arrival")
        expect(panel.locator("[data-arrival]")).to_have_count(5)
        expect(panel.locator("code")).to_contain_text("@4")
        panel.locator('[data-arrival="0"]').click()
        expect(panel.locator("output")).to_contain_text("@4=0")
        self.page.locator("#nx-report").click()
        hold = self.page.locator("#detail-hold")
        expect(hold).to_contain_text("top.p")
        expect(hold).to_contain_text("top.a1")
        expect(hold).to_contain_text(row["hold_check"]["arrival_probe"]["d"])
        expect(hold).to_contain_text(row["hold_check"]["arrival_probe"]["flipped_d"])

    def test_fsm_independence_and_route_delay_are_distinct(self):
        rtl = next(rtl for name, rtl, _ in fsm_influence_cases() if name == "start_lead")
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        row, = report["crossings"]
        self.finding("Ac_cdc01", row["id"])
        expect(self.inspector).to_contain_text("settled D")
        expect(self.inspector).to_contain_text("arrival")
        expect(self.inspector).to_contain_text("unproven")
        self.inspector.locator("#nx-path-tab").click()
        expect(self.inspector).to_contain_text("settled D")
        expect(self.inspector).to_contain_text("glitch")

    def test_rtl_byte_column_selects_the_exact_use_and_scrolls_only_the_excerpt(self):
        # The read follows wide characters, a tab and an earlier write to the same variable.
        pad = "/* " + "이전 값 🌑 " * 22 + "*/\t"
        rtl = undriven().rtl.replace("q <= v[1]", pad + "q <= v[1]")
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        row, = report["crossings"]
        self.finding("Setup_task", row["id"])
        line = rtl.splitlines()[row["dest_line"] - 1]
        self.assertEqual(row["dest_column"], len(line.split("v[1]")[0].encode()) + 1)
        for box in (self.page.locator("#nx-empty"), self.inspector):
            if box is self.inspector:
                box.get_by_role("button", name="Local value", exact=False).click()
                expect(box.locator(".nx-lines").first.locator("mark")).to_have_text("receive")
            code = box.locator(".nx-lines").last
            mark = code.locator("mark")
            expect(mark).to_have_text("v[1]")
            self.assertEqual(code.locator("[aria-current=true] code").text_content(), line)
            expect(mark).to_be_in_viewport(ratio=1)
            self.assertGreater(code.evaluate("e => e.scrollLeft"), 0)
            expect(code.locator("span").first).to_be_in_viewport(ratio=1)
            expect(code.locator("[aria-current=true] span")).to_be_in_viewport(ratio=1)
            expect(code.locator("code").last).to_be_in_viewport(ratio=1)
        self.assertEqual(self.page.evaluate("[scrollX, scrollY]"), [0, 0])

    def test_local_value_shows_the_unassigned_slice(self):
        rtl = undriven().rtl
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        row, = report["crossings"]
        self.finding("Setup_task", row["id"])
        expect(self.scene.locator("[data-node]")).to_have_count(0)
        expect(self.page.locator("#nx-empty")).to_contain_text("Local value unknown")
        expect(self.page.locator("#nx-empty")).to_contain_text("top.receive.v")
        expect(self.page.locator("#nx-empty [aria-current=true]")).to_contain_text("q <= v[1]")
        self.inspector.get_by_role("button", name="Local value", exact=False).click()
        excerpts = self.inspector.locator(".nx-lines [aria-current=true]")
        expect(excerpts).to_have_count(2)
        expect(excerpts.first).to_contain_text("receive(p, t)")
        expect(excerpts.last).to_contain_text("q <= v[1]")
        expect(self.inspector).not_to_contain_text("Shared write")

    def test_proof_scope_keeps_a_structural_warning_in_both_views(self):
        design = BENCH.parent / "opentitan/hold_usb_startup"
        mode = self.work / "fixed.sgdc"
        mode.write_text((design / "clocks.sgdc").read_text() + "set_case_analysis -name vbus -value 0\n")
        report = self.open_report("cdc", "usb_startup", "--rtl-context", "-D", "DIRECT", "--sgdc", mode,
                                  path=design / "usb_startup.sv")
        row, = report["crossings"]
        self.assertEqual(row["category"], "CAUTION")
        self.finding(row["id"], row["id"])
        label = "Sender keeps its reset value"
        expect(self.inspector).to_contain_text(label)
        expect(self.inspector).not_to_contain_text("Data-hold · proven")
        self.page.locator("#nx-search").fill("reset_invariant")
        expect(self.page.locator("#nx-list [data-finding]")).to_have_count(1)
        self.page.locator("#nx-report").click()
        expect(self.page.locator("#detail-hold")).to_contain_text(label)
        expect(self.page.locator("#detail-hold")).not_to_contain_text("Data-hold proven")

    def test_control_exclusion_is_distinct_from_data_hold_in_both_views(self):
        report = self.open_report("cdc", "top", "--rtl-context", rtl=dict(arrival_cases())["repeated_not"])
        row, = [r for r in report["crossings"] if r["source"] == "top.t"]
        self.finding(row["id"], row["id"])
        expect(self.page.locator("#nx-list")).to_contain_text("path excluded")
        expect(self.inspector).to_contain_text("CDC path · excluded")
        expect(self.inspector).to_contain_text("control input")
        expect(self.inspector).to_contain_text("synthesis")
        expect(self.inspector).not_to_contain_text("Data-hold · proven")
        self.page.locator("#nx-report").click()
        expect(self.page.locator("#detail-hold")).to_contain_text("CDC path excluded.")
        expect(self.page.locator("#detail-hold")).not_to_contain_text("Data-hold proven")

    def test_indexed_write_notice_links_the_argument_to_the_failing_address(self):
        report = self.open_report("cdc", "top", "--rtl-context", rtl=nested_write("inside"))
        notice, = [r for r in report["crossings"] if r["rule"] == "Setup_task"]
        self.finding("Setup_task", notice["id"])
        panel = self.page.locator("#nx-empty")
        expect(panel).to_contain_text("Argument value unresolved")
        expect(panel).to_contain_text("Indexed write")
        expect(panel.locator("[aria-current=true]")).to_contain_text("saved[idx] = mark(lo)")
        self.inspector.get_by_role("button", name="Indexed write", exact=False).click()
        expect(self.inspector.locator(".nx-lines mark").last).to_have_text("idx")

    def test_unresolved_task_write_shows_the_sampled_expression(self):
        report = self.open_report("cdc", "top", "--rtl-context", rtl=next(dynamic_loop_cases()).rtl)
        row, = report["crossings"]
        self.finding("Setup_task", row["id"])
        expect(self.scene.locator("[data-node]")).to_have_count(0)
        panel = self.page.locator("#nx-empty")
        expect(panel).to_contain_text("Register write unresolved")
        expect(panel).to_contain_text("top.q")
        expect(panel).to_contain_text("Loop condition")
        expect(panel.locator("[aria-current=true]")).to_contain_text("i < (l ? 3 : 2)")
        self.inspector.get_by_role("button", name="Sampled value", exact=False).click()
        excerpts = self.inspector.locator(".nx-lines [aria-current=true]")
        expect(excerpts).to_have_count(2)
        expect(excerpts.first).to_contain_text("receive(p, t, u)")
        expect(excerpts.last).to_contain_text("q <= choose(r, l, z)")
        expect(self.inspector).not_to_contain_text("Shared write")

    def test_rtl_resize_keeps_the_call_and_condition_in_view(self):
        self.page.set_viewport_size({"width": 1440, "height": 800})
        rtl = next(dynamic_loop_cases()).rtl.replace("receive(p, t, u)", "         receive(p, t, u)")
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        notice, = report["crossings"]
        self.finding("Setup_task", notice["id"])
        self.inspector.get_by_role("button", name="Loop condition", exact=False).click()
        marks = self.inspector.locator(".nx-lines mark")
        expect(marks).to_have_count(2)
        expect(marks.first).to_have_text("receive")
        expect(marks.first).to_be_in_viewport(ratio=1)
        self.page.set_viewport_size({"width": 1010, "height": 800})
        expect(marks.first).to_be_in_viewport(ratio=1)
        expect(marks.last).to_be_in_viewport(ratio=1)
        self.assertEqual(self.page.evaluate("[scrollX, scrollY]"), [0, 0])

    def test_unresolved_task_local_links_the_loop_condition_to_the_assignment(self):
        rtl = next(dynamic_loop_cases()).rtl.replace("q <= choose(r, l, z);",
                                                      "logic v; v = choose(r, l, z); q <= v;")
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        notice, = report["crossings"]
        self.finding("Setup_task", notice["id"])
        panel = self.page.locator("#nx-empty")
        expect(panel).to_contain_text("Local assignment unresolved")
        expect(panel).to_contain_text("top.receive.v")
        expect(panel.locator("[aria-current=true]")).to_contain_text("i < (l ? 3 : 2)")
        self.inspector.get_by_role("button", name="Loop condition", exact=False).click()
        current = self.inspector.locator(".nx-lines [aria-current=true]")
        expect(current).to_have_count(2)
        expect(current.first).to_contain_text("receive(p, t, u)")
        expect(current.last).to_contain_text("i < (l ? 3 : 2)")
        picker = self.inspector.get_by_label("Local assignment RTL location")
        picker.select_option(index=0)
        expect(current.last).to_contain_text("v = choose(r, l, z)")

    def test_unresolved_task_argument_explains_the_stop_without_embedded_rtl(self):
        rtl = next(dynamic_loop_cases()).rtl.replace("receive(input logic r, l, z)", "receive(input logic a)")
        rtl = rtl.replace("q <= choose(r, l, z);", "q <= a;").replace("receive(p, t, u)", "receive(choose(p, t, u))")
        report = self.open_report("cdc", "top", rtl=rtl)
        notice, = report["crossings"]
        self.finding("Setup_task", notice["id"])
        panel = self.page.locator("#nx-empty")
        expect(panel).to_contain_text("Argument value unresolved")
        expect(panel).to_contain_text("top.receive.a")
        expect(panel).to_contain_text("Loop condition")
        expect(panel.locator(".nx-lines")).to_have_count(0)
        expect(self.inspector).to_contain_text("Argument value")
        expect(self.inspector).to_contain_text("Loop condition")
        expect(self.inspector).not_to_contain_text("Register write unresolved")

    def test_order_conflict_shows_caller_and_shared_write(self):
        rtl = next(order_probes()).rtl
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        notice, = [r for r in report["crossings"] if r["rule"] == "Setup_task"]
        self.finding("Setup_task", notice["id"])
        expect(self.scene.locator("[data-node]")).to_have_count(0)
        expect(self.page.locator("#nx-empty")).to_contain_text("Argument order")
        expect(self.page.locator("#nx-empty")).to_contain_text("top.saved")
        expect(self.page.locator("#nx-empty [aria-current=true]")).to_contain_text("saved = a;")
        self.inspector.get_by_role("button", name="Shared write", exact=False).click()
        excerpts = self.inspector.locator(".nx-lines [aria-current=true]")
        expect(excerpts).to_have_count(2)
        expect(excerpts.first).to_contain_text("receive(pick(saved, store(p)), t)")
        expect(excerpts.last).to_contain_text("function automatic logic store")
        expect(self.inspector).not_to_contain_text("Task body")

    def test_task_limit_shows_the_call_instead_of_drawing_a_synthetic_register_path(self):
        rtl = next(case.rtl for case in bounded_tasks() if case.name == "expanding_reads")
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        row, = report["crossings"]
        stop = rtl.splitlines()[row["dest_line"] - 1].strip()
        self.assertEqual(stop, "v = (v | l) & (v & l);")
        self.finding("Setup_task", row["id"])
        expect(self.scene.locator("[data-node]")).to_have_count(0)
        expect(self.page.locator("#nx-empty")).to_contain_text("top.mix")
        expect(self.inspector).to_contain_text("may be missing")
        self.assertEqual(row["task_limit"], {"kind": "expressions", "limit": 16384})
        expect(self.inspector).to_contain_text("--deep-tasks")
        expect(self.page.locator("#nx-empty [aria-current=true]")).to_contain_text(stop)
        self.inspector.get_by_role("button", name="Task call", exact=False).click()
        excerpts = self.inspector.locator(".nx-lines [aria-current=true]")
        expect(excerpts).to_have_count(2)
        expect(excerpts.first).to_contain_text("mix(p, t)")
        expect(excerpts.last).to_contain_text(stop)
        self.page.locator("#nx-level").select_option("review")
        expect(self.page.locator("#nx-list [data-finding]")).to_have_count(1)

    def test_deep_task_retry_exposes_both_sources_or_explains_the_new_stop(self):
        rtl = next(case.rtl for case in bounded_tasks() if case.name == "expanding_reads")
        report = self.open_report("cdc", "top", "--deep-tasks", rtl=rtl)
        self.assertCountEqual([(r["source"], r["dest"], r["category"]) for r in report["crossings"]],
                              [("top.p", "top.q", "VIOLATION"), ("top.t", "top.q", "VIOLATION")])
        step = "v = (v | l) & (v & l);"
        report = self.open_report("cdc", "top", "--deep-tasks", rtl=rtl.replace(step, step + "\n        " + step))
        row, = report["crossings"]
        self.assertEqual(row["task_limit"], {"kind": "expressions", "limit": 524288})
        self.finding("Setup_task", row["id"])
        expect(self.inspector).to_contain_text("Inspect the call site")
        expect(self.inspector).not_to_contain_text("--deep-tasks")

    def test_trace_setup_follows_an_actual_affected_ff(self):
        report = self.open_path("partial", "--extended-checks", "--rtl-context")
        trace, = [r for r in report["crossings"] if r["rule"] == "Setup_trace"]
        self.finding("Setup_trace", trace["id"])
        expect(self.scene.locator('[data-node$=".capture_q"]')).to_have_count(1)
        expect(self.scene.locator('[data-node$=".payload_q"]')).to_have_count(1)
        expect(self.scene.locator('[data-node="bit routes"]')).to_have_count(0)
        expect(self.inspector).to_contain_text("feedback")
        self.inspector.locator('[data-follow$=".capture_q"]').last.click()
        expect(self.page.locator("#nx-current")).to_have_text("cdc_path_partial.capture_q")
        expect(self.inspector).to_contain_text("feedback")

    def test_missing_route_keeps_the_limit_and_source_in_the_inspector(self):
        rtl = (BENCH.parent / "cdc_structural/routes/distinct.sv").read_text()
        report = self.open_report("cdc", "top", "--rtl-context", rtl=rtl)
        alert, = [r for r in report["crossings"] if r["source"] == "top.tag_q" and r["dest"] == "top.first_q"]
        self.finding(alert["id"], alert["id"])
        path = self.page.locator("#nx-path")
        expect(path).to_contain_text("no ordered path")
        expect(path).to_contain_text("4,096")
        expect(self.inspector).to_contain_text("4,096")
        self.inspector.get_by_role("button", name="Trace stopped at", exact=False).click()
        expect(self.inspector.locator('[aria-current=true]').filter(has_text="words, tag_q")).to_have_count(1)

    def test_path_points_to_the_condition_that_reads_the_control(self):
        self.open_path("guard", "--rtl-context")
        path = self.page.locator("#nx-path")
        expect(path).to_contain_text("Invert")
        path.locator('[data-hop-name$=".capture_q"]').click()
        expect(self.inspector).to_contain_text("Condition")
        expect(self.inspector.locator(".nx-lines [aria-current=true]")).to_contain_text("if (blocked)")

    def test_path_labels_case_control_without_inventing_an_if(self):
        self.open_report("cdc", "decoder", "--rtl-context", rtl="""
            module decoder(input logic src, dst, d, enable_i, output logic q);
                logic enable_q, decoded;
                always_ff @(posedge src) enable_q <= enable_i;
                always_comb unique case (enable_q)
                    1'b1: decoded = d;
                    default: decoded = 0;
                endcase
                always_ff @(posedge dst) q <= decoded;
            endmodule
        """)
        step = self.page.locator('[data-hop-name="decoder.decoded"]')
        step.click()
        expect(step.locator("small")).to_have_text("Condition")
        expect(self.inspector.locator(".nx-lines [aria-current=true]")).to_contain_text("unique case")

    def test_path_does_not_serialize_parallel_or_disabled_branches(self):
        self.open_path("parallel")
        path = self.page.locator("#nx-path")
        expect(path).to_contain_text("Example path")
        names = path.locator("[data-hop-name]").evaluate_all("a=>a.map(b=>b.dataset.hopName.split('.').pop())")
        self.assertIn(names, [["payload_q", branch, "combined", "capture_q"]
                              for branch in ("left_branch", "right_branch")])
        path.locator('[data-hop-name$=".combined"]').click()
        expect(self.inspector).to_contain_text("--rtl-context")
        expect(self.inspector.locator(".nx-lines")).to_have_count(0)

    def test_path_selects_either_live_branch_at_reconvergence(self):
        self.open_path("parallel", "--rtl-context")
        path = self.page.locator("#nx-path")
        picker = path.locator("#nx-route-select")
        expect(picker).to_be_visible()
        choices = picker.locator("option").all_text_contents()
        self.assertEqual(len(choices), 2)
        expect(path).not_to_contain_text("disabled")
        for branch, enable in [("left_branch", "left_en"), ("right_branch", "right_en")]:
            choice, = [label for label in choices if branch in label]
            self.assertIn("Data", choice)
            picker.select_option(label=choice)
            names = path.locator("[data-hop-name]").evaluate_all("a=>a.map(b=>b.dataset.hopName.split('.').pop())")
            self.assertEqual(names, ["payload_q", branch, "combined", "capture_q"])
            path.locator(f'[data-hop-name$=".{branch}"]').click()
            expect(self.inspector.locator(".nx-lines [aria-current=true]")).to_contain_text(
                f"assign {branch} = payload_q & {enable}")

    def test_path_switches_mixed_roles_and_restores_the_selected_route(self):
        self.open_path("mixed", "--rtl-context")
        path = self.page.locator("#nx-path")
        picker = path.locator("#nx-route-select")
        expect(picker).to_be_visible()
        choices = picker.locator("option").all_text_contents()
        self.assertEqual(len(choices), 2)
        data, = [label for label in choices if "data_branch" in label and "Data" in label]
        control, = [label for label in choices if "control_branch" in label and "Control" in label]
        link = self.scene.locator('[data-edge][data-from="cdc_path_mixed.payload_q"]')
        picker.select_option(label=data)
        expect(link).to_have_attribute("data-kind", "data")
        expect(link.locator(".nx-wire")).to_have_attribute("stroke-dasharray", "")
        expect(path.locator("strong small")).to_have_text("Data")
        expect(path.locator('[data-hop-name$=".chosen"]')).to_contain_text("MUX data")
        active = self.inspector.locator(".nx-lines [aria-current=true]")
        path.locator('[data-hop-name$=".masked"]').click()
        expect(active).to_contain_text("assign masked = data_branch & mask_i")
        self.assertEqual(self.path_bits("Lane mapping"), ("payload_q[0]", "capture_q"))
        # The old capture step lies past the end of the shorter control route.
        path.locator('[data-hop-name$=".capture_q"]').click()
        picker.select_option(label=control)
        expect(self.page.locator("#nx-path-tab")).to_have_attribute("aria-pressed", "true")
        expect(path.locator("strong small")).to_have_text("Control")
        expect(link).to_have_attribute("data-kind", "control")
        expect(link.locator(".nx-wire")).to_have_attribute("stroke-dasharray", "9 4")
        expect(self.page.locator("#nx-hint")).to_contain_text("Dashed control")
        expect(path.locator('[data-hop-name$=".chosen"]')).to_contain_text("MUX select")
        names = path.locator("[data-hop-name]").evaluate_all("a=>a.map(b=>b.dataset.hopName.split('.').pop())")
        self.assertEqual(names, ["payload_q", "control_branch", "chosen", "capture_q"])
        path.locator('[data-hop-name$=".control_branch"]').click()
        expect(active).to_contain_text("assign control_branch = payload_q[1] | enable_i")
        self.assertEqual(self.path_bits("Control dependency"), ("payload_q[1]", "capture_q"))
        self.scene.locator('[data-node="cdc_path_mixed.capture_q"]').click()
        expect(path).to_be_hidden()
        self.page.locator("#nx-back").click()
        expect(picker.locator("option:checked")).to_have_text(control)
        expect(path.locator('[data-hop-name$=".control_branch"]')).to_have_attribute("aria-current", "true")
        expect(active).to_contain_text("assign control_branch = payload_q[1] | enable_i")
        self.assertEqual(self.path_bits("Control dependency"), ("payload_q[1]", "capture_q"))

        link.press("Enter")
        expect(picker.locator("option:checked")).to_have_text(control)
        expect(link).to_have_attribute("data-kind", "control")
        self.page.locator("#nx-path-tab").click()
        expect(active).to_contain_text("assign control_branch = payload_q[1] | enable_i")

    def test_wide_register_keeps_instance_and_width_separate(self):
        self.open_report("cdc", "wide", rtl="""
            module fifo(input logic src, dst, input logic [419:0] data, output logic [419:0] q);
                logic [419:0] storage;
                always_ff @(posedge src) storage <= data;
                always_ff @(posedge dst) q <= storage;
            endmodule
            module wide(input logic src, dst, input logic [419:0] data, output logic [419:0] q);
                fifo g_storage_mux(.*);
            endmodule
        """)
        name = "wide.g_storage_mux.storage"
        self.signal(name)
        header = self.scene.locator(f'[data-node="{name}"] text[y="23"]')
        expect(header).to_have_count(3)
        gap = header.evaluate_all("""labels => {
            const [,instance,width] = labels.map(label => label.getBBox());
            return width.x - instance.x - instance.width;
        }""")
        self.assertGreaterEqual(gap, 6)

    def test_cdc_parallel_receivers_and_contract_are_not_register_chains(self):
        report = self.open_report("cdc", "birch", "--sgdc", BENCH / "receiver.sgdc",
                                  "--extended-checks", "--data-delivery", BENCH / "source.yaml")
        self.assertEqual(json.loads(self.page.locator("#report-data").text_content() or "{}"), report)
        port, = [row for row in report["crossings"] if row["rule"] == "Port_input"]
        self.finding("Port_input", port["id"])
        expect(self.page.locator("#nx-path")).to_be_hidden()
        edges = self.scene.locator('[data-edge][data-kind="receiver"]')
        self.assertEqual(len(port["path"]), 8)
        self.assertCountEqual(edges.evaluate_all("es => es.map(e => [e.dataset.from, e.dataset.to])"),
                              [[port["source"], dest] for dest in port["path"]])
        # Wide fanout uses compact rows so the clocks stay legible at the fitted zoom.
        self.assertGreaterEqual(self.scene.locator('[data-node="birch.meta"] text').last.evaluate(
            "t => t.getScreenCTM().a * parseFloat(getComputedStyle(t).fontSize)"), 10)
        contract, = [row for row in report["crossings"] if row["rule"] == "Data_delivery"]
        self.finding("Data_delivery", contract["id"])
        edge = self.scene.locator('[data-from="birch.msg"][data-to="birch.result"]')
        expect(edge).to_have_attribute("data-kind", "finding")
        expect(self.page.locator("#nx-path")).to_be_hidden()
        self.page.set_viewport_size({"width": 414, "height": 896})
        for panel in (self.scene, self.inspector):
            self.assertLessEqual(panel.evaluate("el => el.getBoundingClientRect().right"), 414)
        self.page.locator("#nx-report").click()
        self.page.locator("#search-input").fill(port["id"])
        expect(self.page.locator("#trace-path .arrow")).to_have_count(1)
        self.page.locator("#trace-path button").click()
        expect(edges).to_have_count(8)

    def test_capture_role_separates_mux_selection_from_data(self):
        case = next(c for c in capture_roles() if c.name == "separate_index")
        report = self.open_report("cdc", "top", "--rtl-context", rtl=case.rtl())
        for row in report["crossings"]:
            self.finding(row["id"], row["id"])
            self.inspector.locator("#nx-evidence-tabs button", has_text="Events").click()
            marker = self.page.locator("#nx-details .nx-window .nx-capture")
            if row["source"] == "top.sel":
                expect(marker).to_contain_text("q[0] uses sel as control")
                marker.click()
                expect(self.page.locator("#nx-details li[aria-current=step]")).to_contain_text(
                    "q[0] depends on control signal sel")
            else:
                expect(marker).to_contain_text("q[0] samples data")

    def test_long_capture_window_pages_back_to_the_first_step(self):
        src = BENCH.parent / "data_hold/direct/late.sv"
        report = self.open_report("cdc", "late", "--data-hold-direct", "late.stage1", path=src)
        row, = [r for r in report["crossings"] if r.get("hold_check")]
        self.finding("Ac_cdc04", row["id"])
        self.inspector.locator("#nx-evidence-tabs button", has_text="Events").click()
        details = self.page.locator("#nx-details")
        pages = details.locator(".nx-window-pages")
        items = details.locator(".nx-replay li")
        self.assertEqual(len(row["hold_check"]["trace"]), 92)
        for start, end in ((53, 92), (13, 52), (1, 12)):
            expect(pages).to_contain_text(f"{start}–{end} of 92")
            expect(items).to_have_count(end - start + 1)
            expect(items.first).to_have_text(row["hold_check"]["trace"][start-1])
            if start > 1:
                pages.get_by_text("Earlier").click()
        expect(pages.get_by_text("Earlier")).to_be_disabled()
        pages.get_by_text("Later").click()
        expect(pages).to_contain_text("13–52 of 92")
        details.locator('.nx-window button[data-step="91"]').click()
        expect(items.last).to_have_text(row["hold_check"]["trace"][-1])
        expect(details.locator('li[aria-current="step"]')).to_contain_text("word_q[0]")
        expect(pages.get_by_text("Later")).to_be_disabled()

    def test_capture_window_uses_the_visible_trace_and_its_own_vcd(self):
        src = BENCH.parent / "opentitan/hold_usb_startup"
        report = self.open_report("cdc", "usb_startup", "--sgdc", src / "open.sgdc",
                                  "--data-hold-direct", "usb_startup.stage1", "--data-hold-periodic",
                                  "--data-hold-vcd", "waves", "--rtl-context", path=src / "usb_startup.sv")
        row, = report["crossings"]
        self.finding("Ac_cdc04", row["id"])
        check = row["hold_check"]
        details = self.page.locator("#nx-details")
        for name, evidence, steps in (("Events", check, [9, 10]), ("Periodic", check["periodic"], [11, 13, 14])):
            self.inspector.locator("#nx-evidence-tabs button", has_text=name).click()
            bar = details.locator(".nx-window")
            expect(bar).to_contain_text("link_state_q[0]")
            expect(bar).to_contain_text("stage1[0]")
            expect(details).to_contain_text(evidence["vcd"])
            if name == "Events":
                expect(bar).to_contain_text("No earlier sys_clk edge")
            else:
                expect(details).not_to_contain_text(check["vcd"])
            buttons = bar.locator("button")
            self.assertEqual([int(k) for k in buttons.evaluate_all("els=>els.map(e=>e.dataset.step)")], steps)
            for index, step in enumerate(steps):
                buttons.nth(index).click()
                selected = details.locator('li[aria-current="step"]')
                expect(selected).to_have_count(1)
                expect(selected).to_be_focused()
                expect(selected).to_contain_text(evidence["trace"][step - 1])
                expect(selected).to_be_in_viewport()
            self.assertEqual(details.locator("li").count(), len(evidence["trace"]))

    def test_acceptance_events_include_secondary_failures_and_their_order(self):
        sys.path.insert(0, str(BENCH / "progress"))
        self.addCleanup(sys.path.pop, 0)
        import acceptance_modes

        for mask, phrase in (("020", "requires prior acceptance failure"), ("084", "can occur first")):
            rtl = acceptance_modes.design("birch_source_mask" + mask)
            report = self.open_report("cdc", "birch", "--sgdc", BENCH / "receiver.sgdc",
                                      "--extended-checks", "--data-delivery", BENCH / "source.yaml", rtl=rtl)
            row, = [r for r in report["crossings"] if r["rule"] == "Data_accept"]
            self.finding("Data_accept", row["id"])
            self.page.locator("#nx-evidence-tabs button", has_text="Evidence").click()
            self.assertIn("accept_without_ready · violated · " + phrase, self.inspector.inner_text())
            self.page.locator("#nx-evidence-tabs button", has_text="accept_without_ready").click()
            expect(self.inspector.locator("li")).to_have_count(2)
            expect(self.inspector).to_contain_text("Source edge")

    def test_enter_prefers_exact_id_across_pages_and_disambiguates_signals(self):
        report = self.open_report("cdc", "birch", "--gui")
        # Reproduce Earlgrey's INFO-16 prefix collision on page two, and
        # multiple FFs with the same name, without compiling a large design.
        html = self.work / "cdc_report.html"
        original = self.page.locator("#report-data").text_content() or ""
        graph = self.page.locator("#network-data").text_content() or ""
        network = json.loads(graph)
        node = network["nodes"][0]
        network["nodes"].extend(dict(node, name="birch.same", domain=c) for c in ("src", "dst"))
        network["nodes"].extend(dict(node, name=n) for n in ("birch.data_extra", "birch.data"))
        row = next(f for f in report["crossings"] if f["category"] == "INFO")
        report["crossings"] = [dict(row, id=f"INFO-16{i}") for i in range(80)] + [dict(row, id="INFO-16")]
        html.write_text(html.read_text().replace(original, json.dumps(report)).replace(graph, json.dumps(network)))
        self.page.reload()
        search = self.page.locator("#nx-search")
        search.fill("info-16")
        with self.page.expect_popup() as popup:
            search.press("Enter")
        expect(popup.value.locator("#nx-current")).to_contain_text("INFO-16 ·")
        popup.value.close()
        selected = self.page.locator('#nx-list [data-finding="INFO-16"]')
        expect(selected).to_have_attribute("aria-current", "true")
        expect(selected).to_be_in_viewport()

        self.page.locator("#nx-results").click()
        self.page.locator("#nx-signals").click()
        search.fill("birch.data")
        search.press("Enter")
        current = self.page.locator("#nx-current")
        expect(current).to_have_text("birch.data")
        search.fill("birch.same")
        search.press("Enter")
        expect(current).to_have_text("birch.data")
        expect(self.page.locator('#nx-list [data-signal="birch.same"]')).to_have_count(2)
        search.fill("data_ex")
        search.press("Enter")
        expect(current).to_have_text("birch.data_extra")

    def test_direct_limit_reports_the_depth_and_step_ceiling_at_the_selected_pair(self):
        src = BENCH.parent / "opentitan/hold_usb_startup"
        for ceiling in (128, 256):
            with self.subTest(ceiling=ceiling):
                report = self.open_report("cdc", "usb_startup", "--sgdc", src / "open.sgdc",
                                          "--data-hold-direct", "usb_startup.stage1", "--data-hold-max-steps",
                                          str(ceiling), path=src / "usb_startup.sv")
                row, = report["crossings"]
                self.finding("Ac_cdc04", row["id"])
                stop = row["hold_check"]["step_limit"]
                self.assertEqual(stop["peak_rings"] == 0, ceiling == 128)
                self.inspector.locator("#nx-evidence-tabs button", has_text="Evidence").click()
                for target in (self.inspector, self.page.locator("#detail-hold")):
                    if target is not self.inspector:
                        self.page.locator("#nx-report").click()
                    expect(target).to_contain_text(f"Peak rounds: {stop['peak_rings']}.")
                    expect(target).to_contain_text("--data-hold-max-steps")
                    expect(target).not_to_contain_text("--data-hold-extra-steps")

    def test_periodic_limit_belongs_only_to_the_clock_schedule(self):
        constraints = self.work / "clocks.sgdc"
        constraints.write_text("current_design staged\nclock -name clk_a -period 10 -domain A\n"
                               "clock -name clk_b -period 13 -domain B\n")
        report = self.open_report("cdc", "staged", "--sgdc", constraints, "-G", "Early=1",
                                  "--data-hold-periodic", "--data-hold-depth", "5",
                                  path=BENCH.parent / "data_hold/staged.sv")
        row, = [r for r in report["crossings"] if r["source"] == "staged.data_a" and r["dest"] == "staged.data_b"]
        self.assertEqual(row["hold_check"]["status"], "violated")
        self.assertEqual(row["hold_check"]["periodic"]["status"], "unproven")
        self.finding(row["id"], row["id"])
        self.inspector.locator("#nx-evidence-tabs button", has_text="Evidence").click()
        expect(self.inspector).to_contain_text("Periodic search limits")
        expect(self.inspector).to_contain_text("--data-hold-depth")
        self.page.locator("#nx-report").click()
        expect(self.page.locator("#detail-title")).to_contain_text(row["id"])
        expect(self.page.locator("#detail-periodic")).to_contain_text("Peak rounds: 5.")
        expect(self.page.locator("#detail-hold")).not_to_contain_text("--data-hold-depth")

    def test_divider_replay_links_the_clock_ff_and_annotates_only_its_ticks(self):
        path = Path(__file__).resolve().parent / "cdc/hold/clock_driver.sv"
        report = self.open_report("cdc", "clock_driver", "-D", "RUNNING", "--rtl-context",
                                  "--data-hold-vcd", "waves", path=path)
        row, = report["crossings"]
        self.finding(row["id"], row["id"])
        tabs = self.inspector.locator("#nx-evidence-tabs")
        tabs.get_by_role("button", name="Events").click()
        details = self.page.locator("#nx-details")
        expect(details.locator(".nx-replay li").first).not_to_contain_text("clock_driver.b")
        expect(details.locator(".nx-replay li").last).to_contain_text("1 × negedge clock_driver.b")
        tabs.get_by_role("button", name="Evidence").click()
        expect(details).to_contain_text("clock_driver.rst_n=0")
        expect(details).to_contain_text("may pause")
        expect(details).to_contain_text("2 folded gates")
        for pane in ("Evidence", "Events"):
            tabs.get_by_role("button", name=pane).click()
            driver = details.locator('[data-follow="clock_driver.div_q[3]"]')
            expect(driver).to_contain_text("posedge clock_driver.div_q[3]")
            driver.click()
            expect(self.page.locator("#nx-current")).to_have_text("clock_driver.div_q[3]")
            self.page.locator("#nx-back").click()
        self.page.locator("#nx-report").click()
        expect(self.page.locator("#detail-hold")).to_contain_text("posedge clock_driver.div_q[3]")
        expect(self.page.locator("#detail-hold")).to_contain_text("clock_driver.rst_n=0")
        events = self.page.locator("#detail-hold-trace li")
        expect(events.first).not_to_contain_text("clock_driver.b")
        expect(events.last).to_contain_text("1 × negedge clock_driver.b")

    def test_divider_replay_distinguishes_repeated_events_and_a_depth_stop(self):
        path = Path(__file__).resolve().parent / "cdc/hold/divider_steps.sv"
        mode = self.work / "gate.sgdc"
        mode.write_text("""current_design divider_steps
clock -name s -domain DATA -period 10
clock -name p -domain PARENT -period 10
reset -name rst_n -value 0 -async
set_case_analysis -name enable -value 1
""")
        for depth in (5, 4):
            report = self.open_report("cdc", "divider_steps", "--sgdc", mode, "--data-hold-depth", str(depth),
                                      path=path)
            row, = [r for r in report["crossings"] if r["dest"] == "divider_steps.stage1"]
            self.finding(row["id"], row["id"])
            tabs = self.inspector.locator("#nx-evidence-tabs")
            details = self.page.locator("#nx-details")
            if depth == 5:
                tabs.get_by_role("button", name="Events").click()
                events = details.locator(".nx-replay li")
                expect(events).to_have_count(4)
                self.assertEqual([e.inner_text() for e in events.locator(".nx-parent-tick").all()],
                                 [f"{n} × posedge divider_steps.p" for n in (1, 2, 2)])
                details.locator('.nx-window button[data-step="4"]').click()
                expect(events.last).to_be_focused()
                expect(events.last).to_be_in_viewport()
            else:
                expect(tabs.get_by_role("button", name="Events")).to_have_count(0)
                tabs.get_by_role("button", name="Evidence").click()
                expect(details).to_contain_text("candidate step 4")
                expect(details).to_contain_text("--data-hold-depth")
                expect(details).not_to_contain_text("timing of this internal clock is unknown")

    def test_divider_cycle_shows_the_repeat_and_no_counterexample_steps(self):
        path = Path(__file__).resolve().parents[1] / "bench/data_hold/divider_replay/cycle"
        report = self.open_report("cdc", "cycle_driver", "-D", "PREFIX", "--sgdc", path / "mode.sgdc",
                                  "--data-hold-direct", "cycle_driver.stage1", path=path / "cycle.sv")
        row, = [r for r in report["crossings"]
                if r["source"] == "cycle_driver.payload" and r["dest"] == "cycle_driver.stage1"]
        self.finding(row["id"], row["id"])
        tabs = self.inspector.locator("#nx-evidence-tabs")
        expect(tabs.get_by_role("button", name="Events")).to_have_count(0)
        tabs.get_by_role("button", name="Evidence").click()
        details = self.page.locator("#nx-details")
        for hint in ("candidate step 2", "4 divider bits", "parent edge 1", "every 3 parent edges",
                     "cycle_driver.rst_n=0", "without the required edge"):
            expect(details).to_contain_text(hint)
        expect(details).not_to_contain_text("timing of this internal clock is unknown")
        expect(details).not_to_contain_text("--data-hold-depth")
        clocks = tabs.get_by_role("button", name="Clocks", exact=True)
        clocks.click()
        phase = details.locator('[data-follow="cycle_driver.phase"]')
        expect(phase).to_contain_text("3 bits")
        phase.click()
        expect(self.page.locator("#nx-current")).to_have_text("cycle_driver.phase")
        self.page.locator("#nx-back").click()
        expect(clocks).to_have_attribute("aria-pressed", "true")
        self.page.locator("#nx-report").click()
        expect(self.page.locator("#detail-hold")).to_contain_text("every 3 parent edges")

    def test_divider_replay_links_the_register_releasing_the_local_reset(self):
        path = Path(__file__).resolve().parent / "cdc/hold/clock_controls.sv"
        mode = self.work / "release.sgdc"
        mode.write_text("""current_design clock_controls
clock -name s -domain DATA -period 10
clock -name p -domain PARENT -period 10
reset -name rst_n -value 0 -async
set_case_analysis -name mode -value 0
""")
        report = self.open_report("cdc", "clock_controls", "--sgdc", mode, "-D", "TWO", "--rtl-context",
                                  "--data-hold-direct", "clock_controls.stage1", path=path)
        row, = [r for r in report["crossings"] if r["rule"] == "Ac_cdc04"]
        self.finding(row["id"], row["id"])
        tabs = self.inspector.locator("#nx-evidence-tabs")
        details = self.page.locator("#nx-details")
        for pane in ("Evidence", "Events"):
            tabs.get_by_role("button", name=pane).click()
            release = details.locator('[data-follow="clock_controls.sync2"]')
            expect(release).to_contain_text("clock_controls.sync2=0")
            expect(release).to_contain_text("after parent edge 2")
            release.click()
            expect(self.page.locator("#nx-current")).to_have_text("clock_controls.sync2")
            self.page.locator("#nx-back").click()
            expect(tabs.get_by_role("button", name=pane)).to_have_attribute("aria-pressed", "true")
        expect(details).to_contain_text("3 × posedge clock_controls.p")
        self.page.locator("#nx-report").click()
        expect(self.page.locator("#detail-hold")).to_contain_text("clock_controls.sync2=0")
        expect(self.page.locator("#detail-hold")).to_contain_text("after parent edge 2")

    def test_clock_replay_groups_register_bits_and_links_to_the_reset_ff(self):
        path = Path(__file__).resolve().parent / "cdc/hold/clock_controls.sv"
        for extra in ((), ("-D", "WIDE")):
            report = self.open_report("cdc", "clock_controls", "--data-hold-direct", "clock_controls.stage1",
                                      *extra, "--rtl-context", path=path)
            row, = [r for r in report["crossings"] if r["rule"] == "Ac_cdc04"]
            self.finding(row["id"], row["id"])
            details = self.page.locator("#nx-details")
            tabs = self.inspector.locator("#nx-evidence-tabs")
            clocks = tabs.get_by_role("button", name="Clocks", exact=True)
            expect(clocks).to_have_count(1)
            clocks.click()
            expect(details).to_contain_text("negedge clock_controls.aux")
            expect(details).to_contain_text("posedge clock_controls.p")
            mode = details.locator('[data-follow="clock_controls.config_q"]')
            expect(mode).to_have_count(1)
            expect(mode).to_contain_text("Next state")
            if extra:
                expect(details).to_contain_text("Partial input list")
                expect(mode).to_contain_text("13 bits")
            else:
                expect(details).not_to_contain_text("Partial input list")
                expect(mode).to_contain_text("2 bits")
            details.get_by_text("Show bits", exact=True).click()
            expect(details.locator("details")).to_contain_text("clock_controls.config_q[0]")
            expect(details.locator("details")).to_contain_text("clock_controls.config_q[1]")
            pin = details.locator('[data-follow="clock_controls.sync2"]')
            expect(pin).to_contain_text("Async control")
            pin.click()
            expect(self.page.locator("#nx-current")).to_have_text("clock_controls.sync2")
            self.page.locator("#nx-back").click()
            expect(clocks).to_have_attribute("aria-pressed", "true")
            mode.click()
            expect(self.page.locator("#nx-current")).to_have_text("clock_controls.config_q")
            self.page.locator("#nx-back").click()
            self.page.locator("#nx-report").click()
            expect(self.page.locator("#detail-hold")).to_contain_text("Async control")
            expect(self.page.locator("#detail-hold")).to_contain_text("negedge clock_controls.aux")

    def test_clock_replay_follows_the_register_generating_the_clock(self):
        path = Path(__file__).resolve().parent / "cdc/hold/clock_driver.sv"
        report = self.open_report("cdc", "clock_driver", "--rtl-context", path=path)
        row, = report["crossings"]
        self.finding(row["id"], row["id"])
        tabs = self.inspector.locator("#nx-evidence-tabs")
        expect(tabs.get_by_role("button", name="Events", exact=False)).to_have_count(0)
        tabs.get_by_role("button", name="Evidence").click()
        expect(self.inspector).to_contain_text("Folded clock gates: 2")
        driver = self.inspector.locator('[data-follow="clock_driver.div_q[3]"]')
        expect(driver).to_contain_text("negedge clock_driver.b")
        driver.click()
        expect(self.page.locator("#nx-current")).to_have_text("clock_driver.div_q[3]")
        self.page.locator("#nx-back").click()
        self.page.locator("#nx-report").click()
        expect(self.page.locator("#detail-hold")).to_contain_text("Clock driver")
        expect(self.page.locator("#detail-hold")).to_contain_text("negedge clock_driver.b")

    def test_blocked_clock_replay_opens_the_responsible_register_without_an_event_trace(self):
        rtl = Path(__file__).resolve().parent / "cdc/hold"
        report = self.open_report("cdc", "open_half_cycle", rtl / "hold_search.sv", rtl / "hold_rules.sv",
                                  "--rtl-context", path=rtl / "payload_hold.sv")
        row, = [r for r in report["crossings"] if r["dest"] == "open_half_cycle.data_b"
                and r["source"] == "open_half_cycle.u_tx.data_a"]
        self.finding(row["id"], row["id"])
        expect(self.inspector).to_contain_text("Data-hold · unproven")
        tabs = self.inspector.locator("#nx-evidence-tabs")
        expect(tabs.get_by_role("button", name="Events", exact=False)).to_have_count(0)
        tabs.get_by_role("button", name="Evidence").click()
        expect(self.inspector).to_contain_text("Clock replay blocked")
        expect(self.inspector).to_contain_text("candidate rounds")
        expect(self.inspector).to_contain_text("clk_b falling")
        expect(self.inspector).not_to_contain_text("--data-hold-max-steps")
        reg = self.inspector.locator('[data-follow="open_half_cycle.ack_n"]')
        expect(reg).to_contain_text("posedge open_half_cycle.clk_n")
        expect(reg).to_contain_text("Effective edge clk_b falling")
        expect(self.inspector.locator('[data-follow="open_half_cycle.data_b"]')).to_contain_text(
            "posedge open_half_cycle.clk_b · Effective edge clk_b rising")
        reg.click()
        expect(self.page.locator("#nx-current")).to_have_text("open_half_cycle.ack_n")
        self.page.locator("#nx-back").click()
        self.page.locator("#nx-report").click()
        expect(self.page.locator("#detail-hold")).to_contain_text("Clock replay blocked")
        expect(self.page.locator("#detail-hold")).to_contain_text("open_half_cycle.clk_n")

    def test_full_report_keeps_a_crossing_outside_the_first_page_and_respects_filters(self):
        rtl = """module top(input logic a,b, input logic [511:0] d, output logic [511:0] q);
          for (genvar i=0; i<512; ++i) begin : bank
            logic send, take;
            always_ff @(posedge a) send <= d[i];
            always_ff @(posedge b) take <= send;
            assign q[i]=take;
          end
        endmodule"""
        rows = self.open_report("cdc", "top", rtl=rtl)["crossings"]
        self.assertEqual(len(rows), 512)
        search = self.page.locator("#search-input")
        for index in (510, 511, 0):
            target = rows[index]
            self.finding(target["source"], target["id"])
            if index == 510:
                self.scene.locator(f'[data-node="{target["dest"]}"]').click()
            self.page.locator("#nx-report").click()
            selected = self.page.locator("#crossing-list tr.selected")
            expect(selected).to_have_attribute("data-id", target["id"])
            expect(selected).to_be_in_viewport()
            expect(self.page.locator("#detail-title")).to_contain_text(target["id"])
            expect(self.page.locator("#crossing-list tr[data-id]")).to_have_count(500)
            expect(self.page.locator("#category-filter")).to_have_value("" if index == 510 else target["category"])
            expect(search).to_have_value("")
            self.page.locator("#category-filter").select_option(target["category"])
            search.fill(rows[1]["source"])
            expect(selected).to_have_attribute("data-id", rows[1]["id"])
            self.page.locator("#nx-open").click()

    def test_full_report_follows_an_open_connection_and_returns_to_that_issue(self):
        rows = self.open_report("conn", "open_pins", path=BENCH.parent / "conn_open/pins.sv")["issues"]
        for index in (1, 0, 3):
            issue = rows[index]
            self.finding(issue["port"], str(index))
            self.page.locator("#nx-report").click()
            focus = self.page.locator('#pane-details [aria-current="true"]')
            expect(focus).to_be_in_viewport()
            expect(focus).to_contain_text(issue["port"])
            expect(focus).to_contain_text(issue["severity"])
            focus.get_by_role("button", name="Trace in network").click()
            expect(self.inspector).to_contain_text(issue["port"])
            expect(self.page.locator("#nx-list [aria-current=true]")).to_have_attribute("data-finding", str(index))

    def test_full_report_from_results_keeps_the_last_inspected_pin(self):
        rows = self.open_report("conn", "open_pins", "--gui", path=BENCH.parent / "conn_open/pins.sv")["issues"]
        issue = rows[1]
        with self.page.expect_popup() as opened:
            self.finding(issue["port"], "1")
        opened.value.close()
        self.page.locator("#nx-report").click()
        expect(self.page.locator('#pane-details [aria-current=true]')).to_contain_text(issue["port"])

    def test_evidence_separates_a_step_cost_from_the_retry_limit(self):
        rtl = """module transfer(input logic a, b, rst_n, en, input logic [8191:0] data,
                output logic sample, output logic [8191:0] pad);
    logic q, held;
    always_latch if (!b) held <= en;
    wire gated = held & b;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) q <= 0;
        else q <= ^data;
    always_ff @(posedge gated or negedge rst_n)
        if (!rst_n) sample <= 0;
        else sample <= q;
    for (genvar i = 0; i < 8192; i++) begin : padding
        logic src, dst;
        always_ff @(posedge a) src <= data[0];
        always_ff @(posedge b) dst <= src;
        assign pad[i] = dst;
    end
endmodule"""
        report = self.open_report("cdc", "transfer", rtl=rtl)
        sample, = [r for r in report["crossings"] if r["dest"] == "transfer.sample"]
        self.finding("transfer.sample", sample["id"])
        self.page.locator("#nx-evidence-tabs button", has_text="Evidence").click()
        self.assertIn("8158 steps with 8157 remaining", self.inspector.inner_text())
        self.assertIn("variables limit of 8192", self.inspector.inner_text())
        self.assertIn("Peak rounds: 0.", self.inspector.inner_text())
        self.assertIn("No target set built", self.inspector.inner_text())
        self.assertNotIn("--data-hold-extra-steps", self.inspector.inner_text())
        self.page.locator("#nx-report").click()
        expect(self.page.locator("#detail-hold")).to_contain_text("8158 steps with 8157 remaining")
        expect(self.page.locator("#detail-hold")).to_contain_text("variables limit of 8192")

    def test_empty_reports_and_escaped_identifier(self):
        for mode in ("conn", "cdc"):
            self.open_report(mode, "empty", rtl="module empty(); endmodule")
            expect(self.scene.locator("[data-node]")).to_have_count(0)
        report = self.open_report("cdc", "escaped", rtl=r"""module escaped(input logic src,dst,d, output logic q);
    logic \x</script><em>literal</em> ;
    always_ff @(posedge src) \x</script><em>literal</em> <= d;
    always_ff @(posedge dst) q <= \x</script><em>literal</em> ;
endmodule
""")
        source = report["crossings"][0]["source"]
        self.assertIn("<em>", source)
        self.assertIn(source, self.scene.locator("[data-node]").evaluate_all("ns => ns.map(n => n.dataset.node)"))
        expect(self.page.locator("em", has_text="literal")).to_have_count(0)


if __name__ == "__main__":
    unittest.main()
