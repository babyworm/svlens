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
    local expected_cautions
    local expected_infos
    local expected_crossings
    expected_violations="$(grep -o '"expected_violations":[[:space:]]*[0-9]\+' "$golden" | grep -o '[0-9]\+')"
    # Optional: goldens that pin the caution count (e.g. Ac_cdc04 pairs).
    expected_cautions="$(grep -o '"expected_cautions":[[:space:]]*[0-9]\+' "$golden" | grep -o '[0-9]\+' || true)"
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

    # Optional "expected_sva_ids": [...] also emits SVA, see below.
    local sva="$out/cdc_assertions.sva"
    local -a sva_args=()
    if grep -q '"expected_sva_ids"' "$golden"; then
        sva_args=(--emit-sva "$sva")
    fi

    set +e
    "$BINARY" cdc --top "$top" "$sv" \
        ${sdc_args[@]+"${sdc_args[@]}"} \
        ${extra_flags[@]+"${extra_flags[@]}"} \
        ${sva_args[@]+"${sva_args[@]}"} \
        --format json -o "$out" >/dev/null 2>&1
    local exit_code=$?
    set -e

    if [ "$exit_code" -ne "$expected_violations" ]; then
        echo "FAIL: ${name} expected exit ${expected_violations}, got ${exit_code}"
        exit 1
    fi

    local actual_violations
    local actual_cautions
    local actual_infos
    local actual_crossings
    actual_violations="$(grep -o '"violations":[[:space:]]*[0-9]\+' "$out/cdc_report.json" | head -1 | grep -o '[0-9]\+')"
    actual_cautions="$(grep -o '"cautions":[[:space:]]*[0-9]\+' "$out/cdc_report.json" | head -1 | grep -o '[0-9]\+')"
    actual_infos="$(grep -o '"info":[[:space:]]*[0-9]\+' "$out/cdc_report.json" | head -1 | grep -o '[0-9]\+')"
    actual_crossings="$(grep -c '"id":' "$out/cdc_report.json" || true)"

    if [ "$actual_violations" -ne "$expected_violations" ]; then
        echo "FAIL: ${name} expected violations ${expected_violations}, got ${actual_violations}"
        exit 1
    fi
    if [ -n "$expected_cautions" ] && [ "$actual_cautions" -ne "$expected_cautions" ]; then
        echo "FAIL: ${name} expected cautions ${expected_cautions}, got ${actual_cautions}"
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

    # Optional "expected_sync_types": [...] lists every crossing's sync_type
    # in report order, so a label change is a deliberate golden update.
    local expected_types
    local actual_types
    expected_types="$(grep -o '"expected_sync_types":[[:space:]]*\[[^]]*\]' "$golden" |
        grep -o '"[a-z_]*"' | tail -n +2 | tr -d '"' | tr '\n' ' ' || true)"
    if [ -n "$expected_types" ]; then
        actual_types="$(grep -o '"sync_type": "[a-z_]*"' "$out/cdc_report.json" |
            sed 's/.*: "//; s/"$//' | tr '\n' ' ' || true)"
        if [ "$actual_types" != "$expected_types" ]; then
            echo "FAIL: ${name} expected sync_type(s) '${expected_types}', got '${actual_types}'"
            exit 1
        fi
    fi

    # Optional "expected_sync_stages": [...] lists sync_stages in report
    # order, for the crossings that carry one (flop chains and the patterns
    # built on them).
    local expected_stages
    local actual_stages
    expected_stages="$(grep -o '"expected_sync_stages":[[:space:]]*\[[^]]*\]' "$golden" |
        sed 's/.*\[//; s/\]//' | tr -d ' ' | tr ',' ' ' || true)"
    if [ -n "$expected_stages" ]; then
        actual_stages="$(grep -o '"sync_stages": [0-9]*' "$out/cdc_report.json" |
            sed 's/.*: //' | tr '\n' ' ' | sed 's/ $//' || true)"
        if [ "$actual_stages" != "$expected_stages" ]; then
            echo "FAIL: ${name} expected sync_stages '${expected_stages}', got '${actual_stages}'"
            exit 1
        fi
    fi

    # Optional "expected_sva_ids": [...] lists every crossing's single
    # sva_assertion_id in report order (the run adds --emit-sva), and
    # "expected_sva_text": [...] lines that must appear in the SVA file.
    # Values hold no double quotes.
    if [ ${#sva_args[@]} -gt 0 ]; then
        local expected_ids
        local actual_ids
        expected_ids="$(grep -o '"expected_sva_ids":[[:space:]]*\[[^]]*\]' "$golden" |
            grep -o '"[^"]*"' | tail -n +2 | tr -d '"' | tr '\n' ' ' || true)"
        actual_ids="$(grep -o '"sva_assertion_id": "[^"]*"' "$out/cdc_report.json" |
            sed 's/.*: "//; s/"$//' | tr '\n' ' ' || true)"
        if [ "$actual_ids" != "$expected_ids" ]; then
            echo "FAIL: ${name} expected sva_assertion_id(s) '${expected_ids}', got '${actual_ids}'"
            exit 1
        fi
        local text
        while IFS= read -r text; do
            [ -z "$text" ] && continue
            if ! grep -qF -- "$text" "$sva"; then
                echo "FAIL: ${name} SVA lacks '${text}'"
                exit 1
            fi
        done < <(grep -o '"expected_sva_text":[[:space:]]*\[[^]]*\]' "$golden" |
            grep -o '"\([^"\\]\|\\.\)*"' | tail -n +2 | sed 's/^"//; s/"$//; s/\\"/"/g; s/\\\\/\\/g' || true)
    fi

    # Optional "expected_rules": [...] lists every crossing's rule in
    # report order ([] pins "no crossing"), so a rule relabel is a
    # deliberate golden update. Hints that ride in the recommendation
    # instead of the rule field (Ac_cdc08) use
    # "expected_recommendation_contains" / "_absent": fixed strings that
    # must / must not appear in the report.
    if grep -q '"expected_rules"' "$golden"; then
        local expected_rules
        local actual_rules
        expected_rules="$(grep -o '"expected_rules":[[:space:]]*\[[^]]*\]' "$golden" |
            grep -o '"[^"]*"' | tail -n +2 | tr -d '"' | tr '\n' ' ' || true)"
        actual_rules="$(grep -o '"rule": "[^"]*"' "$out/cdc_report.json" |
            sed 's/.*: "//; s/"$//' | tr '\n' ' ' || true)"
        if [ "$actual_rules" != "$expected_rules" ]; then
            echo "FAIL: ${name} expected rule(s) '${expected_rules}', got '${actual_rules}'"
            exit 1
        fi
    fi
    local text
    while IFS= read -r text; do
        [ -z "$text" ] && continue
        if ! grep -qF -- "$text" "$out/cdc_report.json"; then
            echo "FAIL: ${name} report lacks '${text}'"
            exit 1
        fi
    done < <(grep -o '"expected_recommendation_contains":[[:space:]]*\[[^]]*\]' "$golden" |
        grep -o '"\([^"\\]\|\\.\)*"' | tail -n +2 | sed 's/^"//; s/"$//; s/\\"/"/g; s/\\\\/\\/g' || true)
    while IFS= read -r text; do
        [ -z "$text" ] && continue
        if grep -qF -- "$text" "$out/cdc_report.json"; then
            echo "FAIL: ${name} report must not contain '${text}'"
            exit 1
        fi
    done < <(grep -o '"expected_recommendation_absent":[[:space:]]*\[[^]]*\]' "$golden" |
        grep -o '"\([^"\\]\|\\.\)*"' | tail -n +2 | sed 's/^"//; s/"$//; s/\\"/"/g; s/\\\\/\\/g' || true)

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
check_fixture "53_neg_unused_module_flops" "unused_module_flops"
check_fixture "54_shift_sync_tail_flop" "shift_sync_tail_flop"
check_fixture "55_neg_deserializer_stage_count" "neg_deserializer_stage_count"
check_fixture "56_neg_enabled_reg_after_sync" "neg_enabled_reg_after_sync"
check_fixture "57_sync_clear_tail_sva" "sync_clear_tail_sva"
check_fixture "58_sync_clear_unstated_sva" "sync_clear_unstated_sva"
check_fixture "59_shared_sync_reset_sva" "shared_sync_reset_sva"
check_fixture "60_neg_last_write_override" "last_write_override"
check_fixture "61_case_loop_sync_chain" "case_loop_sync_chain"
check_fixture "62_case_loop_missing_sync" "case_loop_missing_sync"
check_fixture "63_xor_uart_capture" "xor_uart_capture"
check_fixture "64_xor_boundary_logic" "xor_boundary_logic"
check_fixture "65_xor_comb_unsynced" "xor_comb_unsynced"
check_fixture "66_xor_port_expr_sync" "xor_port_expr_sync"
check_fixture "67_neg_struct_member_override" "struct_member_override"
check_fixture "68_neg_bus_slice_domains" "bus_slice_domains"
check_fixture "69_bus_slice_sync" "bus_slice_sync"
check_fixture "70_xor_comb_netdecl_func" "xor_comb_netdecl_func"
check_fixture "func_body_read" "func_body_read"
check_fixture "neg_func_body_read" "neg_func_body_read"
check_fixture "task_output_read" "task_output_read"
check_fixture "func_logic_sync" "func_logic_sync"
check_fixture "func_index_arg" "func_index_arg"
check_fixture "task_split_outputs" "task_split_outputs"
check_fixture "task_branch_outputs" "task_branch_outputs"
check_fixture "task_inout_read" "task_inout_read"
check_fixture "71_neg_generate_scope_nets" "generate_scope_nets"
check_fixture "72_neg_generate_loop_same_names" "generate_loop_same_names"
check_fixture "73_generate_loop_same_names_xdom" "generate_loop_same_names_xdom"
check_fixture "74_generate_written_var_xdom" "generate_written_var_xdom"
check_fixture "75_generate_self_written_var_xdom" "generate_self_written_var_xdom"
check_fixture "76_unproven_gray_bus_caution" "unproven_gray_bus_caution"
check_fixture "77_deep_hierarchy_missing_sync" "deep_hierarchy_missing_sync"
check_fixture "78_deep_hierarchy_two_ff_sync" "deep_hierarchy_two_ff_sync"
check_fixture "79_comb_output_fanout" "comb_output_fanout"
check_fixture "80_neg_async_assert_reset_sync" "neg_async_assert_reset_sync"
check_fixture "81_ac_cdc07_nonpow2_fifo" "ac_cdc07_nonpow2_fifo"
check_fixture "82_neg_ac_cdc07_pow2_fifo" "neg_ac_cdc07_pow2_fifo"
check_fixture "83_ac_cdc08_fast_to_slow" "ac_cdc08_fast_to_slow"
check_fixture "84_neg_ac_cdc08_slow_to_fast" "neg_ac_cdc08_slow_to_fast"
check_fixture "85_ac_cdc09_clock_as_data" "ac_cdc09_clock_as_data"
check_fixture "86_neg_ac_cdc09_data_sampled" "neg_ac_cdc09_data_sampled"
check_fixture "87_ac_cdc10_data_as_clock" "ac_cdc10_data_as_clock"
check_fixture "88_neg_ac_cdc10_declared_generated" "neg_ac_cdc10_declared_generated"
check_fixture "89_ac_cdc12_quasi_static_cfg" "ac_cdc12_quasi_static_cfg"
check_fixture "90_neg_ac_cdc12_dynamic_data" "neg_ac_cdc12_dynamic_data"
check_fixture "91_declared_gated_clock_copy" "declared_gated_clock_copy"
check_fixture "92_neg_declared_divided_clock" "neg_declared_divided_clock"
check_fixture "93_related_clock_comb_logic" "related_clock_comb_logic"
check_fixture "94_comb_before_sync_rule" "comb_before_sync_rule"
check_fixture "95_multicycle_missing_sync" "multicycle_missing_sync"
check_fixture "96_neg_multicycle_pin_selector" "neg_multicycle_pin_selector"
check_fixture "97_async_fifo_storage_downstream" "async_fifo_storage_downstream"
check_fixture "98_neg_async_fifo_binary_ptr" "neg_async_fifo_binary_ptr"
check_fixture "99_neg_async_fifo_fake_gray_function" "async_fifo_fake_gray_function"
check_fixture "100_async_fifo_depth1" "async_fifo_depth1"
check_fixture "101_neg_ac_cdc03_async_launch_domains" "neg_ac_cdc03_async_launch_domains"
check_fixture "102_ac_cdc03_same_launch_domain" "ac_cdc03_same_launch_domain"
check_fixture "103_register_bank_crossings" "regbank_top"
check_fixture "104_reqack_downstream_control" "reqack_downstream_control"
check_fixture "105_neg_reqack_no_sync" "neg_reqack_no_sync"
check_fixture "106_neg_reqack_third_domain" "neg_reqack_third_domain"
check_fixture "107_lc_multirail_sync" "lc_multirail_sync"
check_fixture "108_neg_lc_direct_capture" "neg_lc_direct_capture"
check_fixture "109_neg_lc_fake_sender" "neg_lc_fake_sender"
check_fixture "110_neg_lc_fake_sync" "neg_lc_fake_sync"
check_fixture "111_neg_otp_hwcfg_direct_capture" "neg_otp_hwcfg_direct_capture"
check_fixture "112_neg_intr_plic_gateway_capture" "neg_intr_plic_gateway_capture"
check_fixture "113_neg_intr_direct_core_capture" "neg_intr_direct_core_capture"
check_fixture "114_divided_clock_structural" "divided_clock_structural"
check_fixture "115_neg_async_sw_reg_direct_capture" "neg_async_sw_reg_direct_capture"
check_fixture "116_neg_fake_clock_div" "neg_fake_clock_div"
check_fixture "117_alert_diff_pair_sync" "alert_diff_pair_sync"
check_fixture "118_neg_alert_fake_sender" "neg_alert_fake_sender"
check_fixture "119_neg_alert_plain_split_capture" "neg_alert_plain_split_capture"
check_fixture "120_neg_alert_one_leg_decode" "neg_alert_one_leg_decode"
check_fixture "121_declared_lc_quasi_static" "neg_lc_direct_capture"
check_fixture "122_declared_otp_hwcfg_quasi_static" "neg_otp_hwcfg_direct_capture"
check_fixture "123_declared_intr_plic_async_input" "neg_intr_plic_gateway_capture"
check_fixture "124_declared_intr_direct_async_input" "neg_intr_direct_core_capture"
check_fixture "125_declared_async_sw_reg_quasi_static" "neg_async_sw_reg_direct_capture"
check_fixture "126_neg_reset_sync_opposite_polarity" "neg_reset_sync_opposite_polarity"
check_fixture "127_neg_reconvergence_beyond_exempt_join" "neg_reconvergence_beyond_exempt_join"
check_fixture "128_neg_gray_shift_count_width" "neg_gray_shift_count_width"
check_fixture "129_neg_gray_default_guard_labels" "neg_gray_default_guard_labels"
check_fixture "130_neg_gray_custom_encoding_reset" "neg_gray_custom_encoding_reset"
check_fixture "131_neg_gray_conversion_signedness_guard" "neg_gray_conversion_signedness_guard"
check_fixture "132_generated_duty_cycle" "generated_duty_cycle"

echo "=== All CDC golden tests passed ==="
