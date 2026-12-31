"""Check that the stand-alone graph carries the same evidence as the viewer."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
ROOT = Path(__file__).resolve().parents[1]
BENCH = ROOT / "bench" / "agent_review" / "rtl"
BUS = ROOT / "bench" / "cdc_structural" / "routes" / "bit_maps" / "top.sv"


class NetworkExport(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name)

    def invoke(self, mode, rtl, *args, fail=False):
        cmd = [BIN, mode, rtl, "--top", rtl.stem, "-o", self.out, *args]
        run = subprocess.run(cmd, check=False, cwd=self.out, capture_output=True, text=True, timeout=30)
        if fail:
            self.assertEqual(run.returncode, 255, run)
        else:
            self.assertIn(run.returncode, range(255), run.stderr)
        return run

    def test_unknown_dependency_preserves_candidates_and_identifies_the_missing_bridge(self):
        path = self.out / "top.sv"
        path.write_text((ROOT / "bench/conn_arrays/instances/through.sv").read_text())
        for start, peer, other in (("top.s[4].q", "top.v[1].d", "top.v[0].d"),
                                   ("top.v[0].d", "top.s[5].q", "top.s[4].q")):
            for depth in ("0", "1"):
                with self.subTest(start=start, depth=depth):
                    run = self.invoke("conn", path, "--trace", start, "--depth", depth,
                                      "--format", "json", "--network-json")
                    net = json.loads((self.out / "connect_network.json").read_bytes())
                    unknown = {n["name"] for n in net["nodes"] if n.get("dependency_unknown")}
                    self.assertEqual(unknown, {"top.wrap.q"} if depth == "0" else set())
                    self.assertIn(peer, run.stdout)
                    self.assertEqual(other in run.stdout, depth == "0")
                    marked = [s for s in run.stdout.splitlines() if "[unverified through top.wrap]" in s]
                    self.assertEqual(len(marked), 2 if depth == "0" else 0)
                    if marked:
                        for port in (peer, other):
                            self.assertTrue(any(port in line for line in marked))
                    self.assertFalse(json.loads((self.out / "connect_report.json").read_bytes())["issues"])

    def test_indexed_reads_show_the_address_math_at_the_selector_on_data_and_control_paths(self):
        path = self.out / "top.sv"
        for bounds, index, op, base, mask, offsets, review in (
            ("7:0", "{1'b0,1'b1,addr[0]}", "-:", 2, 1, [1, 2], True),
            ("7:0", "{1'b0,addr[1],1'b1}", "+:", 1, 2, [1, 3], False),
            ("0:7", "{1'b0,addr[1],1'b1}", "+:", 1, 2, [5, 3], True),
            ("1:8", "{addr[0],1'b1,1'b0}", "-:", 2, 4, [6, 2], False),
        ):
            path.write_text(f"""module top(input logic ca, cb, input logic [1:0] a, input logic [7:0] p, output logic [1:0] q);
    logic [1:0] addr;
    logic [{bounds}] payload;
    always_ff @(posedge ca) begin addr <= a; payload <= p; end
    always_ff @(posedge cb) q <=
        payload[{index} {op} 2];
endmodule
""")
            with self.subTest(bounds=bounds, index=index, op=op):
                self.invoke("cdc", path, "--format", "json", "--network-json")
                net = json.loads((self.out / "cdc_network.json").read_bytes())
                self.assertCountEqual([s.get("control", False) for s in net["steps"]], [False, True])
                for step in net["steps"]:
                    self.assertEqual(step["indexed_read"], {
                        "direction": op, "declared": list(map(int, bounds.split(":"))),
                        "elements": 2, "element_bits": 1, "index_base": base,
                        "variable_mask": mask, "offsets": offsets, "review_arithmetic": review,
                    })
                    self.assertEqual((step["line"], step["column"]), (6, 9))

    def test_index_window_offsets_use_element_width_and_omit_out_of_bounds_candidates(self):
        path = self.out / "top.sv"
        for base, complete in (("{addr[1],1'b0}", True), ("{addr[1],1'b1}", False)):
            path.write_text(f"""module top(input logic ca, cb, input logic [1:0] a, input logic [11:0] p, output logic [5:0] q);
    logic [1:0] addr;
    logic [3:0][2:0] payload;
    always_ff @(posedge ca) begin addr <= a; payload <= p; end
    wire [5:0] middle = payload[{base} +: 2];
    always_ff @(posedge cb) q <= middle;
