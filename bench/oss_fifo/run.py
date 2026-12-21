"""Check two pinned upstream FIFOs and single-change controls, without a checkout."""

import argparse
import hashlib
import json
import re
import subprocess
import tempfile
import urllib.request
from pathlib import Path


SOURCES = {
    "afifo": ("ZipCPU/wb2axip", "2e8d3bc2d26ddc33d1881022a2a2b9d3f0c16b9b",
              "0e7684db3b4141e5bed2a46ff94f16e4a71d9ea12f74455318439b65c79e1165"),
    "axis_async_fifo": ("alexforencich/verilog-axis", "48ff7a7e2ef782cf778d47910cf85835c64b1bce",
                        "fe5ff09a96a5f6fd13606529e0265f3e44aca308dcd83121f963f1dc7d53fb40"),
}


def source(top, directory):
    project, rev, expected = SOURCES[top]
    if directory:
        data = (directory / f"{top}.v").read_bytes()
    else:
        url = f"https://raw.githubusercontent.com/{project}/{rev}/rtl/{top}.v"
        with urllib.request.urlopen(url, timeout=30) as response:
            data = response.read()
    if hashlib.sha256(data).hexdigest() != expected:
        raise ValueError(f"source mismatch for {project}@{rev}/rtl/{top}.v")
    return data.decode()


def change(rtl, old, new):
    if rtl.count(old) != 1:
        raise ValueError(f"expected one mutation site for {old!r}")
    return rtl.replace(old, new)


def write_when_full(afifo):
    return change(afifo, "if (i_wr && !o_wr_full)\n\t\tmem[", "if (i_wr)\n\t\tmem[")


def cases(afifo, axis):
    neutral = afifo.replace("afifo", "queue").replace("wgray", "sent").replace("rgray", "seen")
    neutral = re.sub(r"\bmem\b", "bank", neutral).replace("wr_addr", "write_count").replace("rd_addr", "read_count")
    binary = change(afifo, "next_wr_addr ^ (next_wr_addr >> 1)", "next_wr_addr")
    yield "default", "afifo", afifo
    yield "neutral_names", "queue", neutral
    yield "binary", "afifo", binary
    yield "binary_renamed", "afifo", re.sub(r"\bwgray\b", "wptr_gray", binary)
    yield "bypass", "afifo", change(afifo, "{ wgray_cross, wgray };", "{ wgray, wgray };")
    yield "opposite_edge", "afifo", change(afifo, "posedge i_rclk)\n\t\tif (lcl_read)",
                                            "negedge i_rclk)\n\t\tif (lcl_read)")
    yield "write_when_full", "afifo", write_when_full(afifo)
    yield "three_stages", "afifo", change(afifo, "NFF    = 2", "NFF    = 3")
    yield from axis_cases(axis)


def axis_cases(axis):
    yield "axis", "axis_async_fifo", axis
    for name, old, new in (
        ("binary", "bin2gray = b ^ (b >> 1);", "bin2gray = b;"),
        ("step_two", "rd_ptr_temp = rd_ptr_reg + 1;", "rd_ptr_temp = rd_ptr_reg + 2;"),
        ("ignore_empty", "if (!empty && !m_rst_sync3_reg", "if (!m_rst_sync3_reg"),
        ("ignore_full", "(!full || MARK_WHEN_FULL)", "(1'b1 || MARK_WHEN_FULL)"),
        ("address_zero", "<= mem[rd_ptr_reg[ADDR_WIDTH-1:0]];", "<= mem[0];"),
        ("ignore_reset", "if (!empty && !m_rst_sync3_reg", "if (!empty"),
        ("force_valid", "m_axis_tvalid_pipe_reg[0] <= 1'b0;", "m_axis_tvalid_pipe_reg[0] <= 1'b1;"),
        ("bypass", "rd_ptr_gray_sync2_reg <= rd_ptr_gray_sync1_reg;", "rd_ptr_gray_sync2_reg <= rd_ptr_gray_reg;"),
    ):
        yield "axis_" + name, "axis_async_fifo", change(axis, old, new)


AXIS_REVIEW = {
    "axis_binary": "binary_write_pointer",
    "axis_step_two": "read_pointer_stride",
    "axis_ignore_empty": "empty_guard",
    "axis_ignore_full": "full_guard",
    "axis_address_zero": "fixed_read_address",
    "axis_ignore_reset": "clear_guard",
    "axis_force_valid": "unconditional_valid",
}


