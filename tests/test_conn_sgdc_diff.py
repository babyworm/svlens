"""A required SGDC path may move to a different sink on the same source."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

BINARY = Path(sys.argv[1]).resolve()
RTL = (Path(__file__).parent / "conn/paired/sgdc_paths.sv").read_text()


def check(folder, target, *, baseline=None, extra=""):
    (folder / "paths.sgdc").write_text(
        f"current_design top\n{extra}require_path -from top.u0.o -to top.{target}.i\n")
    cmd = [BINARY, "conn", "design.sv", "--top", "top", "--sgdc", "paths.sgdc",
           "--format", "json", "-o", "out", "--fail-on", "none"]
    if baseline:
        cmd.extend(["--diff", baseline, "--fail-on-diff"])
    p = subprocess.run(cmd, cwd=folder, capture_output=True, text=True, timeout=30)
    assert p.returncode in (0, 1), p.stderr
    return p.returncode, json.loads((folder / "out/connect_report.json").read_text())


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    rtl = RTL.replace("wire y,z", "wire y,z,t").replace("r1(w,z)", "r1(w,z), r2(w,t)")
    (root / "design.sv").write_text(rtl)
    _, original = check(root, "r1")
    assert [i["type"] for i in original["issues"]] == ["EXPECT_MISSING"]
    base = root / "base.json"
    base.write_text(json.dumps(original))
    code, changed = check(root, "r2", baseline=base)
    assert code == 1 and changed["diff"]["counts"]["issues_added"] == 1, changed["diff"]
    assert changed["diff"]["counts"]["issues_resolved"] == 1
    assert changed["connections"] == original["connections"]
    assert changed["issues"][0]["sgdc_to"] == "top.r2.i"
    assert "dest" not in changed["issues"][0]
    code, same = check(root, "r1", baseline=base, extra="# moved\n\n")
    assert code == 0 and same["diff"]["counts"]["issues_added"] == 0
    code, repaired = check(root, "r0", baseline=base)
    assert code == 0 and repaired["issues"] == []