endmodule
""")
            with self.subTest(base=base):
                self.invoke("cdc", path, "--format", "json", "--network-json")
                net = json.loads((self.out / "cdc_network.json").read_bytes())
                self.assertTrue(net["steps"])
                for step in net["steps"]:
                    if step["name"] == "top.middle" and complete:
                        data = step["indexed_read"]
                        self.assertEqual((data["offsets"], data["element_bits"]), ([0, 6], 3))
                    else:
                        self.assertNotIn("indexed_read", step)
                self.assertIn("top.middle", [s["name"] for s in net["steps"]])

    def test_json_only_matches_html_without_changing_diagnostics(self):
        for mode, rtl, stem in (("cdc", BUS, "cdc"), ("conn", BENCH / "atlas.sv", "connect")):
            with self.subTest(mode=mode):
                report = self.out / (stem + "_report.json")
                network = self.out / (stem + "_network.json")
                html = report.with_suffix(".html")
                baseline = self.invoke(mode, rtl, "--format", "json")
                self.assertFalse(network.exists())
                findings = json.loads(report.read_bytes())
                run = self.invoke(mode, rtl, "--format", "json", "--network-json")
                self.assertEqual(run.returncode, baseline.returncode)
                self.assertFalse(html.exists())
                self.assertEqual(json.loads(report.read_bytes()), findings)
                graph = json.loads(network.read_bytes())
                self.assertTrue(graph["edges"])
                if mode == "cdc":
                    self.assertTrue(graph["more_paths"])
                else:
                    self.assertTrue(any(e["source"].endswith(".wire_data") and e["dest"].endswith(".record")
                                        for e in graph["edges"]))
                self.invoke(mode, rtl, "--format", "html")
                tag = '<script id="network-data" type="application/json">'
                embedded = json.loads(html.read_text().split(tag, 1)[1].split("</script>", 1)[0])
                self.assertEqual(graph, embedded)

    def test_all_can_request_either_graph_or_both(self):
        root = self.out
        for option in ("--cdc-network-json", "--conn-network-json", "--network-json"):
            with self.subTest(option=option):
                path = self.out = root / option.removeprefix("--")
                path.mkdir()
                self.invoke("all", BENCH / "birch.sv", "--cdc-format=json", "--conn-format=table", "-q", option)
                self.assertFalse(list(path.rglob("*.html")))
                self.assertEqual((path / "cdc/cdc_network.json").is_file(), option != "--conn-network-json")
                self.assertEqual((path / "conn/connect_network.json").is_file(), option != "--cdc-network-json")

    def test_source_excerpts_stay_in_html(self):
        for mode, rtl, stem in (("cdc", BENCH / "birch.sv", "cdc"), ("conn", BENCH / "atlas.sv", "connect")):
            with self.subTest(mode=mode):
                self.invoke(mode, rtl, "--network-json", "--rtl-context", "--format", "json")
                marker = "payload <= msg" if mode == "cdc" else "assign record = wire_data"
                self.assertIn(marker, (self.out / (stem + "_report.html")).read_text().replace("\\u003c", "<"))
                self.assertNotIn(marker, (self.out / (stem + "_network.json")).read_text().replace("\\u003c", "<"))

    def test_unwritable_graph_is_a_tool_error(self):
        for mode, stem in (("conn", "connect"), ("cdc", "cdc")):
            with self.subTest(mode=mode):
                filename = stem + "_network.json"
                (self.out / filename).mkdir()
                run = self.invoke(mode, BENCH / "birch.sv", "--network-json", "--format", "json", fail=True)
                self.assertIn(filename, run.stderr)

    def test_switch_does_not_take_a_filename(self):
        for mode in ("cdc", "conn", "all"):
            with self.subTest(mode=mode):
                run = self.invoke(mode, BENCH / "birch.sv", "--network-json=unused", fail=True)
                self.assertIn("--network-json", run.stderr)
                self.assertFalse(list(self.out.rglob("*_network.json")))

    def test_graph_cannot_silently_replace_another_requested_output(self):
        path = self.out / "cdc_network.json"
        path.write_text("previous result")
        for option in ("--dump-graph", "--emit-sva"):
            with self.subTest(option=option):
                run = self.invoke("cdc", BENCH / "birch.sv", "--network-json", "--format", "json",
                                  option, path.name, fail=True)
                self.assertIn(path.name, run.stderr)
                self.assertEqual(path.read_text(), "previous result")

    def test_relative_dot_collision_in_fresh_directory(self):
        path = self.out / "cdc_network.json"
        run = self.invoke("cdc", BENCH / "birch.sv", "--network-json", "--format", "json",
                          "--dump-graph", path.name, fail=True)
        self.assertIn(path.name, run.stderr)
        self.assertFalse(path.exists())


if __name__ == "__main__":
    unittest.main()
