#!/bin/bash
# Exact-number regression tests for metrics cone extraction: hierarchical
# root names, inline always_ff next state, instance port links, generate
# lanes, for-loop unrolling, if/else and case muxes, depth, normalization,
# truncation and unsupported-construct reporting. Fixtures live under
# tests/sv/metrics/ and document the numbers asserted here.
set -euo pipefail

SVLENS_BINARY="$1"
if [ ! -x "$SVLENS_BINARY" ]; then
    echo "FAIL: missing binary: $SVLENS_BINARY" >&2
    exit 1
fi

OUTDIR="$(mktemp -d)"
trap 'rm -rf "$OUTDIR"' EXIT
M=tests/sv/metrics

fail() { echo "FAIL: $*" >&2; exit 1; }

# run <name> <expected exit> <fixture> <top> [extra args...]
run() {
    local name="$1" want="$2" sv="$3" top="$4"
    shift 4
    local got=0
    "$SVLENS_BINARY" metrics "$sv" --top "$top" -o "$OUTDIR/$name" "$@" \
        >"$OUTDIR/$name.out" 2>"$OUTDIR/$name.err" || got=$?
    [ "$got" -eq "$want" ] || { cat "$OUTDIR/$name.err" >&2; fail "$name: expected exit $want, got $got"; }
}

# check <name> <label>: runs the python assertions on stdin against report <name>.
# Helpers: r (report), root(id, kind='output'), approx_ids(), unsup(kind).
check() {
    local name="$1" label="$2" body
    body="$(cat)"
    python3 - "$OUTDIR/$name/metrics_report.json" <<PY || fail "$label"
import json, sys
r = json.load(open(sys.argv[1]))
def root(rid, kind="output"):
    hits = [x for x in r["roots"] if x["root_id"] == rid and x["root_kind"] == kind]
    assert len(hits) == 1, f"root {kind}:{rid}: {len(hits)} matches in {[(x['root_kind'], x['root_id']) for x in r['roots']]}"
    return hits[0]
def expect(rid, kind="output", **want):
    got = root(rid, kind)
    bad = {k: (got[k], v) for k, v in want.items() if got[k] != v}
    assert not bad, f"{kind}:{rid} (got, want): {bad}"
def unsup(kind):
    return [u for u in r["unsupported"] if u["kind"] == kind]
keys = [(x["root_kind"], x["root_id"]) for x in r["roots"]]
assert len(keys) == len(set(keys)), f"duplicate (root_kind, root_id): {keys}"
assert all("__unknown" not in x["root_id"] for x in r["roots"]), keys
$body
PY
    echo "PASS: $label"
}

# ============================================================
# metrics-02: hierarchical root ids keep instances apart
# ============================================================
run hier 0 "$M/hier_ff_roots.sv" hier_ff_roots
check hier "hierarchical ff_d root ids" <<'PY'
assert sorted(keys) == [("ff_d", "u0.dout"), ("ff_d", "u1.dout"), ("output", "y0"), ("output", "y1")], keys
expect("u0.dout", "ff_d", raw_node_count=3, logic_depth_est=1, source_inputs=1, approximate=False)
expect("u1.dout", "ff_d", raw_node_count=6, logic_depth_est=3, source_inputs=1, approximate=False)
expect("y0", raw_node_count=1, logic_depth_est=0, source_ffs=1)
PY

run hier_same 0 "$M/hier_ff_roots.sv" hier_ff_roots \
    --baseline "$OUTDIR/hier/metrics_report.json" --fail-on-regression
check hier_same "unchanged hierarchical design diffs to zero" <<'PY'
d = r["baseline_diff"]
assert (d["regressions"], d["improvements"], d["new_roots"], d["removed_roots"],
        d["total_raw_delta"], d["matched_roots"]) == (0, 0, 0, 0, 0, 4), d
PY

run hier_grow 2 "$M/hier_ff_roots.sv" hier_ff_roots -D GROW_U0 \
    --baseline "$OUTDIR/hier/metrics_report.json" --fail-on-regression
check hier_grow "growth in one instance is a regression of that instance" <<'PY'
d = r["baseline_diff"]
assert d["regressions"] == 1 and d["matched_roots"] == 4 and d["new_roots"] == 0, d
by = {(x["root_kind"], x["root_id"]): x for x in d["root_diffs"]}
u0, u1 = by[("ff_d", "u0.dout")], by[("ff_d", "u1.dout")]
assert u0["regression"] and u0["raw_delta"] == 2 and u0["depth_delta"] == 1, u0
assert not u1["regression"] and u1["raw_delta"] == 0, u1
PY

