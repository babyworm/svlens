"""Test --gui with a recording desktop opener, without launching a browser."""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
RTL = Path(__file__).resolve().parents[1] / "bench/agent_review/rtl"
CONN = "connect_report.html"
CDC = "cdc_report.html"
RTL_DATA = '<script id="rtl-data" type="application/json">'


class RegisterPaths(unittest.TestCase):
    def network(self, case, violations):
        top = "cdc_path_" + case
        rtl = Path(__file__).resolve().parent / "sv" / (top + ".sv")
        with tempfile.TemporaryDirectory() as tmp:
            cmd = [BIN, "cdc", rtl, "--top", top, "-o", ".", "--format"]
            report = Path(tmp, "cdc_report.json")
            baseline = None
            for fmt in ("json", "all"):
                run = subprocess.run([*cmd, fmt], check=False, cwd=tmp, capture_output=True, timeout=30)
                self.assertEqual(run.returncode, violations, run.stderr)
                if fmt == "json":
                    baseline = report.read_bytes()
            self.assertEqual(report.read_bytes(), baseline)
            html = Path(tmp, CDC).read_text()
        self.assertNotIn(RTL_DATA, html)
        tag = '<script id="network-data" type="application/json">'
        net = json.loads(html.split(tag, 1)[1].split("</script>", 1)[0])
        self.assertFalse(net["path_limited"])
        return net

    def route(self, net, ref, prefix=None, replacement=None):
        if ref == prefix:
            return self.route(net, replacement)
        if ref > 0:
            step = net["steps"][ref - 1]
            return [(step["name"].split(".")[-1], step["op"], step.get("control", False))]
        self.assertLess(ref, 0)
        offset = (-ref - 1) * 2
        return (self.route(net, net["joins"][offset], prefix, replacement)
                + self.route(net, net["joins"][offset + 1]))

    def test_branch_belongs_to_one_ff_pair_even_when_the_primary_path_is_shared(self):
        net = self.network("shared", 2)
        edges = {net["nodes"][a]["name"]: path for a, _, _, *path in net["edges"]}
        shared = edges["cdc_path_shared.second_q"]
        self.assertEqual(len(shared), 1)
        primary, prefix, replacement = edges["cdc_path_shared.first_q"]
        self.assertEqual(primary, shared[0])
        suffix = ["combined", "forwarded", "capture_q"]
        self.assertEqual([s[0] for s in self.route(net, primary)], ["shared_input", *suffix])
        alternate = self.route(net, primary, prefix, replacement)
        self.assertEqual([s[0] for s in alternate], ["extra", *suffix])

    def test_control_route_takes_priority_over_a_second_data_branch(self):
        net = self.network("priority", 1)
        (_, _, flags, primary, prefix, replacement), = net["edges"]
        self.assertTrue(flags & 32)
        self.assertEqual(self.route(net, primary)[0][0], "first_data")
        self.assertEqual(self.route(net, primary, prefix, replacement), [
            ("guard", "", False), ("chosen", "?:", True), ("capture_q", "", False),
        ])

    def test_bit_examples_are_tied_to_selected_routes(self):
        for case in ("mixed", "priority"):
            with self.subTest(case=case):
                net = self.network(case, 1)
                info = net["bit_maps"][net["edge_bits"][0]]
                self.assertEqual(info["primary"]["source"], [0, 1])
                self.assertEqual(info["primary"]["kind"], "aligned")
                self.assertEqual(info["alternate"]["source"], [1, 2])
                self.assertEqual(info["alternate"]["kind"], "control")
        net = self.network("parallel", 1)
        info = net["bit_maps"][net["edge_bits"][0]]
        self.assertEqual(info["count"], 1)
        self.assertNotIn("alternate", info)

    def test_distinct_bit_ranges_survive_identical_signal_paths(self):
        net = self.network("permute", 1)
        self.assertEqual([n["packed"] for n in net["nodes"]], [[0, 7], [11, 4]])
        info = net["bit_maps"][net["edge_bits"][0]]
        self.assertEqual(info["count"], 2)
        self.assertCountEqual([(info[k]["source"], info[k]["dest"]) for k in ("primary", "alternate")],
                              [([0, 4], [4, 8]), ([4, 8], [0, 4])])

    def test_dynamic_read_is_a_range_dependency(self):
        net = self.network("index", 2)
        routes = {net["nodes"][edge[0]]["name"]: net["bit_maps"][idx]
                  for edge, idx in zip(net["edges"], net["edge_bits"], strict=True)}
        data = routes["cdc_path_index.payload_q"]
        self.assertTrue(any(step.get("possible") for step in net["steps"]))
        self.assertEqual(data["primary"], {"source": [0, 4], "dest": [0, 1], "kind": "dependency"})
        self.assertEqual(routes["cdc_path_index.address_q"]["primary"]["kind"], "control")

    def test_possible_selections_stay_on_their_own_steps(self):
        net = self.network("candidates", 2)
        possible = [s["name"].split(".")[-1] for s in net["steps"] if s.get("possible")]
        self.assertCountEqual(possible, ["selected", "pair_q"])
        pair = [s for s in net["steps"] if s["name"].endswith(".pair_q")]
        self.assertEqual(len(pair), 2)
        self.assertTrue(any(not s.get("possible") for s in pair))

    def test_live_routes_are_html_only_and_keep_mux_roles_separate(self):
        net = self.network("logic", 2)
        paths = {net["nodes"][a]["name"]: self.route(net, root) for a, _, _, root in net["edges"]}
        self.assertEqual(paths, {
            "cdc_path_logic.payload_q": [("forwarded", "", False), ("masked", "&", False),
                                         ("chosen", "?:", False), ("capture_q", "", False)],
            "cdc_path_logic.select_q": [("chosen", "?:", True), ("capture_q", "", False)],
        })


