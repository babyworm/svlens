"""Exercise the optional launcher without opening windows or requiring Tk."""

import os
import runpy
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from queue import Queue
from unittest.mock import patch

SCRIPT = Path(__file__).resolve().parents[1] / "src/explorer/launcher.py"
LAUNCH = runpy.run_path(str(SCRIPT))


class Launcher(unittest.TestCase):
    def setUp(self):
        workspace = tempfile.TemporaryDirectory()
        self.addCleanup(workspace.cleanup)
        self.work = Path(workspace.name)
        self.rtl = self.work / "top & $(echo foo).sv"
        self.flist = self.work / "cell list.f"
        self.sgdc = self.work / "two clocks.sgdc"
        for path in (self.rtl, self.flist, self.sgdc):
            path.touch()
        self.inputs = [("-I", str(self.work)), ("-F", str(self.flist)), ("", str(self.rtl))]

    def command(self, mode):
        return LAUNCH["command"]("svlens", mode, self.inputs, "top", "out dir", str(self.sgdc), True)

    def test_order_and_modes(self):
        for mode in ("all", "conn", "cdc"):
            with self.subTest(mode=mode):
                cmd = self.command(mode)
                self.assertEqual(cmd[:3], ["svlens", mode, "--gui"])
                self.assertNotIn("--rtl-context", cmd)
                self.assertEqual(cmd[-5:], ["-I", str(self.work), "-F", str(self.flist), str(self.rtl)])
                self.assertEqual(cmd[cmd.index("-o") + 1], "out dir")
                self.assertEqual(cmd[cmd.index("--top") + 1], "top")
                formats = ["--conn-format", "--cdc-format"] if mode == "all" else ["--format"]
                for opt in formats:
                    self.assertEqual(cmd[cmd.index(opt) + 1], "html")
                if mode == "conn":
                    self.assertNotIn(str(self.sgdc), cmd)
                    self.assertNotIn("--extended-checks", cmd)
                else:
                    prefix = "--cdc-" if mode == "all" else "--"
                    self.assertEqual(cmd[cmd.index(prefix + "sgdc") + 1], str(self.sgdc))
                    self.assertIn(prefix + "extended-checks", cmd)

    def test_rtl_context_is_explicit_in_every_mode(self):
        for mode in ("all", "conn", "cdc"):
            with self.subTest(mode=mode):
                cmd = LAUNCH["command"]("svlens", mode, self.inputs, "top", "out", "", False, rtl_context=True)
                self.assertEqual(cmd.count("--rtl-context"), 1)

    def test_validate_again_on_rerun(self):
        self.command("cdc")
        for path in (self.sgdc, self.rtl, self.flist):
            path.unlink()
            with self.assertRaises(ValueError) as error:
                self.command("cdc")
            self.assertIn(str(path), str(error.exception))
            path.touch()
        self.inputs = self.inputs[:1]
        with self.assertRaisesRegex(ValueError, "RTL"):
            self.command("all")

    def test_required_fields_and_optional_cdc_inputs(self):
        for top, output in ((" ", "out"), ("top", "")):
            with self.assertRaises(ValueError):
                LAUNCH["command"]("svlens", "all", self.inputs, top, output, "", False)
        cmd = LAUNCH["command"]("svlens", "cdc", self.inputs, "top", "out", "", False)
        self.assertNotIn("--sgdc", cmd)
        self.assertNotIn("--extended-checks", cmd)

    def test_diagnostics_are_not_launch_failures(self):
        for code in (0, 1, 254, 255):
            with self.subTest(code=code):
                events = Queue()
                cmd = [sys.executable, "-c", "import sys; print(sys.argv[1]); sys.exit(int(sys.argv[2]))",
                       str(self.rtl), str(code)]
                child = LAUNCH["start"](cmd, events)
                self.assertEqual(child.wait(timeout=10), code)
                self.assertEqual(events.get(timeout=3).strip(), str(self.rtl))
                self.assertEqual(events.get(timeout=3), code)
                self.assertEqual(LAUNCH["status"](code)[0], code != 255)
        self.assertFalse(LAUNCH["status"](-15)[0])

    def test_missing_tk_shows_cli_in_embedded_mode(self):
        run = subprocess.run([sys.executable, "-I", "-c",
                              "import sys; sys.modules['tkinter'] = None\n" + SCRIPT.read_text(), "svlens"],
                             capture_output=True, text=True, check=False, timeout=5)
        self.assertEqual(run.returncode, 255)
        self.assertIn("svlens all", run.stderr)
        self.assertNotIn("Traceback", run.stderr)

    @unittest.skipUnless(sys.platform == "linux" and os.environ.get("DISPLAY"), "optional Tk smoke test")
    def test_hidden_window_allows_one_run_at_a_time(self):
        try:
            import tkinter as tk
            from tkinter import filedialog
        except ImportError:
            self.skipTest("Tk is optional")
        try:
            root = tk.Tk()
        except tk.TclError:
            self.skipTest("Tk cannot access the display")
        root.withdraw()
        self.addCleanup(root.destroy)
        root.tk.call("tk", "scaling", 2.0)
        display = LAUNCH["window"]
        display(root, "svlens")
        controls = [w for frame in root.winfo_children() if isinstance(frame, tk.Frame)
                    for w in frame.winfo_children() if isinstance(w, (tk.Button, tk.Radiobutton, tk.Checkbutton))]
        buttons = {w["text"]: w for w in controls}
        with patch.object(filedialog, "askopenfilenames", return_value=(str(self.rtl),)):
            buttons["Add RTL"].invoke()
        top, sgdc, _ = [w for w in root.winfo_children() if isinstance(w, tk.Entry)]
        top.insert(0, "top")
        run = buttons["Run analysis"]
        context = buttons["Include RTL excerpts in HTML"]
        root.update_idletasks()
        self.assertGreaterEqual(root.minsize()[0], context.master.winfo_reqwidth() + 2 * int(root["padx"]))
        launches = []
        with patch.dict(display.__globals__, start=lambda *args: launches.append(args) or object()):
            for index, mode in enumerate(("Connectivity", "CDC"), 1):
                buttons[mode].invoke()
                self.assertEqual(sgdc["state"], "disabled" if index == 1 else "normal")
                if index == 2:
                    context.invoke()
                run.invoke()
                run.invoke()
                self.assertEqual(run["state"], "disabled")
                self.assertEqual(len(launches), index)
                self.assertEqual("--rtl-context" in launches[-1][0], index == 2)
                launches[-1][1].put(254)
                deadline = time.monotonic() + 3
                while run["state"] == "disabled" and time.monotonic() < deadline:
                    root.update()
                    time.sleep(0.01)
                self.assertEqual(run["state"], "normal")
                self.assertEqual(run["text"], "Run again")

    @unittest.skipUnless(sys.platform == "linux", "Tk requires X on Linux")
    def test_no_display_shows_cli(self):
        env = dict(os.environ, DISPLAY="", WAYLAND_DISPLAY="")
        run = subprocess.run([sys.executable, "-I", str(SCRIPT), "svlens"], env=env, capture_output=True,
                             text=True, check=False, timeout=5)
        self.assertEqual(run.returncode, 255)
        self.assertIn("svlens all", run.stderr)
        self.assertNotIn("Traceback", run.stderr)


if __name__ == "__main__":
    unittest.main()