# ============================================================
# metrics-03: inline always_ff next state, reset and enable
# ============================================================
run ffin 0 "$M/ff_inline_next.sv" ff_inline_next
check ffin "inline next-state ff_d roots" <<'PY'
expect("q1", "ff_d", raw_node_count=1, logic_depth_est=1, source_inputs=2, approximate=False)
expect("q2", "ff_d", raw_node_count=1, logic_depth_est=1, source_inputs=2, approximate=False)
expect("q3", "ff_d", raw_node_count=0, logic_depth_est=0, source_inputs=1, approximate=False)
assert r["analysis"]["raw_transform_count"] == 2, r["analysis"]
PY

run ffasync 0 "$M/ff_inline_next.sv" ff_async_reset_enable
check ffasync "async reset excluded, enable is a mux" <<'PY'
expect("acc", "ff_d", raw_node_count=3, logic_depth_est=3, source_inputs=2, source_ffs=1,
       gate_cost_proxy=192, approximate=False)
paths = [(p["source_ff"], p["dest_ff"]) for p in r["ff_paths"]]
assert paths == [("acc", "acc")], paths
PY

run ffsync 0 "$M/ff_inline_next.sv" ff_sync_reset_enable
check ffsync "sync reset and enable are muxes" <<'PY'
expect("acc", "ff_d", raw_node_count=4, logic_depth_est=4, source_inputs=3, source_ffs=1,
       approximate=False)
PY

run ffpart 0 "$M/ff_inline_next.sv" ff_part_select
check ffpart "register read through part selects keeps its ff path" <<'PY'
expect("s2", "ff_d", raw_node_count=3, logic_depth_est=1, source_ffs=1, approximate=False)
paths = [(p["source_ff"], p["dest_ff"]) for p in r["ff_paths"]]
assert paths == [("s1", "s2")], paths
PY

# ============================================================
# metrics-04: cones cross instance ports
# ============================================================
run hpass 0 "$M/hier_passthrough.sv" hier_passthrough
check hpass "six pass-through levels reach the primary input" <<'PY'
expect("y", raw_node_count=13, logic_depth_est=0, gate_cost_proxy=0, source_inputs=1,
       approximate=False)
PY

run harr 0 "$M/hier_passthrough.sv" hier_inst_array --emit-raw-graph
check harr "instance array elements are linked per element" <<'PY'
expect("y", raw_node_count=10, logic_depth_est=1, source_inputs=1, approximate=False)
links = sorted((n["detail"], n["output"]) for n in r["raw_graph"]["nodes"]
               if n["detail"] in ("port_in", "port_out"))
assert links == [("port_in", "u[0].i"), ("port_in", "u[1].i"),
                 ("port_out", "y[15:8]"), ("port_out", "y[7:0]")], links
PY

run hcone 0 "$M/hierarchy_cone.sv" hierarchy_cone
check hcone "submodule logic is in the parent output cone" <<'PY'
expect("result", raw_node_count=7, logic_depth_est=2, source_inputs=2, approximate=False)
PY

# ============================================================
# metrics-05: generate lanes read the parent signals
# ============================================================
run glanes 0 "$M/generate_lanes.sv" generate_lanes
check glanes "generate-for lanes reach data_out" <<'PY'
expect("data_out", raw_node_count=16, logic_depth_est=1, source_inputs=2,
       normalized_transform_count=4, repeated_lane_group_count=4, approximate=False)
PY

