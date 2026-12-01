#!/bin/bash
set -euo pipefail

BINARY="$1"
if [ ! -x "$BINARY" ]; then
    echo "ERROR: $BINARY not found or not executable"
    exit 1
fi

OUTDIR="$(mktemp -d "${TMPDIR:-/tmp}/sv-cdc-golden-test.XXXXXX")"
trap 'rm -rf "$OUTDIR"' EXIT

echo "=== CDC Golden Integration Test ==="

check_fixture() {
    local name="$1"
    local top="$2"
    local sv="tests/cdc/basic/${name}.sv"
    local sdc="tests/cdc/basic/${name}.sdc"
    local golden="tests/cdc/golden/${name}.json"
    local out="$OUTDIR/${name}"

    local expected_violations
    local expected_infos
    local expected_crossings
    expected_violations="$(grep -o '"expected_violations":[[:space:]]*[0-9]\+' "$golden" | grep -o '[0-9]\+')"
    expected_infos="$(grep -o '"expected_infos":[[:space:]]*[0-9]\+' "$golden" | grep -o '[0-9]\+')"
    expected_crossings="$(grep -o '"expected_crossings":[[:space:]]*[0-9]\+' "$golden" | grep -o '[0-9]\+')"

    # Optional SDC companion: tests/cdc/basic/<name>.sdc is passed via --sdc
    # when present.  Pre-initialize so -u never sees an unbound array.
    local -a sdc_args=()
    if [ -f "$sdc" ]; then
        sdc_args=(--sdc "$sdc")
    fi

    # Optional flags sidecar: tests/cdc/basic/<name>.flags is read into
    # an array of additional arguments. One whitespace-separated token
    # per line; lines starting with `#` are comments. Lets fixtures
    # opt into rule-specific runner flags (e.g. --glitch-free-mux-cell)
    # without bloating every fixture invocation.
    local flags_file="tests/cdc/basic/${name}.flags"
    local -a extra_flags=()
    if [ -f "$flags_file" ]; then
        while IFS= read -r line; do
            [ -z "$line" ] && continue
            case "$line" in \#*) continue ;; esac
            for token in $line; do
                extra_flags+=("$token")
            done
        done < "$flags_file"
    fi

    set +e
    "$BINARY" cdc --top "$top" "$sv" \
        ${sdc_args[@]+"${sdc_args[@]}"} \
        ${extra_flags[@]+"${extra_flags[@]}"} \
        --format json -o "$out" >/dev/null 2>&1
    local exit_code=$?
    set -e

    if [ "$exit_code" -ne "$expected_violations" ]; then
        echo "FAIL: ${name} expected exit ${expected_violations}, got ${exit_code}"
        exit 1
    fi

    local actual_violations
    local actual_infos
    local actual_crossings
    actual_violations="$(grep -o '"violations":[[:space:]]*[0-9]\+' "$out/cdc_report.json" | head -1 | grep -o '[0-9]\+')"
    actual_infos="$(grep -o '"info":[[:space:]]*[0-9]\+' "$out/cdc_report.json" | head -1 | grep -o '[0-9]\+')"
    actual_crossings="$(grep -c '"id":' "$out/cdc_report.json" || true)"

    if [ "$actual_violations" -ne "$expected_violations" ]; then
        echo "FAIL: ${name} expected violations ${expected_violations}, got ${actual_violations}"
        exit 1
    fi
    if [ "$actual_infos" -ne "$expected_infos" ]; then
        echo "FAIL: ${name} expected infos ${expected_infos}, got ${actual_infos}"
        exit 1
    fi
    if [ "$actual_crossings" -ne "$expected_crossings" ]; then
        echo "FAIL: ${name} expected crossings ${expected_crossings}, got ${actual_crossings}"
        exit 1
    fi

    echo "PASS: ${name}"
}

