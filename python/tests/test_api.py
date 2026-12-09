import json
import os
import stat
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "python"))
import svlens

# Stand-in for the svlens executable: writes the report named by FAKE_REPORT
# into the -o directory (unless FAKE_REPORT is empty), echoes FAKE_STDERR,
# records its argv in FAKE_ARGV, and exits with FAKE_EXIT.
FAKE_SVLENS = textwrap.dedent(f"""\
    #!{sys.executable}
    import json, os, sys
    from pathlib import Path
    args = sys.argv[1:]
    Path(os.environ["FAKE_ARGV"]).write_text(json.dumps(args))
    out = Path(args[args.index("-o") + 1])
    out.mkdir(parents=True, exist_ok=True)
    if os.environ.get("FAKE_REPORT"):
        (out / os.environ["FAKE_REPORT"]).write_text('{{"summary": {{}}}}')
    sys.stderr.write(os.environ.get("FAKE_STDERR", ""))
    sys.exit(int(os.environ.get("FAKE_EXIT", "0")))
    """)


class ApiTests(unittest.TestCase):
    binary = Path(os.environ.get("SVLENS_BINARY", ROOT / "build" / "svlens"))

    def test_conn_returns_findings_even_when_exit_is_nonzero(self):
        report = svlens.conn(
            [ROOT / "tests/sv/conn_modport_width_pos.sv"],
            top="conn_modport_width_pos", binary=self.binary)
        self.assertGreater(report["summary"]["warnings"], 0)
        self.assertTrue(any(issue.get("file") for issue in report["issues"]))
        self.assertGreater(report.exit_code, 0)
        self.assertIsNone(report.output_dir)

    def test_metrics_and_all_modes_return_json(self):
        fixture = ROOT / "tests/sv/metrics/simple_cone.sv"
        metrics = svlens.metrics([fixture], top="simple_cone", binary=self.binary)
        self.assertGreater(metrics["summary"]["outputs_analyzed"], 0)
        combined = svlens.all_modes([fixture], top="simple_cone", binary=self.binary)
        self.assertEqual(combined["summary"]["mode"], "all")
        self.assertIn("roots", combined["metrics"])

    def test_single_path_string_is_one_source_file(self):
        fixture = str(ROOT / "tests/sv/metrics/simple_cone.sv")
        report = svlens.metrics(fixture, top="simple_cone", binary=self.binary)
        self.assertGreater(report["summary"]["outputs_analyzed"], 0)
        report = svlens.metrics(Path(fixture), top="simple_cone", binary=self.binary)
        self.assertGreater(report["summary"]["outputs_analyzed"], 0)

    def test_all_modes_never_returns_paths_into_a_deleted_directory(self):
        fixture = ROOT / "tests/sv/metrics/simple_cone.sv"
        combined = svlens.all_modes([fixture], top="simple_cone", binary=self.binary)
        self.assertTrue(combined["summary"]["reports"])
        self.assertTrue(all(value is None for value in combined["summary"]["reports"].values()))
        self.assertTrue(all(value is None for value in combined["summary"]["outputs"].values()))

    def test_output_dir_keeps_reports_at_the_returned_paths(self):
        fixture = ROOT / "tests/sv/metrics/simple_cone.sv"
        with tempfile.TemporaryDirectory() as keep:
            combined = svlens.all_modes([fixture], top="simple_cone", binary=self.binary,
                                        output_dir=Path(keep) / "reports")
            self.assertEqual(combined.output_dir, Path(keep) / "reports")
            for path in combined["summary"]["reports"].values():
                self.assertTrue(Path(path).is_file(), path)
            report = svlens.conn([fixture], top="simple_cone", binary=self.binary,
                                 output_dir=keep)
            self.assertTrue((Path(keep) / "connect_report.json").is_file())
            self.assertEqual(report.output_dir, Path(keep))

    def test_reserved_extra_args_raise_value_error(self):
        for flag in ("-o", "--output", "--format", "--top"):
            with self.subTest(flag=flag), self.assertRaisesRegex(ValueError, flag):
                svlens.conn(["a.sv"], top="top", binary=self.binary,
                            extra_args=[flag, "x"])
        with self.assertRaisesRegex(ValueError, "--cdc-format"):
            svlens.all_modes(["a.sv"], top="top", binary=self.binary,
                             extra_args=["--cdc-format", "md"])
        with self.assertRaises(TypeError):
            svlens.cdc(["a.sv"], top="top", binary=self.binary, extra_args="--strict")

    def test_missing_binary_is_reported_as_not_found(self):
        with self.assertRaisesRegex(svlens.SvlensError, "not found.*/nonexistent/svlens"):
            svlens.conn(["missing.sv"], top="top", binary="/nonexistent/svlens")
        with self.assertRaisesRegex(svlens.SvlensError, "not found.*on PATH"):
            svlens.conn(["missing.sv"], top="top", binary="svlens-no-such-command")
        with mock.patch.dict(os.environ, {"PATH": ""}):
            os.environ.pop("SVLENS_BINARY", None)
            with self.assertRaisesRegex(svlens.SvlensError,
                                        "binary=.*SVLENS_BINARY.*PATH"):
                svlens.conn(["missing.sv"], top="top")

    def test_non_executable_binary_is_reported_as_not_runnable(self):
        with tempfile.NamedTemporaryFile(prefix="svlens-") as plain:
            with self.assertRaisesRegex(svlens.SvlensError, "not runnable"):
                svlens.conn(["missing.sv"], top="top", binary=plain.name)