def check_axis(case, rows):
    # Require evidence on the affected paths. New findings on other paths are welcome.
    def paths(src, dst):
        return [r for r in rows if r["source"] == f"axis_async_fifo.{src}" and
                r["dest"] == f"axis_async_fifo.{dst}"]

    def violation(src, dst):
        return any(r["category"] == "VIOLATION" and r["rule"] == "Ac_cdc01" and not r["fifo_structure"]
                   for r in paths(src, dst))

    expected = [AXIS_REVIEW[case]] if case in AXIS_REVIEW else []
    storage = paths("mem", "m_axis_pipe_reg")
    if (not violation("mem", "m_axis_pipe_reg") or len(storage) != 1 or
            storage[0].get("fifo_review", []) != expected):
        return False
    if case == "axis_bypass":
        return all(violation("rd_ptr_gray_reg", f"rd_ptr_gray_sync{i}_reg") for i in (1, 2))
    if case == "axis":
        return all(any(r["sync_type"] == "two_ff" and r.get("sync_stages") == 2
                       for r in paths(f"{side}_ptr_gray_reg", f"{side}_ptr_gray_sync1_reg"))
                   for side in ("rd", "wr"))
    if case in {"axis_binary", "axis_step_two"}:
        side = "wr" if case == "axis_binary" else "rd"
        return any(r["category"] in {"CAUTION", "VIOLATION"} and not r["fifo_structure"]
                   for r in paths(f"{side}_ptr_gray_reg", f"{side}_ptr_gray_sync1_reg"))
    return True


def verdict(case, rows):
    if case.startswith("axis"):
        ok = check_axis(case, rows)
    elif case in {"default", "neutral_names", "three_stages", "write_when_full"}:
        read, write, storage = ("seen", "sent", "bank") if case == "neutral_names" else ("rgray", "wgray", "mem")
        chain, stages = ("three_ff", 3) if case == "three_stages" else ("two_ff", 2)
        expected = {(read, "read_pointer", chain), (write, "write_pointer", chain),
                    (storage, "storage", "async_fifo")}
        actual = {(r["source"].split(".")[-1], (r["fifo_structure"] or {}).get("role"), r["sync_type"])
                  for r in rows}
        ok = len(rows) == 3 and actual == expected and all(
            r["fifo_structure"]["gray_evidence"] == "proven" for r in rows)
        for row in rows:
            if row["sync_type"] == "async_fifo" and case == "write_when_full":
                ok = ok and row["category"] == "CAUTION" and row["rule"] == "Ac_cdc13"
            else:
                ok = ok and row["category"] == "INFO"
            if row["sync_type"] == chain:
                ok = ok and row["sync_stages"] == stages
    else:
        ok = any(r["source"] == "afifo.mem" and r["category"] == "VIOLATION" and
                 r["rule"] == "Ac_cdc01" and not r["fifo_structure"] for r in rows)
        if case == "opposite_edge":
            ok = ok and {r["fifo_structure"]["role"] for r in rows if r["fifo_structure"]} == {
                "read_pointer", "write_pointer"}
        else:
            pointer = "afifo.wptr_gray" if case == "binary_renamed" else "afifo.wgray"
            finding = ("VIOLATION", "Ac_cdc01") if case == "bypass" else ("CAUTION", "Ac_cdc04")
            ok = ok and not any(r["fifo_structure"] for r in rows)
            matches = {r["dest"] for r in rows if r["source"] == pointer and (r["category"], r["rule"]) == finding}
            expected = {"afifo.rd_wgray", "afifo.wgray_cross"} if case == "bypass" else {"afifo.wgray_cross"}
            ok = ok and matches == expected
    return "pass" if ok else "fail"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--svlens", type=Path, default=Path("build/svlens"))
    parser.add_argument("--source-dir", type=Path, help="offline directory with afifo.v and axis_async_fifo.v")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    binary = args.svlens.resolve(strict=True)
    inputs = [source(top, args.source_dir) for top in SOURCES]
    args.output.mkdir(parents=True, exist_ok=False)
    results = {}
    for name, top, rtl in cases(*inputs):
        out = args.output.resolve() / name
        with tempfile.TemporaryDirectory() as tmp:
            filename = f"{top}.v"
            Path(tmp, filename).write_bytes(rtl.encode())
            run = subprocess.run([binary, "cdc", "--top", top, filename, "--format", "json", "-o", out],
                                 cwd=tmp, capture_output=True, text=True, timeout=60)
        if not 0 <= run.returncode < 255:
            raise RuntimeError(f"{name} failed ({run.returncode}) {run.stdout} {run.stderr}")
        report = json.loads((out / "cdc_report.json").read_text())
        counts = report["summary"]
        rows = report["crossings"]
        storage = "bank" if name == "neutral_names" else "mem"
        if not any(r["source"] == f"{top}.{storage}" for r in rows) or run.returncode != counts["violations"]:
            raise ValueError(f"{name} missing crossings or inconsistent exit code")
        status = verdict(name, rows)
        roles = [r["fifo_structure"]["role"] for r in rows if r["fifo_structure"]]
        results[name] = {"verdict": status, "summary": counts, "fifo_roles": roles,
                         "source_sha256": hashlib.sha256(rtl.encode()).hexdigest()}
        reviews = [code for r in rows for code in r.get("fifo_review", [])]
        if reviews:
            results[name]["fifo_review"] = reviews
        print(f"{name:<18} {status:<7} {counts['violations']}V {counts['cautions']}C {counts['info']}I  {roles} {reviews}")
    evaluation = {"svlens_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
                  "revisions": {project: rev for project, rev, _ in SOURCES.values()}, "cases": results}
    (args.output / "evaluation.json").write_text(json.dumps(evaluation, indent=2) + "\n")
    return int(any(row["verdict"] == "fail" for row in results.values()))


if __name__ == "__main__":
    raise SystemExit(main())