check_fixture "01_no_crossing" "single_domain"
check_fixture "02_missing_sync" "missing_sync"
check_fixture "03_two_ff_sync" "two_ff_sync"
check_fixture "04_three_ff_sync" "three_ff_sync"
check_fixture "05_comb_before_sync" "comb_before_sync"
check_fixture "06_submodule_sync" "submodule_sync"
check_fixture "07_handshake_req_ack" "handshake_req_ack"
check_fixture "08_gray_fifo_ptr" "gray_fifo_ptr"
check_fixture "09_pulse_sync" "pulse_sync"
check_fixture "10_naming_no_false_clock" "naming_no_false_clock"
check_fixture "11_sdc_async_groups" "sdc_async_groups"
check_fixture "12_multi_crossing_mixed" "multi_crossing_mixed"
check_fixture "13_three_domain_chain" "three_domain_chain"
check_fixture "14_single_ff_only" "single_ff_only"
check_fixture "15_bus_cdc_no_gray" "bus_cdc_no_gray"
check_fixture "16_comb_between_domains" "comb_between_domains"
check_fixture "17_reset_synchronizer" "reset_synchronizer"
check_fixture "18_internal_reset_cdc" "internal_reset_cdc"
check_fixture "19_missing_reset_sync" "missing_reset_sync"
check_fixture "20_fanout_mixed_sync" "fanout_mixed_sync"
check_fixture "21_clock_mux" "clock_mux"
check_fixture "22_two_level_submodule_sync" "two_level_submodule_sync"
check_fixture "23_packed_array_indexed" "packed_array_indexed"
check_fixture "24_genfor_module_sync" "genfor_module_sync"
check_fixture "25_nested_sync_clock_inherit" "nested_sync_clock_inherit"
check_fixture "26_genfor_in_wrapper_clock_inherit" "genfor_in_wrapper_clock_inherit"
check_fixture "27_neg_ac_cdc01_proper_sync" "neg_ac_cdc01_proper_sync"
check_fixture "28_neg_ac_cdc02_clean_path" "neg_ac_cdc02_clean_path"
check_fixture "29_neg_ac_cdc03_distinct_pairs" "neg_ac_cdc03_distinct_pairs"
check_fixture "30_neg_ac_cdc06_synced_reset" "neg_ac_cdc06_synced_reset"
check_fixture "31_parameter_type_genfor_sync" "parameter_type_genfor_sync"
check_fixture "32_neg_ac_cdc04_single_bit" "neg_ac_cdc04_single_bit"
check_fixture "33_always_comb_sync_chain" "always_comb_sync_chain"
check_fixture "34_neg_ac_cdc05_safe_mux_cell" "neg_ac_cdc05_safe_mux_cell"
check_fixture "35_neg_ac_cdc05_sdc_clock_mux" "neg_ac_cdc05_sdc_clock_mux"
check_fixture "36_v2005_reg_port_chain" "v2005_reg_port_chain"
check_fixture "37_concat_lhs_sync_chain" "concat_lhs_sync_chain"
check_fixture "38_neg_cross_inst_missing_2nd_stage" "neg_cross_inst_missing_2nd_stage"
check_fixture "39_macro_gated_sync" "macro_gated_sync"
check_fixture "40_neg_macro_gated_no_sync" "neg_macro_gated_no_sync"
check_fixture "41_param_reset_2sync" "param_reset_2sync"
check_fixture "42_neg_param_reset_no_sync" "neg_param_reset_no_sync"
check_fixture "43_clk_unify_no_sdc" "clk_unify_no_sdc"
check_fixture "44_neg_clk_unify_single_domain" "neg_clk_unify_single_domain"
check_fixture "45_hier_ref_xdom" "hier_ref_xdom"
check_fixture "46_neg_hier_ref_same_domain" "neg_hier_ref_same_domain"
check_fixture "47_gen_array_href_xdom" "gen_array_href_xdom"
check_fixture "48_neg_gen_array_same_domain" "neg_gen_array_same_domain"
check_fixture "49_gen_label_digit_medial" "gen_label_digit_medial"
check_fixture "50_multi_pattern_async_fifo" "multi_pattern_async_fifo"
check_fixture "51_gated_clock_low_sev" "gated_clock_low_sev"
check_fixture "52_neg_gen_label_digit_medial_same_domain" "neg_gen_label_digit_medial_same_domain"
check_fixture "53_net_decl_comb_before_sync" "net_decl_comb_before_sync"
check_fixture "54_net_decl_clock_mux" "net_decl_clock_mux"
check_fixture "55_net_decl_reset_alias" "net_decl_reset_alias"
check_fixture "56_net_decl_output_port_chase" "net_decl_output_port_chase"
check_fixture "57_neg_variable_initializer_before_sync" "neg_variable_initializer_before_sync"
check_fixture "58_gen_block_comb_before_sync" "gen_block_comb_before_sync"
check_fixture "59_struct_field_port_sync" "struct_field_port_sync"
check_fixture "60_neg_concat_before_sync" "neg_concat_before_sync"
check_fixture "61_mcp_synced_enable" "mcp_synced_enable"
check_fixture "62_fast_to_slow_pulse" "fast_to_slow_pulse"
check_fixture "63_neg_fast_to_slow_toggle" "neg_fast_to_slow_toggle"
check_fixture "64_port_expr_comb_before_sync" "port_expr_comb_before_sync"
check_fixture "65_multi_domain_glitch_merge" "multi_domain_glitch_merge"
check_fixture "66_sync_convergence" "sync_convergence"
check_fixture "67_neg_sync_independent" "neg_sync_independent"
check_fixture "68_comb_clock_unnamed" "comb_clock_unnamed"
check_fixture "69_neg_glitch_free_clock_gates" "neg_glitch_free_clock_gates"
check_fixture "70_inferred_divided_clock" "inferred_divided_clock"
check_fixture "71_sdc_missing_create_clock" "sdc_missing_create_clock"