# ============================================================
# metrics-06: bounded for loops unroll up to --max-for-unroll
# ============================================================
run floop 0 "$M/for_loop.sv" for_loop
check floop "4-iteration loop unrolled" <<'PY'
expect("data_out", raw_node_count=12, logic_depth_est=1, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run floop4 0 "$M/for_loop.sv" for_loop --max-for-unroll 4
check floop4 "loop at exactly --max-for-unroll is unrolled" <<'PY'
expect("data_out", raw_node_count=12, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run floop3 0 "$M/for_loop.sv" for_loop --max-for-unroll 3
check floop3 "loop over --max-for-unroll is approximate" <<'PY'
expect("data_out", approximate=True)
too = unsup("for_loop_too_large")
assert len(too) == 1 and too[0]["count"] == 1, r["unsupported"]
assert "--max-for-unroll 3" in too[0]["examples"][0], too
assert [u["kind"] for u in r["unsupported"]] == ["for_loop_too_large"], r["unsupported"]
PY

run fbounds 0 "$M/for_loop_bounds.sv" for_loop_bounds
check fbounds "2000-iteration loop over the default limit" <<'PY'
expect("y_small", raw_node_count=9, logic_depth_est=4, approximate=False)
expect("y_big", approximate=True)
too = unsup("for_loop_too_large")
assert len(too) == 1 and too[0]["count"] == 1, r["unsupported"]
ex = too[0]["examples"][0]
assert "at tests/sv/metrics/for_loop_bounds.sv:19" in ex and "affects roots: output:y_big" in ex, ex
assert r["summary"]["approximate_cones"] == 1, r["summary"]
PY

run fbounds_full 0 "$M/for_loop_bounds.sv" for_loop_bounds --max-for-unroll 2000 --max-depth 5000
check fbounds_full "2000-iteration loop unrolled when allowed" <<'PY'
expect("y_big", raw_node_count=4001, logic_depth_est=2000, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

# ============================================================
# metrics-07: if/else and case become compare + mux
# ============================================================
run ifelse 0 "$M/if_else_mux.sv" if_else_mux
check ifelse "procedural if/else equals the ternary" <<'PY'
for rid in ("y_proc", "y_assign"):
    expect(rid, raw_node_count=3, logic_depth_est=2, gate_cost_proxy=26, source_inputs=3,
           approximate=False)
PY

run casemux 0 "$M/case_mux.sv" case_mux --emit-cones
check casemux "case selector reaches the cone" <<'PY'
expect("y", raw_node_count=7, logic_depth_est=4, gate_cost_proxy=81, source_inputs=4,
       approximate=False)
ops = sorted(n["op"] for n in r["cone_detail"][0]["nodes"])
assert ops.count("compare") == 3 and ops.count("mux") == 3, ops
PY

# ============================================================
# metrics-10 / metrics-22: order-independent depth, truncation flagged
# ============================================================
run dorder 0 "$M/depth_operand_order.sv" depth_operand_order
check dorder "depth independent of operand order" <<'PY'
for rid in ("y1", "y2"):
    expect(rid, raw_node_count=8, logic_depth_est=4, source_inputs=4, approximate=False)
PY

run dcut 0 "$M/depth_operand_order.sv" depth_operand_order --max-depth 2
check dcut "--max-depth truncation marks cones approximate" <<'PY'
for rid in ("y1", "y2"):
    expect(rid, raw_node_count=2, approximate=True)
assert r["summary"]["approximate_cones"] == 2, r["summary"]
PY

# ============================================================
# metrics-11: only repeated bit-lanes collapse
# ============================================================
run dops 0 "$M/distinct_ops.sv" distinct_ops
check dops "distinct same-shape operations are not lanes" <<'PY'
expect("w", raw_node_count=15, normalized_transform_count=15, repeated_lane_group_count=0)
expect("s", raw_node_count=6, normalized_transform_count=6, repeated_lane_group_count=0)
PY

run rlanes 0 "$M/repeated_lanes.sv" repeated_lanes
check rlanes "per-byte lanes still collapse" <<'PY'
expect("y", raw_node_count=16, normalized_transform_count=4, repeated_lane_group_count=4)
PY

# ============================================================
# metrics-19: wiring adds no depth
# ============================================================
run wchain 0 "$M/wire_chain.sv" wire_chain
check wchain "rename chain has depth 0" <<'PY'
expect("y", raw_node_count=13, logic_depth_est=0, gate_cost_proxy=0, source_inputs=1)
expect("z", raw_node_count=2, logic_depth_est=1)
PY

# ============================================================
# metrics-12: unsupported constructs mark the roots they reach
# ============================================================
run unsup 0 "$M/unsupported_construct.sv" unsupported_construct
check unsup "unsupported example names location and roots" <<'PY'
expect("q", approximate=True)
expect("y", approximate=False)
assert r["summary"]["approximate_cones"] == 1, r["summary"]
ev = unsup("procedural_block")
assert len(ev) == 1, r["unsupported"]
assert ev[0]["examples"] == ["unsupported procedural block kind: always_latch at "
                             "tests/sv/metrics/unsupported_construct.sv:13; affects roots: output:q"], ev
PY

# ============================================================
# metrics-23: no CDC-hint provenance
# ============================================================
for fx in ff_path ff_deep_pipeline; do
    run "prov_$fx" 0 "$M/$fx.sv" "$fx"
    check "prov_$fx" "$fx ff_paths provenance" <<'PY'
levels = {p["provenance_level"] for p in r["ff_paths"]}
assert r["ff_paths"] and levels <= {"provenance_backed", "partial_slice"}, levels
PY
done

"$SVLENS_BINARY" metrics --help >"$OUTDIR/help.txt" 2>&1 || true
if grep -qi "cdc hint\|hint_only" "$OUTDIR/help.txt"; then
    fail "metrics help still claims CDC hint data"
fi
grep -q "unrolled up to --max-for-unroll" "$OUTDIR/help.txt" ||
    fail "metrics help Limitations do not describe for-loop unrolling"
echo "PASS: metrics help makes no CDC-hint claim"