@unittest.skipUnless(sys.platform in ("linux", "darwin"), "desktop opener is platform-specific")
class GuiLaunch(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name).resolve()
        # A relative path with shell metacharacters must reach the opener as one absolute argument.
        self.folder = self.work / "reports & plots $(echo expanded) #1"
        self.log = self.work / "opened"
        self.opener = self.work / ("open" if sys.platform == "darwin" else "xdg-open")
        self.opener.write_text("""#!/bin/sh
if [ "$#" -eq 1 ] && [ -s "$1" ]; then
    printf '%s\\n' "$1" >> "$GUI_LOG"
else
    printf 'invalid invocation: %s\\n' "$*" >> "$GUI_LOG"
fi
exit "${GUI_EXIT:-0}"
""")
        self.opener.chmod(0o755)
        self.env = dict(os.environ, PATH=str(self.work), GUI_LOG=str(self.log), DISPLAY=":99", GUI_EXIT="0")
        self.env.pop("WAYLAND_DISPLAY", None)

    def check_run(self, mode, *args, top="birch", code=1, opened=()):
        cmd = [BIN, mode, RTL / (top + ".sv"), "--top", top, "-o", self.folder.name, *args]
        run = subprocess.run(cmd, cwd=self.work, env=self.env, capture_output=True, text=True, check=False, timeout=30)
        self.assertEqual(run.returncode, code, run.stderr)
        calls = self.log.read_text().splitlines() if self.log.exists() else []
        self.assertCountEqual(calls, [str(self.folder / path) for path in opened], run.stderr)
        for path in opened:
            self.assertIn('id="nx"', (self.folder / path).read_text())
        return run

    def test_file_picker_does_not_depend_on_the_checkout(self):
        python = self.work / "python3"
        python.write_text("""#!/bin/sh
test "$1" = -I && test "$2" = -c && test "$4" = "$SVLENS" || exit 31
case "$3" in *"def window("*"root.mainloop()"*) exit 0;; *) exit 32;; esac
""")
        python.chmod(0o755)
        self.env["SVLENS"] = str(BIN)
        run = subprocess.run([BIN, "--gui"], cwd=self.work, env=self.env, check=False, timeout=5)
        self.assertEqual(run.returncode, 0)
        python.unlink()
        run = subprocess.run([BIN, "--gui"], cwd=self.work, env=self.env, check=False, timeout=5,
                             capture_output=True, text=True)
        self.assertEqual(run.returncode, 255)
        self.assertIn("python3", run.stderr)

    def test_html_alone_never_launches(self):
        self.check_run("cdc", "--format", "html")
        self.assertTrue((self.folder / CDC).is_file())

    def test_default_formats_open_once_even_when_clean(self):
        self.check_run("conn", "--gui", code=0, opened=[CONN])
        self.assertTrue((self.folder / "connect_report.json").is_file())

    def test_conn_table_and_gui_coexist(self):
        run = self.check_run("conn", "--format", "table", "--gui", top="atlas", opened=[CONN])
        self.assertIn("WIDTH_MISMATCH", run.stdout)
        self.assertNotIn(RTL_DATA, (self.folder / CONN).read_text())
        self.assertFalse((self.folder / "connect_report.json").exists())

    def test_cdc_gui_preserves_json_and_violation_status(self):
        self.env.pop("DISPLAY")
        self.env["WAYLAND_DISPLAY"] = "wayland-0"
        self.check_run("cdc", "--gui", "--format", "json", opened=[CDC])
        self.assertNotIn(RTL_DATA, (self.folder / CDC).read_text())
        self.assertTrue((self.folder / "cdc_report.json").is_file())

    def test_rtl_context_adds_html_without_launching(self):
        run = self.check_run("conn", "--format", "table", "--rtl-context", top="atlas")
        self.assertIn("WIDTH_MISMATCH", run.stdout)
        conn = (self.folder / CONN).read_text()
        self.assertIn(RTL_DATA, conn)
        self.assertIn("atlas_route u_route", conn)
        self.check_run("cdc", "--rtl-context", "--format", "json")
        cdc = (self.folder / CDC).read_text()
        self.assertIn(RTL_DATA, cdc)
        self.assertIn("logic toggle, receipt", cdc)
        self.assertNotIn("logic toggle, receipt", (self.folder / "cdc_report.json").read_text())

    def test_rtl_context_rejects_false_instead_of_including_source(self):
        for mode in ("conn", "cdc", "all"):
            with self.subTest(mode=mode):
                run = self.check_run(mode, "--rtl-context=false", code=255)
                self.assertIn("--rtl-context does not take a value", run.stderr)
                self.assertFalse(self.folder.exists())

    def test_all_rtl_context_can_be_scoped_independently_of_gui(self):
        conn, cdc = "conn/" + CONN, "cdc/" + CDC
        output = self.folder
        for args, included, opened in (
            (["--rtl-context"], [conn, cdc], []),
            (["--conn-rtl-context", "--cdc-gui"], [conn], [cdc]),
            (["--cdc-rtl-context", "--conn-gui"], [cdc], [conn]),
        ):
            with self.subTest(args=args):
                self.folder = output.with_name(output.name + args[0])
                self.log.unlink(missing_ok=True)
                self.check_run("all", *args, "--conn-format", "json", "--cdc-format", "json", opened=opened)
                for report in (conn, cdc):
                    self.assertEqual(RTL_DATA in (self.folder / report).read_text(), report in included)

    def test_all_opens_only_requested_modes(self):
        conn, cdc = "conn/" + CONN, "cdc/" + CDC
        output = self.folder
        for option, opened in (("--gui", [conn, cdc]), ("--conn-gui", [conn]), ("--cdc-gui", [cdc])):
            with self.subTest(option=option):
                self.folder = output.with_name(output.name + option)
                self.log.unlink(missing_ok=True)
                self.check_run("all", option, "--conn-format", "json", "--cdc-format", "json", opened=opened)
                self.assertCountEqual([f for f in (conn, cdc) if (self.folder / f).exists()], opened)
                for report in ("svlens_summary.json", "conn/connect_report.json", "cdc/cdc_report.json"):
                    self.assertTrue((self.folder / report).is_file())

    @unittest.skipUnless(sys.platform == "linux", "macOS has a native desktop opener")
    def test_headless_reports_where_to_open(self):
        self.env.pop("DISPLAY")
        run = self.check_run("cdc", "--gui", "--format", "json", "-q")
        self.assertTrue((self.folder / CDC).is_file())
        self.assertIn(str(self.folder / CDC), run.stderr)

    def test_missing_opener_preserves_analysis_result(self):
        self.opener.unlink()
        run = self.check_run("conn", "--gui", top="atlas")
        self.assertTrue((self.folder / CONN).is_file())
        self.assertIn(str(self.folder / CONN), run.stderr)

    def test_opener_failure_does_not_turn_clean_run_into_error(self):
        self.env["GUI_EXIT"] = "23"
        run = self.check_run("conn", "--gui", code=0, opened=[CONN])
        self.assertIn(str(self.folder / CONN), run.stderr)

    def test_failed_analysis_never_opens_previous_report(self):
        self.check_run("cdc", "--format", "html")
        self.assertTrue((self.folder / CDC).is_file())
        run = self.check_run("cdc", "--gui", top="missing", code=255)
        self.assertIn("missing.sv", run.stderr)

    def test_all_waits_for_summary_before_launch(self):
        (self.folder / "svlens_summary.json").mkdir(parents=True)
        run = self.check_run("all", "--gui", code=255)
        self.assertIn("svlens_summary.json", run.stderr)


if __name__ == "__main__":
    unittest.main()