check_reset_decode() {
    local name="$1"
    local top="$2"
    local fixture="$3"
    shift 3
    "$BINARY" cdc --top "$top" "$fixture" --format json -o "$OUTDIR/$name" "$@" >/dev/null
}

check_reset_decode reset_bad rst_glitch tests/fault_injection/spyglass/rdc/ar_glitch01_bad.sv
check_reset_decode reset_ok rst_glitch tests/fault_injection/spyglass/rdc/ar_glitch01_ok.sv
check_reset_decode reset_edges reset_decode_glitch tests/cdc/basic/reset_decode_glitch.sv
check_reset_decode reset_edges_ok reset_decode_glitch tests/cdc/basic/reset_decode_glitch.sv -DREGISTER_RESET_DECODE

python3 - "$OUTDIR" <<'PY'
import json
import sys
from pathlib import Path

top = "reset_decode_glitch"
expected = {
    "reset_bad": {("rst_glitch.rst_int_n", "rst_glitch.q")},
    "reset_ok": set(),
    "reset_edges": {
        (f"{top}.u_cmp.rst_ni", f"{top}.u_cmp.q_o"),
        (f"{top}.clear", f"{top}.reduce_o"),
        (f"{top}.u_scalar.rst_ni", f"{top}.u_scalar.q_o"),
    },
    "reset_edges_ok": set(),
}
for name, endpoints in expected.items():
    report = json.loads((Path(sys.argv[1]) / name / "cdc_report.json").read_text())
    expected_rows = sorted(("Ar_glitch01", "CAUTION", "high", src, dst) for src, dst in endpoints)
    actual_rows = sorted(
        (row["rule"], row["category"], row["severity"], row["source"], row["dest"])
        for row in report["crossings"]
    )
    if actual_rows != expected_rows:
        sys.exit(f"FAIL: {name} expected {expected_rows}, got {actual_rows}")
    print(f"PASS: {name} ({len(actual_rows)} exact Ar_glitch01 rows)")
PY

echo "=== All CDC golden tests passed ==="