class ExitCodeContractTests(unittest.TestCase):
    """Exit 255 is a failure; 0..254 is a completed run with a report."""

    def setUp(self):
        self.work = tempfile.TemporaryDirectory()
        self.addCleanup(self.work.cleanup)
        work = Path(self.work.name)
        self.binary = work / "svlens"
        self.binary.write_text(FAKE_SVLENS)
        self.binary.chmod(self.binary.stat().st_mode | stat.S_IXUSR)
        self.argv = work / "argv.json"
        environment = mock.patch.dict(os.environ, {"FAKE_ARGV": str(self.argv)})
        environment.start()
        self.addCleanup(environment.stop)

    def fake(self, exit_code, report="", stderr=""):
        os.environ.update(FAKE_EXIT=str(exit_code), FAKE_REPORT=report,
                          FAKE_STDERR=stderr)

    def test_exit_255_raises_with_svlens_diagnostics(self):
        diagnostic = "rtl/bad.sv:2:16: error: expected expression\n"
        self.fake(255, stderr=diagnostic)
        with self.assertRaises(svlens.SvlensError) as caught:
            svlens.conn(["rtl/bad.sv"], top="top", binary=self.binary)
        self.assertIn("failed (exit 255)", str(caught.exception))
        self.assertIn("rtl/bad.sv:2:16: error: expected expression", str(caught.exception))
        self.assertEqual(caught.exception.returncode, 255)
        self.assertEqual(caught.exception.stderr, diagnostic)

    def test_exit_255_is_a_failure_even_if_a_report_exists(self):
        self.fake(255, report="cdc_report.json", stderr="svlens cdc: error: bad\n")
        with self.assertRaisesRegex(svlens.SvlensError, "svlens cdc: error: bad"):
            svlens.cdc(["a.sv"], top="top", binary=self.binary)

    def test_finding_counts_return_the_report_and_exit_code(self):
        for exit_code in (1, 3, 254):
            with self.subTest(exit_code=exit_code):
                self.fake(exit_code, report="connect_report.json",
                          stderr="svlens conn: warning: something\n")
                report = svlens.conn(["a.sv"], top="top", binary=self.binary)
                self.assertEqual(report, {"summary": {}})
                self.assertEqual(report.exit_code, exit_code)
                self.assertIn("warning", report.stderr)

    def test_metrics_regression_exit_is_not_an_error(self):
        self.fake(2, report="metrics_report.json")
        report = svlens.metrics(["a.sv"], top="top", binary=self.binary,
                                extra_args=["--fail-on-regression"])
        self.assertEqual(report.exit_code, 2)

    def test_completed_run_without_report_is_an_error(self):
        self.fake(0)
        with self.assertRaisesRegex(svlens.SvlensError, "exited 0 without writing"):
            svlens.cdc(["a.sv"], top="top", binary=self.binary)

    def test_filelist_is_passed_with_capital_f(self):
        self.fake(0, report="connect_report.json")
        svlens.conn(filelist="rtl/files.f", top="top", binary=self.binary,
                    extra_args=["--check-protocol"])
        argv = json.loads(self.argv.read_text())
        self.assertEqual(argv[-3:], ["--check-protocol", "-F", "rtl/files.f"])

    def test_binary_found_through_environment_then_path(self):
        self.fake(0, report="connect_report.json")
        with mock.patch.dict(os.environ, {"SVLENS_BINARY": str(self.binary)}):
            self.assertEqual(svlens.conn("a.sv", top="top").exit_code, 0)
        with mock.patch.dict(os.environ, {"PATH": str(self.binary.parent)}):
            os.environ.pop("SVLENS_BINARY", None)
            self.assertEqual(svlens.conn("a.sv", top="top").exit_code, 0)


if __name__ == "__main__":
    unittest.main()
