#!/bin/bash
# CLI regressions for the cdc usage review (exit-code contract, strict input
# handling, waivers, SDC parsing, report content). Run from the repo root.
set -euo pipefail

BIN="$1"
if [ ! -x "$BIN" ]; then
    echo "FAIL: missing binary: $BIN" >&2
    exit 1
fi

F=tests/cdc/basic
U=tests/cdc/usage
W="$(mktemp -d "${TMPDIR:-/tmp}/svlens_cdc_usage.XXXXXX")"
trap 'rm -rf "$W"' EXIT

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

# run <name> <expected-exit> <svlens cdc args...>
run() {
    local name="$1" expected="$2"
    shift 2
    set +e
    "$BIN" cdc "$@" >"$W/$name.out" 2>"$W/$name.err"
    local rc=$?
    set -e
    if [ "$rc" -ne "$expected" ]; then
        echo "--- stdout" >&2; cat "$W/$name.out" >&2
        echo "--- stderr" >&2; cat "$W/$name.err" >&2
        fail "$name: expected exit $expected, got $rc"
    fi
}
has() { grep -Fq -- "$3" "$W/$1.$2" || { cat "$W/$1.$2" >&2; fail "$1: $2 lacks '$3'"; }; }
lacks() { if grep -Fq -- "$3" "$W/$1.$2"; then cat "$W/$1.$2" >&2; fail "$1: $2 must not contain '$3'"; fi; }
file_has() { grep -Fq -- "$2" "$1" || { cat "$1" >&2; fail "$1 lacks '$2'"; }; }
file_lacks() { if grep -Fq -- "$2" "$1"; then cat "$1" >&2; fail "$1 must not contain '$2'"; fi; }
one_error_line() {
    local lines
    lines="$(wc -l <"$W/$1.err")"
    [ "$lines" -eq 1 ] || { cat "$W/$1.err" >&2; fail "$1: expected one stderr line, got $lines"; }
    has "$1" err "svlens cdc: error: "
    lacks "$1" err "sv-cdccheck"
}

MS=(--top missing_sync "$F/02_missing_sync.sv")
TWO=(--top two_ff_sync "$F/03_two_ff_sync.sv")

# Each data-hold option and its old spelling identify one setting.
run hold_limits 0 "${TWO[@]}" -o "$W/limits" --format json --data-hold-depth=1 --data-hold-bdd-nodes 2147483647 \
    --data-hold-vcd "$W/waves"
has hold_limits out "Data-hold waveforms: $W/waves/hold-index.md"
run hold_bounds 0 "${TWO[@]}" -o "$W/bounds" --format json --hold-depth 2147483647 --hold-bdd-nodes=1
run periodic 0 "${TWO[@]}" --data-hold-periodic --hold-depth 8 --data-hold-bdd-nodes=512 -o "$W/periodic" --format json
file_has "$W/periodic/cdc_report.json" "two_ff_sync"
run periodic_value 255 "${TWO[@]}" --data-hold-periodic=false -o "$W/invalid"
has periodic_value err "--data-hold-periodic does not take a value"
run hold_help 0 --help
has hold_help out "--data-hold-periodic"
has hold_help out "noncoincident, continuously running clocks"
has hold_help out "diagnostic only"
for suffix in depth bdd-nodes extra-steps max-steps focus vcd; do
    has hold_help out "--data-hold-$suffix"
    run hold_alias_dup 255 "${TWO[@]}" --hold-"$suffix" 1 --data-hold-"$suffix"=2
    has hold_alias_dup err "--data-hold-$suffix given more than once"
    run hold_alias_dup 255 "${TWO[@]}" --data-hold-"$suffix" 1 --hold-"$suffix"=2
    has hold_alias_dup err "--hold-$suffix given more than once"
done
run focus_without_steps 255 "${TWO[@]}" --data-hold-focus two_ff_sync.q -o "$W/invalid"
has focus_without_steps err "--data-hold-focus requires --data-hold-extra-steps"
run focus_miss 0 "${TWO[@]}" --data-hold-focus=two_ff_sync.typo --data-hold-extra-steps 10 -o "$W/focus"
has focus_miss err "--data-hold-focus 'two_ff_sync.typo'"
has focus_miss err "exact destination FF path"
for flag in --data-hold-depth --data-hold-bdd-nodes --data-hold-extra-steps --hold-depth --hold-bdd-nodes \
    --data-hold-max-steps --hold-max-steps; do
    run hold_missing 255 "${TWO[@]}" -o "$W/o" "$flag"
    has hold_missing err "$flag requires a value"
    run hold_dup 255 "${TWO[@]}" -o "$W/o" "$flag" 1 "$flag=2"
    has hold_dup err "$flag given more than once"
    for bad in 0 -2 12ms; do
        run hold_bad 255 "${TWO[@]}" -o "$W/o" "$flag" "$bad"
        has hold_bad err "$flag requires an integer >= 1, got '$bad'"
    done
    run hold_overflow 255 "${TWO[@]}" -o "$W/o" "$flag" 2147483648
    has hold_overflow err "$flag '2147483648' is out of range"
done
"$BIN" all "${TWO[@]}" -o "$W/limits_all" -q --cdc-format json --conn-format json \
    --cdc-hold-depth 8192 --cdc-hold-bdd-nodes=2097152 --cdc-hold-extra-steps 500000000 --cdc-hold-max-steps 40000000
file_has "$W/limits_all/cdc/cdc_report.json" "two_ff_sync"
"$BIN" all "${TWO[@]}" -o "$W/data_limits_all" -q --cdc-format json --conn-format json \
    --cdc-data-hold-depth 8192 --cdc-data-hold-bdd-nodes=2097152 --cdc-data-hold-extra-steps 500000000 \
    --cdc-data-hold-vcd "$W/data_waves" --cdc-data-hold-periodic --cdc-data-hold-max-steps=2147483647 \
    --cdc-data-hold-focus=two_ff_sync.q
file_has "$W/data_limits_all/cdc/cdc_report.json" "two_ff_sync"
[ -d "$W/data_waves" ] || fail "missing data-hold waveform directory"

# A malformed transfer must stop the run, never silently skip the check.
has hold_help out "--data-delivery"
run delivery_missing 255 "${TWO[@]}" --data-delivery
has delivery_missing err "--data-delivery requires a value"
run delivery_empty 255 "${TWO[@]}" --data-delivery=
has delivery_empty err "--data-delivery requires a non-empty value"
run delivery_duplicate 255 "${TWO[@]}" --data-delivery one --data-delivery=two
has delivery_duplicate err "--data-delivery given more than once"
run delivery_absent 255 "${TWO[@]}" --data-delivery "$W/missing.yaml"
has delivery_absent err "$W/missing.yaml"
bad_delivery() {
    printf '%s\n' "$2" >"$W/delivery.yaml"
    run delivery_bad 255 "${TWO[@]}" --data-delivery="$W/delivery.yaml" -o "$W/invalid"
    one_error_line delivery_bad
    has delivery_bad err "--data-delivery"
    has delivery_bad err "$1"
}
fields="source_clock: clk_a, dest_clock: clk_b, reset: rst_n, reset_active: 0, clock_model: free"
transfer="name: tx, accept: a, sent: d, take: b, received: q, $fields"
bad_delivery "invalid YAML" "transfers: ["
bad_delivery "single YAML document" $'transfers: []\n---\ntransfers: []'
bad_delivery "non-empty" "transfers: []"
bad_delivery "top-level" "{transfers: [{$transfer}], extra: 1}"
bad_delivery "top-level" $'transfers: []\ntransfers: []'
bad_delivery "missing" "transfers: [{name: tx, $fields}]"
bad_delivery "unknown" "transfers: [{$transfer, valid: a}]"
bad_delivery "duplicate key" "transfers: [{$transfer, take: c}]"
bad_delivery "duplicate name" "transfers: [{$transfer}, {$transfer}]"
bad_delivery "name" "transfers: [{${transfer/name: tx/name: null}}]"
bad_delivery "name" "transfers: [{${transfer/name: tx/name: !!null null}}]"
bad_delivery "sent" "transfers: [{${transfer/sent: d/sent: [d]}}]"
bad_delivery "reset_active" "transfers: [{${transfer/active: 0/active: 2}}]"
bad_delivery "progress" "transfers: [{$transfer, progress_allow: go}]"
bad_delivery "progress" "transfers: [{$transfer, progress_dest_edges: 6, progress_source_edges: 4}]"
for value in 0 -1 1.5 3ns 4294967296; do
    bad_delivery "progress_source_edges" "transfers: [{$transfer, progress_allow: go, progress_source_edges: $value, progress_dest_edges: 6}]"
done
bad_delivery "duplicate key" "transfers: [{$transfer, progress_allow: go, progress_allow: en}]"
bad_delivery "return_ready" "transfers: [{$transfer, return_ready: null}]"
bad_delivery "return_ready" "transfers: [{$transfer, return_ready: [ready]}]"
bad_delivery "duplicate key" "transfers: [{$transfer, return_ready: ready, return_ready: other}]"
bad_delivery "return_ready" "transfers: [{$transfer, source_offer: offer}]"
bad_delivery "source_offer" "transfers: [{$transfer, return_ready: ready, source_offer: null}]"
bad_delivery "source_offer" "transfers: [{$transfer, return_ready: ready, source_offer: [offer]}]"
bad_delivery "duplicate key" "transfers: [{$transfer, return_ready: ready, source_offer: a, source_offer: b}]"
bad_delivery "clock_model" "transfers: [{${transfer/free/auto}}]"
rc=0
"$BIN" all "${TWO[@]}" -o "$W/delivery_all" --cdc-data-delivery "$W/delivery.yaml" \
    >"$W/delivery_all.out" 2>"$W/delivery_all.err" || rc=$?
[ "$rc" -eq 255 ] || fail "all: expected a delivery configuration error"
has delivery_all err "--cdc-data-delivery"
has delivery_all err "clock_model"

# --- root-11 / cdc-17: missing values and typos name the command and option
run missing_format 255 "${MS[@]}" -o "$W/o" --format
one_error_line missing_format
has missing_format err "--format requires a value"
run missing_stages 255 "${MS[@]}" -o "$W/o" --sync-stages
has missing_stages err "--sync-stages requires a value"
run missing_sdc_value 255 "${MS[@]}" --sdc -o "$W/o"
has missing_sdc_value err "--sdc requires a value"
run typo 255 "${MS[@]}" -o "$W/o" --chek-protocol
one_error_line typo
# Worded the same in every mode (conn, metrics and all too).
has typo err "svlens cdc: error: unknown option '--chek-protocol' (see 'svlens help cdc')"
run bad_format 255 "${MS[@]}" -o "$W/o" --format xml
one_error_line bad_format
has bad_format err "invalid --format 'xml'"
run no_top 255 "$F/02_missing_sync.sv" -o "$W/o"
one_error_line no_top
run no_source 255 --top missing_sync "$W/does_not_exist.sv" -o "$W/o"
one_error_line no_source
has no_source err "svlens cdc: error: '$W/does_not_exist.sv': No such file or directory"
# slang's own warnings are printed once, with the svlens prefix.
run nodir_warning 0 "${TWO[@]}" -o "$W/nodir" -I "$W/no_such_dir" -q
has nodir_warning err "svlens cdc: warning: include directory '$W/no_such_dir'"
[ "$(grep -c "include directory" "$W/nodir_warning.err")" -eq 1 ] || { cat "$W/nodir_warning.err" >&2; fail "nodir_warning: warning printed more than once"; }
run no_args 255
one_error_line no_args
has no_args err "svlens cdc: error: no input given (see 'svlens help cdc')"

# --- cdc-09: --sync-stages is validated and a short chain is a VIOLATION
run stages_abc 255 "${TWO[@]}" -o "$W/o" --sync-stages abc
has stages_abc err "--sync-stages requires an integer >= 2, got 'abc'"
run stages_3x 255 "${TWO[@]}" -o "$W/o" --sync-stages 3x
run stages_1 255 "${TWO[@]}" -o "$W/o" --sync-stages 1
has stages_1 err "--sync-stages requires an integer >= 2, got '1'"
run stages_2 0 "${TWO[@]}" -o "$W/s2" --format json --sync-stages 2
run stages_3 1 "${TWO[@]}" -o "$W/s3" --format json --sync-stages 3
file_has "$W/s3/cdc_report.json" '"violations": 1'
file_has "$W/s3/cdc_report.json" "--sync-stages 3"
file_has "$W/s3/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
# The stage count is the real chain length, not "2 or 3": a 4-FF chain meets
# --sync-stages 4, and a shift-register sync counts its register width.
SC="$U/sync_stage_count.sv"
run four_ff_4 0 --top stage_count_four_ff "$SC" -o "$W/c4" --format json --sync-stages 4
file_has "$W/c4/cdc_report.json" '"sync_stages": 4'
run four_ff_5 1 --top stage_count_four_ff "$SC" -o "$W/c5" --format json --sync-stages 5 -q
has four_ff_5 out "VIOLATION-1 [Ac_cdc01] stage_count_four_ff.a_q"
file_has "$W/c5/cdc_report.json" "Synchronizer has 4 stages but 5 are required"
run shift4_3 0 --top stage_count_shift4 "$SC" -o "$W/sh43" --format json --sync-stages 3
run shift4_4 0 --top stage_count_shift4 "$SC" -o "$W/sh44" --format json --sync-stages 4
file_has "$W/sh44/cdc_report.json" '"sync_stages": 4'
run shift3_3 0 --top stage_count_shift3 "$SC" -o "$W/sh33" --format json --sync-stages 3
run shift3_4 1 --top stage_count_shift3 "$SC" -o "$W/sh34" --format json --sync-stages 4
file_has "$W/sh34/cdc_report.json" "Synchronizer has 3 stages but 4 are required"
# The same stages written by a loop, fed through an assign, or written in a generate block.
for top in stage_count_loop3 stage_count_loop_input3 stage_count_loop_array stage_count_foreach3 \
    stage_count_generate3 stage_count_scope3 stage_count_asserted3; do
    run "$top" 0 --top "$top" "$SC" -o "$W/$top" --format json --sync-stages 3 --strict -q
    file_has "$W/$top/cdc_report.json" '"sync_type": "three_ff", "sync_stages": 3'
done
for form in 0 1 5 8; do
    run "lanes$form" 0 --top stage_count_lanes3 -G FORM=$form "$SC" -o "$W/ln$form" --format json --sync-stages 3 -q
    file_has "$W/ln$form/cdc_report.json" '"sync_type": "three_ff", "sync_stages": 3'
done
# A constant condition leaves one source and no logic.
for form in 0 1 2; do
    run "select$form" 0 --top stage_count_constant_select -G FORM=$form "$SC" -o "$W/cs$form" --format json --strict -q
    file_has "$W/cs$form/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
done
for form in 0 1; do
    run "enable$form" 0 --top stage_count_enable -G FORM=$form "$SC" -o "$W/en$form" --format json --strict -q
    file_has "$W/en$form/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
done
# The defect is the enable of the other clock, not the data.
run enable2 1 --top stage_count_enable -G FORM=2 "$SC" -o "$W/en2" --format json -q
has enable2 out "[Ac_cdc01] stage_count_enable.b_q (clk_a) -> stage_count_enable.g_foreign.s (clk_b)"
file_has "$W/en2/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
for form in 4 5; do
    run "enable$form" 1 --top stage_count_enable -G FORM=$form "$SC" -o "$W/en$form" --format json -q
done
run enable3 0 --top stage_count_enable -G FORM=3 "$SC" -o "$W/en3" --format json --sync-stages 3 --strict -q
run wire3 0 --top stage_count_wire3 "$SC" -o "$W/w3" --format json --sync-stages 3 --strict -q
run loop_edge_2 0 --top stage_count_loop_edge "$SC" -o "$W/le2" --format json --strict -q
file_has "$W/le2/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
run loop_edge_3 1 --top stage_count_loop_edge "$SC" -o "$W/le3" --format json --sync-stages 3 -q
run loop_inverse 0 --top stage_count_loop_inverse "$SC" -o "$W/li" --format json --sync-stages 3 -q
file_has "$W/li/cdc_report.json" '"rule": "Ac_cdc02"'
for top in stage_count_loop_feedback stage_count_loop_cleared stage_count_loop_tap \
    stage_count_scope_first stage_count_loop_probe stage_count_modport_first stage_count_shift_probe \
    stage_count_package; do
    run "$top" 1 --top "$top" "$SC" -o "$W/$top" --format json -q
    has "$top" out "VIOLATION"
done
run loop_primitive 1 --top stage_count_loop_cleared -G PRIMITIVE=1 "$SC" -o "$W/lp" --format json -q
has loop_primitive out "VIOLATION"
for form in 6 7; do
    run "lanes$form" 1 --top stage_count_lanes3 -G FORM=$form "$SC" -o "$W/ln$form" --format json -q
    has "lanes$form" out "VIOLATION"
done
run lanes2 2 --top stage_count_lanes3 -G FORM=2 "$SC" -o "$W/ln2" --format json -q
has lanes2 out "VIOLATION"
run lanes3 0 --top stage_count_lanes3 -G FORM=3 "$SC" -o "$W/ln3" --format json -q
file_has "$W/ln3/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
run lanes4 2 --top stage_count_lanes3 -G FORM=4 "$SC" -o "$W/ln4" --format json --sync-stages 4 -q
for form in 0 1 2 3 4 5 6 7 8; do
    run "loop_form$form" 1 --top stage_count_loop_form -G FORM=$form "$SC" -o "$W/lf$form" --format json -q
    has "loop_form$form" out "VIOLATION"
done
# Gray-code / async-FIFO pointer chains are held to the same requirement, and a
# handshake VIOLATION still says why (the shortfall) next to what was found.
SR="$U/sync_recognition.sv"
run gray_s2 0 --top gray_ptr_bitwise "$SR" -o "$W/gp2" --format json --strict
file_has "$W/gp2/cdc_report.json" '"sync_type": "async_fifo", "sync_stages": 2'
file_has "$W/gp2/cdc_report.json" "Async FIFO gray-coded pointer synchronizer detected."
run gray_s3 4 --top gray_ptr_bitwise "$SR" -o "$W/gp3" --format json --sync-stages 3 -q
file_has "$W/gp3/cdc_report.json" "Synchronizer has 2 stages but 3 are required"
# A plain bus named like a pointer (fixture 24) is not gray-coded: Ac_cdc04
# without --sync-stages, and it keeps that rule and its two_ff label with it.
run bus24_s3 4 --top genfor_module_sync "$F/24_genfor_module_sync.sv" -o "$W/g24" --format json --sync-stages 3 -q
has bus24_s3 out "VIOLATION-4 [Ac_cdc04] genfor_module_sync."
file_has "$W/g24/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
file_has "$W/g24/cdc_report.json" "Verify coherent bus transfer."
file_lacks "$W/g24/cdc_report.json" "gray-coded"
# So is a binary counter synchronized bit by bit: 8 Ac_cdc04 CAUTIONs fail
# --strict, as the same counter synchronized as a vector does.
run cnt_bits 8 --top cnt_bitwise "$SR" -o "$W/cnt" --format json --strict -q
has cnt_bits out "[Ac_cdc04] cnt_bitwise.wr_count"
file_lacks "$W/cnt/cdc_report.json" "Gray code synchronizer detected."
file_lacks "$W/cnt/cdc_report.json" "johnson_counter"
# A gray conversion is a gray code only of a counter stepping by one in the
# same domain: of a data register, a step-2 counter or an input port it is a
# plain wide bus.
for top in gray_of_data gray_step2 gray_of_port; do
    run "$top" 4 --top "$top" "$SR" -o "$W/$top" --format json --strict -q
    has "$top" out "[Ac_cdc04] $top.g"
    file_lacks "$W/$top/cdc_report.json" "gray_code"
done
run gray_of_counter 0 --top gray_of_counter "$SR" -o "$W/gray_cnt" --format json --strict -q
file_has "$W/gray_cnt/cdc_report.json" '"sync_type": "gray_code"'
# The gray register must update in step with its counter (same branches):
# sampling a free-running counter now and then skips counts.
run gray_sampled 4 --top gray_sampled "$SR" -o "$W/gray_smp" --format json --strict -q
has gray_sampled out "[Ac_cdc04] gray_sampled.g"
run gray_sampled_vec 1 --top gray_sampled_vec "$SR" -o "$W/gray_smpv" --format json --strict -q
has gray_sampled_vec out "[Ac_cdc04] gray_sampled_vec.g"
run gray_same_enable 0 --top gray_same_enable "$SR" -o "$W/gray_en" --format json --strict -q
file_has "$W/gray_en/cdc_report.json" '"sync_type": "gray_code"'
# A gray code of a next-value net counts only when the counter loads that net.
run gray_other_step 4 --top gray_other_step "$SR" -o "$W/gray_step" --format json --strict -q
has gray_other_step out "[Ac_cdc04] gray_other_step.g"
# ... and only when it resets to the gray code of the counter's reset value.
run gray_reset_mismatch 4 --top gray_reset_mismatch "$SR" -o "$W/gray_rst" --format json --strict -q
has gray_reset_mismatch out "[Ac_cdc04] gray_reset_mismatch.g"
# Data captured under an enable synchronized from its own domain is a
# mux_sync INFO (if, ternary, bundled req/ack).
for top in en_capture_if en_capture_ternary en_capture_reqack; do
    run "$top" 0 --top "$top" "$SR" -o "$W/$top" --format json --strict -q
    file_has "$W/$top/cdc_report.json" '"sync_type": "mux_sync"'
    file_has "$W/$top/cdc_report.json" "MUX synchronizer detected: data captured under synchronized enable $top."
done
# The SVA file calls a mux_sync capture verified only if the data is proven to hold.
run en_capture_sva 0 --top en_capture_if "$SR" -o "$W/en_sva" --format json --emit-sva "$W/en_sva.sva" -q
file_has "$W/en_sva.sva" "// Data-hold : proven. "
file_has "$W/en_sva.sva" "Verified mux_sync"
HR="$F/../hold/payload_hold.sv"
run en_free_sva 1 --top run_ack_output "$HR" -o "$W/en_free" --format json --strict --emit-sva "$W/en_free.sva" -q
has en_free_sva out "CAUTION-1 [Ac_cdc15] run_ack_output.data_a"
file_has "$W/en_free.sva" "// Data-hold : violated. "
file_lacks "$W/en_free.sva" "Verified mux_sync"
# A declaration accepts the capture, but does not verify it.
cat > "$W/hold.yaml" <<'YAML'
declarations:
  - {id: hold, kind: protocol-assumed, signal: "*.data_a", reason: "The sender waits for the answer in software"}
YAML
run en_free_declared 0 --top run_ack_output "$HR" -o "$W/en_dec" --format json --strict --declare "$W/hold.yaml" --emit-sva "$W/en_dec.sva" -q
file_has "$W/en_dec/cdc_report.json" '"status": "violated"'
file_has "$W/en_dec.sva" "Recognized mux_sync pattern, accepted on the declaration above; not verified"
file_lacks "$W/en_dec.sva" "Verified mux_sync"
# With --sync-stages 3 the 2-stage enable chain is short, and its 2nd stage
# no longer qualifies the data either.
run en_capture_s3 2 --top en_capture_if "$SR" -o "$W/en_s3" --format json --sync-stages 3 -q
has en_capture_s3 out "en_capture_if.v_a"
has en_capture_s3 out "VIOLATION-2 [Ac_cdc01] en_capture_if.data_a"
file_has "$W/en_s3/cdc_report.json" "Synchronizer has 2 stages but 3 are required"
file_lacks "$W/en_s3/cdc_report.json" "mux_sync"
# An unsynchronized enable, or one synchronized from a third domain, does not
# qualify the data.
run en_unsynced 2 --top en_capture_unsynced "$SR" -o "$W/en_un" --format json -q
has en_unsynced out "VIOLATION-1 [Ac_cdc01] en_capture_unsynced.data_a"
has en_unsynced out "VIOLATION-2 [Ac_cdc01] en_capture_unsynced.v_a"
run en_other 1 --top en_capture_other_domain "$SR" -o "$W/en_oth" --format json -q
has en_other out "VIOLATION-1 [Ac_cdc01] en_capture_other_domain.data_a"
file_lacks "$W/en_oth/cdc_report.json" "mux_sync"
# A synchronized clear is not a load enable.
run en_clear 1 --top en_capture_clear "$SR" -o "$W/en_clr" --format json -q
has en_clear out "[Ac_cdc01] en_capture_clear.data_a"
file_lacks "$W/en_clr/cdc_report.json" "mux_sync"
# The synchronized enable must gate every load, and every other term of the
# load condition must be a settled destination-domain flop: OR-ed terms, an
# active-low use, a select whose arms both load the data, a third-domain
# term through a net, a generate-scope net that shadows the synchronized
# name, and a term that is the first stage of a synchronizer stay VIOLATIONs.
run en_net_third_domain 2 --top en_net_third_domain "$SR" -o "$W/third" --format json -q
has en_net_third_domain out "VIOLATION-1 [Ac_cdc01] en_net_third_domain.data_a"
has en_net_third_domain out "VIOLATION-2 [Ac_cdc01] en_net_third_domain.en_c"
file_lacks "$W/third/cdc_report.json" "mux_sync"
run en_shadowed 2 --top en_shadowed "$SR" -o "$W/shadow" --format json -q
has en_shadowed out "VIOLATION-1 [Ac_cdc01] en_shadowed.data_a"
has en_shadowed out "VIOLATION-2 [Ac_cdc01] en_shadowed.v_a"
file_lacks "$W/shadow/cdc_report.json" "mux_sync"
for top in en_or_port en_or_tick en_active_low en_select_both; do
    run "$top" 1 --top "$top" "$SR" -o "$W/$top" --format json -q
    has "$top" out "VIOLATION-1 [Ac_cdc01] $top.data_a"
    file_lacks "$W/$top/cdc_report.json" "mux_sync"
done
# Using a first stage as (part of) the capture enable is also an Ac_cdc05
# first-stage fanout VIOLATION, on top of the unsynchronized data crossing.
for top in en_and_first_stage en_and_own_first_stage en_and_third_first_stage; do
    run "$top" 2 --top "$top" "$SR" -o "$W/$top" --format json -q
    has "$top" out "[Ac_cdc01] $top.data_a"
    has "$top" out "[Ac_cdc05]"
    file_lacks "$W/$top/cdc_report.json" "mux_sync"
done
# An edge-detected enable, and a generate block reading the module's
# synchronized enable, still qualify.
for top in en_pulse en_in_generate; do
    run "$top" 0 --top "$top" "$SR" -o "$W/$top" --format json --strict -q
    file_has "$W/$top/cdc_report.json" '"sync_type": "mux_sync"'
done
# The enable must sit at least --sync-stages deep in its chain.
run en_mid_s2 0 --top en_mid_stage "$SR" -o "$W/mid2" --format json -q
file_has "$W/mid2/cdc_report.json" '"sync_type": "mux_sync"'
run en_mid_s3 2 --top en_mid_stage "$SR" -o "$W/mid3" --format json --sync-stages 3 -q
# v_s2 also drives dout, so the chain stops before v_s3.
has en_mid_s3 out "VIOLATION-1 [Ac_cdc01] en_mid_stage.v_a"
has en_mid_s3 out "VIOLATION-2 [Ac_cdc01] en_mid_stage.data_a"
run handshake_s3 2 --top handshake_req_ack "$F/07_handshake_req_ack.sv" -o "$W/h07" --format json --sync-stages 3
file_has "$W/h07/cdc_report.json" '"sync_type": "handshake", "sync_stages": 2'
file_has "$W/h07/cdc_report.json" "are required (--sync-stages 3); add stages or relax the requirement. Handshake synchronizer detected."
run handshake_s2 0 --top handshake_req_ack "$F/07_handshake_req_ack.sv" -o "$W/h07b" --format json
# A crossing already flagged Ac_cdc02 (comb before sync), Ac_cdc03
# (reconvergence) or Ac_cdc04 (wide bus) keeps that rule when a stage
# shortfall makes it a VIOLATION; the shortfall leads its recommendation.
for spec in "05_comb_before_sync 1 Ac_cdc02" "15_bus_cdc_no_gray 1 Ac_cdc04" \
            "16_comb_between_domains 2 Ac_cdc02" "39_macro_gated_sync 1 Ac_cdc04"; do
    read -r fixture code rule <<<"$spec"
    extra=()
    [ "$fixture" = 39_macro_gated_sync ] && extra=(-I "$F/inc" -D SYNC_BACKEND_2FF)
    run "keep_$fixture" "$code" --top "${fixture#*_}" "$F/$fixture.sv" ${extra[@]+"${extra[@]}"} \
        -o "$W/k_$fixture" --format json --sync-stages 3 -q
    has "keep_$fixture" out "VIOLATION-1 [$rule]"
    file_has "$W/k_$fixture/cdc_report.json" \
        "\"rule\": \"$rule\", \"recommendation\": \"[Ac_cdc01] Synchronizer has 2 stages but 3 are required"
    file_lacks "$W/k_$fixture/cdc_report.json" "\"rule\": \"Ac_cdc01\", \"recommendation\": \"[Ac_cdc01] Synchronizer"
done
# sync_type follows the counted stages: n_ff for 4+, three_ff for exactly 3,
# and a 4-stage chain gets a 4-stage SVA assertion.
run nff_label 0 --top stage_count_four_ff "$SC" -o "$W/nff" --format json --emit-sva "$W/nff/four.sva"
file_has "$W/nff/cdc_report.json" '"sync_type": "n_ff", "sync_stages": 4'
file_has "$W/nff/four.sva" "cdc_INFO_1_4ff: assert property"
file_lacks "$W/nff/four.sva" "_3ff"
run shift4_label 0 --top stage_count_shift4 "$SC" -o "$W/sh4l" --format json
file_has "$W/sh4l/cdc_report.json" '"sync_type": "n_ff", "sync_stages": 4'
run shift3_label 0 --top stage_count_shift3 "$SC" -o "$W/sh3l" --format json
file_has "$W/sh3l/cdc_report.json" '"sync_type": "three_ff", "sync_stages": 3'
# An enabled register after the chain is not a stage: the chain is the three
# plain flops before it, and the assertion covers all three.
run nff_enabled_tail 0 --top stage_count_enabled_tail "$U/sync_enabled_tail.sv" -o "$W/net" --format json \
    --emit-sva "$W/net/a.sva"
file_has "$W/net/cdc_report.json" '"sync_type": "three_ff", "sync_stages": 3'
file_has "$W/net/cdc_report.json" '"sva_assertion_id": "cdc_INFO_1_3ff"'
file_has "$W/net/a.sva" "cdc_INFO_1_3ff: assert property"
file_has "$W/net/a.sva" "stage_count_enabled_tail.p1 == \$past(stage_count_enabled_tail.s2))"
file_lacks "$W/net/a.sva" "no safe generic assertion"
# An array has no assertion that compares it with a flop: the file still compiles with the design.
run array_sva 0 --top stage_count_loop_array "$SC" -o "$W/arr" --format json --emit-sva "$W/arr/a.sva" -q
run array_sva_read 0 --top stage_count_loop_array "$SC" "$W/arr/a.sva" -o "$W/arr2" -q
# The Ac_cdc12 hint for a quasi-static source repeats the stage count and the
# assertion; with --sync-stages 5 only the crossing itself is a VIOLATION.
QS="$U/sync_quasi_static.sv"
run quasi_static_stages 0 --top stage_count_quasi_static "$QS" -o "$W/qs" --format json --emit-sva "$W/qs/a.sva"
file_has "$W/qs/cdc_report.json" '"rule": "Ac_cdc12"'
[ "$(grep -c '"sync_type": "n_ff", "sync_stages": 4' "$W/qs/cdc_report.json")" -eq 2 ] ||
    { cat "$W/qs/cdc_report.json" >&2; fail "quasi_static_stages: both records need n_ff with 4 stages"; }
file_has "$W/qs/a.sva" "cdc_INFO_2_4ff: assert property"
run quasi_static_s5 1 --top stage_count_quasi_static "$QS" -o "$W/qs5" --format json --sync-stages 5 -q
# Fixture 50's 2-FF pointer sync feeds 1-bit observer flops; they are not
# stages, so the chain is two_ff and --sync-stages 3 holds it to that.
run fifo50_s3 1 --top multi_pattern_async_fifo "$F/50_multi_pattern_async_fifo.sv" -o "$W/f50" --format json \
    --sync-stages 3 -q
file_has "$W/f50/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
file_has "$W/f50/cdc_report.json" "Synchronizer has 2 stages but 3 are required"

# --- inp-06: -v is slang's library-file option, not --verbose
run vlib 0 --top usage_lib_user "$U/lib_user.sv" -v "$U/lib_cell.sv" -o "$W/vlib" --format json
lacks vlib out "Safe glitch-free mux cells"
run verbose 0 --top usage_lib_user "$U/lib_user.sv" -v "$U/lib_cell.sv" -o "$W/vlib" --format json --verbose
has verbose out "Safe glitch-free mux cells"

# --- cdc-04: explicit input files must exist and parse; nothing is written
run missing_sdc 255 "${MS[@]}" -o "$W/m1" --sdc "$W/nope.sdc"
one_error_line missing_sdc
has missing_sdc err "--sdc '$W/nope.sdc': cannot open file"
[ ! -e "$W/m1/cdc_report.json" ] || fail "missing_sdc wrote a report"
run missing_yaml 255 "${MS[@]}" -o "$W/m2" --clock-yaml "$W/nope.yaml"
has missing_yaml err "--clock-yaml '$W/nope.yaml': cannot open file"
run missing_waiver 255 "${MS[@]}" -o "$W/m3" --waiver "$W/nope.yaml"
has missing_waiver err "--waiver '$W/nope.yaml': cannot open file"
run missing_config 255 "${MS[@]}" -o "$W/m4" --cdc-config "$W/nope.yaml"
has missing_config err "--cdc-config '$W/nope.yaml': cannot open file"

mkdir -p "$W/a_dir"
for opt in --sdc --clock-yaml --waiver --cdc-config; do
    run "dir_${opt#--}" 255 "${MS[@]}" -o "$W/dd" "$opt" "$W/a_dir"
    one_error_line "dir_${opt#--}"
    has "dir_${opt#--}" err "$opt '$W/a_dir': cannot open file: Is a directory"
done
[ ! -e "$W/dd/cdc_report.json" ] || fail "directory input wrote a report"
: >"$W/empty_clock.yaml"
run empty_clock_yaml 255 "${MS[@]}" -o "$W/ec" --clock-yaml "$W/empty_clock.yaml"
one_error_line empty_clock_yaml
has empty_clock_yaml err "defines no clock_sources or domain_groups"
printf '# nothing yet\n' >"$W/comment_clock.yaml"
run comment_clock_yaml 255 "${MS[@]}" -o "$W/ec" --clock-yaml "$W/comment_clock.yaml"
has comment_clock_yaml err "defines no clock_sources or domain_groups"
# An empty or comment-only --waiver is an error, like --clock-yaml; an empty
# --sdc or --cdc-config only warns (the run uses inferred clocks / built-in
# cells). None of them loads silently.
: >"$W/empty.in"
printf '\xef\xbb\xbf# to do\n\n   \n' >"$W/comment.in"
for empty in /dev/null "$W/empty.in" "$W/comment.in"; do
    run empty_waiver 255 "${TWO[@]}" -o "$W/ew" --waiver "$empty"
    one_error_line empty_waiver
    has empty_waiver err "--waiver '$empty': the file is empty or holds only comments (an empty YAML document); expected a top-level 'waivers:' list"
    [ ! -e "$W/ew/cdc_report.md" ] || fail "empty --waiver wrote a report"
    run empty_sdc 0 "${TWO[@]}" -o "$W/es" --sdc "$empty" -q
    has empty_sdc err "svlens cdc: warning: --sdc '$empty': the file is empty or holds only comments (no SDC command); no SDC constraints are applied"
    run empty_config 0 "${TWO[@]}" -o "$W/ecf" --cdc-config "$empty" -q
    has empty_config err "svlens cdc: warning: --cdc-config '$empty': the file is empty or holds only comments (an empty YAML document)"
done
# An empty YAML document ('---', '...', '~', 'null') is no different: an
# error for --waiver (as for conn's --waiver and --clock-yaml), a warning for
# --cdc-config.
for doc in '---' '...' '~' 'null' '--- # later'; do
    printf '%s\n' "$doc" >"$W/null_doc.yaml"
    run null_doc_waiver 255 "${MS[@]}" -o "$W/nd" --waiver "$W/null_doc.yaml"
    one_error_line null_doc_waiver
    has null_doc_waiver err "(an empty YAML document); expected a top-level 'waivers:' list"
    run null_doc_config 1 "${MS[@]}" -o "$W/ndc" --cdc-config "$W/null_doc.yaml" -q
    has null_doc_config err "svlens cdc: warning: --cdc-config '$W/null_doc.yaml': the file is empty or holds only comments (an empty YAML document)"
done
[ ! -e "$W/nd/cdc_report.md" ] || fail "empty-document --waiver wrote a report"
printf 'waivers: []\n' >"$W/no_waivers.yaml"
run no_waivers 0 "${TWO[@]}" -o "$W/nw" --waiver "$W/no_waivers.yaml"
lacks no_waivers err "--waiver"
printf 'create_clock -name a -period 10 [get_ports clk_a]\n' >"$W/one_clock.sdc"
run one_clock_sdc 0 "${TWO[@]}" -o "$W/oc" --sdc "$W/one_clock.sdc" -q
lacks one_clock_sdc err "empty or holds only comments"
# Inputs from a pipe or process substitution can be read only once; they load
# exactly like the same file, with no empty-file message.
printf 'waivers:\n  - id: W1\n    crossing: "missing_sync.q_a -> missing_sync.q_b"\n    reason: reviewed\n' >"$W/real_waiver.yaml"
printf 'sync_cells: [some_sync_cell]\n' >"$W/real_config.yaml"
run pipe_waiver 0 "${MS[@]}" -o "$W/pw" --format json --waiver <(cat "$W/real_waiver.yaml") -q
has pipe_waiver out "1 waived"
lacks pipe_waiver err "--waiver"
cat "$W/real_waiver.yaml" | run stdin_waiver 0 "${MS[@]}" -o "$W/sw" --waiver /dev/stdin -q
has stdin_waiver out "1 waived"
run pipe_sdc 1 "${MS[@]}" -o "$W/ps" --format json -q --sdc <(cat "$F/false_path_missing_sync.sdc")
lacks pipe_sdc err "--sdc"
file_has "$W/ps/cdc_report.json" '"sdc_false_path": true'
run pipe_config 1 "${MS[@]}" -o "$W/pc" --cdc-config <(cat "$W/real_config.yaml") -q
lacks pipe_config err "--cdc-config"
run pipe_empty_waiver 255 "${MS[@]}" -o "$W/pew" --waiver <(printf '# nothing\n')
has pipe_empty_waiver err "(an empty YAML document)"

printf 'waivers: [\n' >"$W/broken.yaml"
run broken_waiver 255 "${MS[@]}" -o "$W/m5" --waiver "$W/broken.yaml"
has broken_waiver err "invalid YAML"
printf 'clock_sources:\n  - name: c\n    outputs:\n      - signal: clk_a\n        frequncy: 100MHz\n' >"$W/clk_typo.yaml"
run clock_yaml_key 255 "${MS[@]}" -o "$W/m6" --clock-yaml "$W/clk_typo.yaml"
one_error_line clock_yaml_key
has clock_yaml_key err "frequncy"
# domain groups may name auto-detected clocks; the declaration beats inference
printf 'domain_groups:\n  related:\n    - [clk_a, clk_b]\n' >"$W/related.yaml"
run yaml_related 0 "${MS[@]}" -o "$W/yr" --format json --clock-yaml "$W/related.yaml"
file_has "$W/yr/cdc_report.json" '"relationship": "same_source"'
printf 'domain_groups:\n  async:\n    - [clk_a, clk_zz]\n' >"$W/unresolved.yaml"
run yaml_unresolved 1 "${MS[@]}" -o "$W/yu" --format json --clock-yaml "$W/unresolved.yaml"
has yaml_unresolved err "domain group clock 'clk_zz' matches no clock in the design"
printf 'sync_cell: [foo]\n' >"$W/cfg_typo.yaml"
run config_key 255 "${MS[@]}" -o "$W/m7" --cdc-config "$W/cfg_typo.yaml"
has config_key err "unknown key 'sync_cell'"

# --- gap-04: single-value options may not repeat
printf 'create_clock -name clk_a -period 10 [get_ports clk_a]\n' >"$W/a.sdc"
run dup_sdc 255 "${MS[@]}" -o "$W/d" --sdc "$W/a.sdc" --sdc "$W/a.sdc"
# AM-R4: the wording every mode uses, with the option named as typed.
has dup_sdc err "svlens cdc: error: --sdc given more than once"
run dup_waiver 255 "${MS[@]}" -o "$W/d" --waiver "$W/w1.yaml" --waiver "$W/w2.yaml"
has dup_waiver err "svlens cdc: error: --waiver given more than once"
run dup_output 255 "${MS[@]}" -o "$W/d1" --output "$W/d2"
has dup_output err "svlens cdc: error: --output given more than once"
run dup_top 255 "${MS[@]}" -o "$W/d" --top other
has dup_top err "svlens cdc: error: --top given more than once"
lacks dup_top err "pass a single value"

# --- cdc-10: output problems are errors (255), never aborts or silent success
touch "$W/plainfile"
run out_under_file 255 "${MS[@]}" -o "$W/plainfile/sub"
one_error_line out_under_file
has out_under_file err "svlens cdc: error: cannot create output directory (-o) '$W/plainfile/sub': Not a directory"
# -o naming a file is caught with the options, before the compile.
run out_is_file 255 "${MS[@]}" -o "$W/plainfile"
one_error_line out_is_file
has out_is_file err "svlens cdc: error: cannot create output directory (-o) '$W/plainfile': Not a directory"
# CC-R3: with a trailing slash the reason is the same, not "File exists".
run out_file_slash 255 "${MS[@]}" -o "$W/plainfile/"
one_error_line out_file_slash
has out_file_slash err "svlens cdc: error: cannot create output directory (-o) '$W/plainfile/': Not a directory"
mkdir -p "$W/wf/cdc_report.json"
run write_fail 255 "${MS[@]}" -o "$W/wf" --format json
one_error_line write_fail
has write_fail err "cannot write '$W/wf/cdc_report.json'"

# --- cdc-15: --dump-graph creates its directory; only unsynchronized edges are red
run dot_sync 0 "${TWO[@]}" -o "$W/g1" --format json --dump-graph "$W/new/dir/sync.dot"
[ -f "$W/new/dir/sync.dot" ] || fail "dump-graph did not create its directory"
file_lacks "$W/new/dir/sync.dot" "color=red"
file_has "$W/new/dir/sync.dot" "sync: two_ff"
run dot_unsync 1 "${MS[@]}" -o "$W/g2" --format json --dump-graph "$W/g2/unsync.dot"
file_has "$W/g2/unsync.dot" "color=red"

# --- cdc-08: -q lists exit-relevant findings plus one summary line
run quiet 1 "${MS[@]}" -o "$W/q" --format json -q
[ "$(wc -l <"$W/quiet.out")" -eq 2 ] || { cat "$W/quiet.out" >&2; fail "quiet: expected 2 lines"; }
grep -Eq '^VIOLATION-1 \[Ac_cdc01\] missing_sync\.[a-z_]+ \([a-z_]+\) -> missing_sync\.' "$W/quiet.out" ||
    { cat "$W/quiet.out" >&2; fail "quiet: violation line shape"; }
has quiet out "svlens cdc: 1 violation(s), 0 caution(s)"
run quiet_strict 1 --top bus_cdc_no_gray "$F/15_bus_cdc_no_gray.sv" -o "$W/qs" --format json -q --strict
grep -Eq '^CAUTION-[0-9]+ \[Ac_cdc' "$W/quiet_strict.out" || { cat "$W/quiet_strict.out" >&2; fail "quiet --strict lists CAUTION"; }
# A CAUTION-only design passes without --strict, and the summary must say
# the cautions are not gating instead of reading as a clean design.
run caution_pass 0 --top bus_cdc_no_gray "$F/15_bus_cdc_no_gray.sv" -o "$W/cp" --format json -q
has caution_pass out "warning: 1 caution(s) not gating (exit 0; use --strict to gate CAUTIONs)"
run caution_pass_normal 0 --top bus_cdc_no_gray "$F/15_bus_cdc_no_gray.sv" -o "$W/cpn" --format json
has caution_pass_normal out "WARNING:    1 caution(s) not gating (exit 0; use --strict to gate CAUTIONs)"
lacks quiet_strict out "not gating"
run normal 1 "${MS[@]}" -o "$W/n" --format json
has normal out "=== CDC Summary ==="
has normal out "=== CDC Findings ==="
grep -Eq '^  VIOLATION-1 \[Ac_cdc01\] missing_sync\.[a-z_]+ \([a-z_]+\) -> missing_sync\.' "$W/normal.out" ||
    { cat "$W/normal.out" >&2; fail "normal: lists the violation like -q"; }
run normal_clean 0 "${TWO[@]}" -o "$W/n2" --format json
lacks normal_clean out "=== CDC Findings ==="

# Group only the exit-relevant rows. Reports and exit codes still count crossings.
BANK=(--top regbank_top "$F/103_register_bank_crossings.sv" --format json)
run bank 24 "${BANK[@]}" -o "$W/bank"
run grouped 24 "${BANK[@]}" -o "$W/grouped" --group-by-source
has grouped out "=== CDC Findings by Source ==="
lacks grouped out "VIOLATION-"
[ "$(grep -c '^  SOURCE ' "$W/grouped.out")" -eq 3 ] || fail "expected three sources"
for i in 0 1 2; do
    has grouped out "SOURCE regbank_top.u_ip.u_reg.cfg${i}_q VIOLATION=8"
done
has grouped out "VIOLATION:  24"
cmp "$W/bank/cdc_report.json" "$W/grouped/cdc_report.json"
run grouped_quiet 8 --top cnt_bitwise "$SR" --format json -o "$W/gq" --group-by-source --strict -q
[ "$(wc -l <"$W/grouped_quiet.out")" -eq 2 ] || fail "expected one grouped line and summary"
has grouped_quiet out "SOURCE cnt_bitwise.wr_count VIOLATION=0 CAUTION=8"
has grouped_quiet out "svlens cdc: 0 violation(s), 8 caution(s)"
run grouped_pass 0 --top cnt_bitwise "$SR" --format json -o "$W/gp" --group-by-source
lacks grouped_pass out "=== CDC Findings"
lacks grouped_pass out "SOURCE "
has grouped_pass out "8 caution(s) not gating"
run grouped_value 255 "${MS[@]}" -o "$W/gv" --group-by-source=true
has grouped_value err "--group-by-source does not take a value"

# An open input summary groups only its own unsynchronized receivers.
# The reset and the data share both destinations. The bus has only one
# unsafe branch and its own separate coherence warning.
cat > "$W/inputs.sv" <<'SV'
module top(input logic clk_a, clk_b, sel, rst_n, input logic [3:0] d, m,
           output logic [1:0] y, output logic [3:0] left, right);
logic a,b;
logic [3:0] da,db;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a<=0; else a<=sel;
always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) b<=0; else b<=sel;
assign y={a,b};
always_ff @(posedge clk_a) begin da<=d; left<=da; end
always_ff @(posedge clk_b) begin db<=d; right<=db ^ m; end
endmodule
SV
cat > "$W/inputs.sgdc" <<'SGDC'
current_design top
clock -name top.clk_a -domain A -period 10
clock -name top.clk_b -domain B -period 10
reset -name top.rst_n -value 0
SGDC
INPUTS=(--top top "$W/inputs.sv" --extended-checks --sgdc "$W/inputs.sgdc")
run inputs 9 "${INPUTS[@]}" --strict -o "$W/input"
has inputs out "Input top.sel (2 VIOLATION, 1 CAUTION)"
has inputs out "Input top.d[3:0] (1 VIOLATION, 1 CAUTION)"
has inputs out "[Port_input] receivers: top.da (clk_a), top.db"
has inputs out "[Port_input] top.rst_n -> top.a"
has inputs out "[Bus_coherency] top.d[3:0] -> top.da"
file_has "$W/input/cdc_report.md" "### Input top.sel (2 VIOLATION, 1 CAUTION)"
file_has "$W/input/cdc_report.md" "### Input top.d[3:0] (1 VIOLATION, 1 CAUTION)"
file_has "$W/input/cdc_report.md" "Path: top.db -> top.right"
file_has "$W/input/cdc_report.md" "Receivers: top.da, top.db"
file_has "$W/input/cdc_report.md" "The full-width path to top.right includes bitwise ^ logic."
run inputs_normal 5 "${INPUTS[@]}" -o "$W/normal_input"
lacks inputs_normal out "[Port_input]"
run inputs_quiet 9 "${INPUTS[@]}" --strict -q -o "$W/quiet_input"
[ "$(wc -l <"$W/inputs_quiet.out")" -eq 10 ] || fail "expected nine findings and the summary"
run inputs_source 9 "${INPUTS[@]}" --strict --group-by-source -o "$W/source_input"
[ "$(grep -c '^  SOURCE ' "$W/inputs_source.out")" -eq 3 ] || fail "expected three sources"
has inputs_source out "SOURCE top.sel VIOLATION=2 CAUTION=1"
# Every gating ID must be reachable once in each human report, including
# both children of the same input.
while read -r id _; do
    [ "$id" != svlens ] || continue
    [ "$(grep -Fc " $id [" "$W/inputs.out")" -eq 1 ] || fail "expected one console row for $id"
    [ "$(grep -Fc "### $id:" "$W/input/cdc_report.md")" -eq 1 ] || fail "expected one report row for $id"
done < "$W/inputs_quiet.out"
cmp "$W/input/cdc_report.json" "$W/source_input/cdc_report.json"
cmp "$W/input/cdc_report.json" "$W/quiet_input/cdc_report.json"
cmp "$W/input/cdc_waiver_template.yaml" "$W/quiet_input/cdc_waiver_template.yaml"
for dest in a b; do
    printf 'waivers:\n  - id: REVIEW\n    crossing: "top.sel -> top.%s"\n    reason: reviewed\n' "$dest" > "$W/input.yaml"
    if [ "$dest" = b ]; then
        run input_part 8 "${INPUTS[@]}" --strict --waiver "$W/input.yaml" -o "$W/part"
        has input_part out "Input top.sel (1 VIOLATION, 1 CAUTION)"
        file_has "$W/part/cdc_report.md" "Waived by: REVIEW"
    else
        # The waiver matches both the summary and the first receiver.
        run input_one 7 "${INPUTS[@]}" --strict --waiver "$W/input.yaml" -o "$W/one"
        lacks input_one out "Input top.sel ("
        has input_one out "[Port_unsync] top.sel -> top.b"
        file_lacks "$W/one/cdc_report.md" "### Input top.sel ("
    fi
done
sed -i 's/right<=db \^ m/right<=db/' "$W/inputs.sv"
run input_bus 7 "${INPUTS[@]}" --strict -o "$W/bus_input"
has input_bus out "[Port_input] top.d[3:0] -> top.da"
file_lacks "$W/bus_input/cdc_report.md" "### Input top.d[3:0] ("

# --- 254 cap: more findings than fit in an exit code saturate below 255 (error)
run many 254 --top many_violations "$U/many_violations.sv" -o "$W/many" --format json -q
has many out "svlens cdc: 300 violation(s)"

# --- cdc-16 / int-14 / inp-06: help text
run help 0 --help
has help out "--group-by-source"
# --help wins over every other problem, wherever it is (also after a
# value option such as --sync-stages, which used to take it as its value).
run help_after_top 0 --top --help
has help_after_top out "svlens cdc v"
run help_after_stages 0 "${MS[@]}" --sync-stages --help
has help_after_stages out "svlens cdc v"
run help_bogus 0 --bogus --top a --top b --help
has help_bogus out "svlens cdc v"
run help_version 0 --version --help
has help_version out "svlens cdc v"
has help out "cdc_report.html"
has help out "255"
has help out "relative paths resolve from the filelist's directory"
lacks help out "-v, --verbose"
has help out "Disable the Ac_cdc05 check of clock muxes, gates and other clock logic"

# --- gap-03 / rs-12: the template never replaces the --waiver file, and an
# unedited template cannot waive anything
run tmpl 1 "${MS[@]}" -o "$W/wt"
file_has "$W/wt/cdc_waiver_template.yaml" 'reason: ""'
run tmpl_unedited 255 "${MS[@]}" -o "$W/wt" --waiver "$W/wt/cdc_waiver_template.yaml"
has tmpl_unedited err "empty 'reason'"
sed -i 's/reason: ""/reason: "reviewed: quasi-static"/' "$W/wt/cdc_waiver_template.yaml"
run tmpl_reviewed 0 "${MS[@]}" -o "$W/wt" --waiver "$W/wt/cdc_waiver_template.yaml"
has tmpl_reviewed err "not writing the waiver template over the --waiver file"
file_has "$W/wt/cdc_waiver_template.yaml" "reviewed: quasi-static"
run tmpl_caution 1 --top bus_cdc_no_gray "$F/15_bus_cdc_no_gray.sv" -o "$W/wc" --format waiver --strict
file_has "$W/wc/cdc_waiver_template.yaml" "CAUTION-"

# --- cdc-05 / cdc-06 / cdc-07 / rs-03 / rs-13 / rs-21: waiver semantics and provenance
cat >"$W/waivers.yaml" <<'EOF'
waivers:
  - id: W-OK            # trailing comments are plain YAML
    pattern: "missing_?ync.*"
    reason: "quasi-static config" # reviewed
    owner: "cdc-team"
  - id: W-UNUSED
    crossing: "no.such.src -> no.such.dst"
    reason: "stale entry"
EOF
run waived 0 "${MS[@]}" -o "$W/wv" --waiver "$W/waivers.yaml"
has waived err "waiver W-UNUSED matched no crossing"
lacks waived err "W-OK"
file_has "$W/wv/cdc_report.json" '"unused_waivers": [{"waiver_id": "W-UNUSED"'
file_has "$W/wv/cdc_report.json" '"waiver": {"id": "W-OK", "source": "waiver_file"'
file_has "$W/wv/cdc_report.json" '"reason": "quasi-static config", "owner": "cdc-team"'
file_has "$W/wv/cdc_report.json" '"original_id": "VIOLATION-1", "original_category": "VIOLATION"'
file_lacks "$W/wv/cdc_report.md" "### VIOLATION-1"
file_has "$W/wv/cdc_report.md" "### WAIVED-1"
file_has "$W/wv/cdc_report.md" "Waived by: W-OK: quasi-static config (cdc-team)"
file_has "$W/wv/cdc_report.md" "## Unused Waivers"

cat >"$W/shadow.yaml" <<'EOF'
waivers:
  - id: W-BROAD
    pattern: "missing_sync.*"
    reason: "broad"
  - id: W-EXACT
    crossing: "missing_sync.q_a -> missing_sync.q_b"
    reason: "exact reviewed"
EOF
run waiver_shadowed 0 "${MS[@]}" -o "$W/ws" --format json --waiver "$W/shadow.yaml"
lacks waiver_shadowed err "matched no crossing"
file_has "$W/ws/cdc_report.json" '"unused_waivers": []'
file_has "$W/ws/cdc_report.json" '"waiver": {"id": "W-BROAD"'
# A conn waiver file says what it is (in 'svlens all' a plain --waiver reaches both analyses)
run conn_waiver 255 "${MS[@]}" -o "$W/cw" --waiver tests/test_waivers.yaml
one_error_line conn_waiver
has conn_waiver err "this looks like a conn waiver file -- in 'svlens all' pass it as --conn-waiver"

printf 'waivers:\n  - id: W-PREFIX\n    pattern: "missing_sync."\n    reason: "no glob means exact"\n' >"$W/prefix.yaml"
run waiver_exact 1 "${MS[@]}" -o "$W/wp" --format json --waiver "$W/prefix.yaml"
has waiver_exact err "waiver W-PREFIX matched no crossing"
printf 'waivers:\n  - crossing: "a -> b"\n    reason: "no id"\n' >"$W/noid.yaml"
run waiver_noid 255 "${MS[@]}" -o "$W/wn" --waiver "$W/noid.yaml"
has waiver_noid err "waiver entry #1 has no 'id'"


# --- declarations (--declare): SGDC-style intent downgrades async findings
# Without a declaration the open VIOLATION carries conditional guidance.
run declare_guidance 1 "${MS[@]}" -o "$W/dg" --format json
file_has "$W/dg/cdc_report.json" 'No structural evidence clears this crossing'
file_has "$W/dg/cdc_report.json" 'declare it as protocol-assumed in a --declare file'
file_has "$W/dg/cdc_report.json" '"unused_declarations": []'
cat >"$W/declare.yaml" <<'EOF'
declarations:
  - id: DECL-1
    kind: quasi-static
    signal: "missing_sync.q_a"
    reason: "configuration held stable while captured"
    owner: "cdc-team"
    date: "2026-12-21"
  - id: DECL-UNUSED
    kind: async-input
    signal: "no.such.signal"
    reason: "stale entry"
EOF
run declared 0 "${MS[@]}" -o "$W/decl" --declare "$W/declare.yaml"
has declared err "declaration DECL-UNUSED matched no eligible asynchronous VIOLATION/CAUTION crossing"
lacks declared err "DECL-1 matched"
file_has "$W/decl/cdc_report.json" '"category": "INFO"'
file_has "$W/decl/cdc_report.json" '"declaration": {"id": "DECL-1", "kind": "quasi-static", "signal": "missing_sync.q_a"'
file_has "$W/decl/cdc_report.json" '"original_id": "VIOLATION-1", "original_category": "VIOLATION"'
file_has "$W/decl/cdc_report.json" "declared: quasi-static (DECL-1); downgraded to INFO on the designer's declaration, not on structural evidence"
file_has "$W/decl/cdc_report.json" '"unused_declarations": [{"declaration_id": "DECL-UNUSED"'
file_has "$W/decl/cdc_report.md" 'Declared by: DECL-1 (quasi-static): configuration held stable while captured (cdc-team, 2026-12-21); was VIOLATION-1'
file_has "$W/decl/cdc_report.md" '## Unused Declarations'
file_lacks "$W/decl/cdc_report.json" 'No structural evidence clears this crossing'
# An already-INFO crossing is untouched; the declaration is stale.
printf 'declarations:\n  - id: DECL-INFO\n    kind: quasi-static\n    signal: "two_ff_sync.q_a"\n    reason: "already synchronized"\n' >"$W/declare_info.yaml"
run declare_info 0 "${TWO[@]}" -o "$W/di" --format json --declare "$W/declare_info.yaml"
has declare_info err "declaration DECL-INFO matched no eligible"
file_lacks "$W/di/cdc_report.json" '"declaration":'
file_has "$W/di/cdc_report.json" '"unused_declarations": [{"declaration_id": "DECL-INFO"'
# A waiver wins over a declaration on the same crossing; the declaration
# still counts as used.
printf 'waivers:\n  - id: W-WINS\n    pattern: "missing_sync.*"\n    reason: "reviewed"\n' >"$W/waiver_wins.yaml"
printf 'declarations:\n  - id: DECL-1\n    kind: quasi-static\n    signal: "missing_sync.q_a"\n    reason: "configuration held stable while captured"\n' >"$W/declare_one.yaml"
run declare_waived 0 "${MS[@]}" -o "$W/dw" --format json --waiver "$W/waiver_wins.yaml" --declare "$W/declare_one.yaml"
lacks declare_waived err "matched no"
file_has "$W/dw/cdc_report.json" '"category": "WAIVED"'
file_lacks "$W/dw/cdc_report.json" '"declaration":'
file_has "$W/dw/cdc_report.json" '"unused_declarations": []'
# Divided crossings are timing review, not declaration scope.
printf 'declarations:\n  - id: DECL-DIV\n    kind: quasi-static\n    signal: "divided_clock_structural.reg_q"\n    reason: "quasi-static configuration"\n' >"$W/declare_div.yaml"
run declare_divided 0 --top divided_clock_structural "$F/114_divided_clock_structural.sv" \
    -o "$W/dd" --format json --declare "$W/declare_div.yaml"
has declare_divided err "declaration DECL-DIV matched no eligible"
file_has "$W/dd/cdc_report.json" '"cautions": 2'
file_lacks "$W/dd/cdc_report.json" '"declaration":'
file_lacks "$W/dd/cdc_report.json" '--declare file'
# Invalid declaration files are input errors (exit 255), like waivers.
printf 'declarations:\n  - id: D1\n    kind: quasi-static\n    signal: "missing_sync.q_a"\n    reason: ""\n' >"$W/declare_bad.yaml"
run declare_bad_reason 255 "${MS[@]}" -o "$W/db" --declare "$W/declare_bad.yaml"
one_error_line declare_bad_reason
has declare_bad_reason err "empty 'reason'"
printf 'declarations:\n  - id: D1\n    kind: false-path\n    signal: "missing_sync.q_a"\n    reason: "timing"\n' >"$W/declare_kind.yaml"
run declare_bad_kind 255 "${MS[@]}" -o "$W/db" --declare "$W/declare_kind.yaml"
has declare_bad_kind err "unknown kind 'false-path'"
run declare_waiver_file 255 "${MS[@]}" -o "$W/db" --declare "$W/waiver_wins.yaml"
has declare_waiver_file err "this looks like a waiver file -- pass it with --waiver, not --declare"
run declare_missing 255 "${MS[@]}" -o "$W/db" --declare "$W/nope.yaml"
has declare_missing err "--declare '$W/nope.yaml': cannot open file"
printf '# nothing\n' >"$W/declare_empty.yaml"
run declare_empty 255 "${MS[@]}" -o "$W/db" --declare "$W/declare_empty.yaml"
has declare_empty err "expected a top-level 'declarations:' list"
printf 'declarations: []\n' >"$W/declare_none.yaml"
run declare_none 1 "${MS[@]}" -o "$W/dn" --format json --declare "$W/declare_none.yaml"
lacks declare_none err "--declare"
run declare_dup 255 "${MS[@]}" -o "$W/db" --declare "$W/declare_one.yaml" --declare "$W/declare_none.yaml"
has declare_dup err "svlens cdc: error: --declare given more than once"
sed 's/DECL-UNUSED/DECL-1/' "$W/declare.yaml" >"$W/duplicate_id.yaml"
run duplicate_id 255 "${MS[@]}" -o "$W/dup_id" --declare "$W/duplicate_id.yaml"
one_error_line duplicate_id
has duplicate_id err "declaration entry #2 (id DECL-1): duplicate id"
[ ! -e "$W/dup_id/cdc_report.json" ] || fail "duplicate declaration id produced a report"

# --- cdc-11 / gap-06 / cdc-18: SDC Tcl forms and diagnostics
{
    printf '\xEF\xBB\xBF'
    printf 'create_clock -period 10 [get_ports clk_a]; create_clock -period 7 \\\n'
    printf '    [get_ports clk_b]\n'
    printf 'set_clock_groups -asynchronous -group {clk_a} -group {clk_b} ;# async pair\n'
    printf 'set_input_delay 1 -clock clk_a [get_ports data_in]\n'
    printf 'set_input_delay 2 -clock clk_a [get_ports rst_n]\n'
    printf 'create_clock -name typo_clk -period 5 [get_ports clk_typo]\n'
} >"$W/tcl.sdc"
run sdc_tcl 1 "${MS[@]}" -o "$W/sdc" --format json --sdc "$W/tcl.sdc"
has sdc_tcl err "$W/tcl.sdc:4: unsupported SDC command 'set_input_delay' ignored (2 occurrences)"
has sdc_tcl err "$W/tcl.sdc:6: create_clock 'typo_clk': get_ports 'clk_typo' matches no port, pin, or net"
lacks sdc_tcl err "set_clock_groups"
file_has "$W/sdc/cdc_report.json" '"relationship": "asynchronous"'
file_lacks "$W/sdc/cdc_report.json" '"name": "", '
# create_clock without -name is named after its source port (SDC semantics)
printf 'create_clock -period 10 [get_ports clk_a]\ncreate_clock -period 7 [get_ports clk_b]\n' >"$W/noname.sdc"
printf 'set_clock_groups -asynchronous -group {clk_a} -group {clk_b}\n' >>"$W/noname.sdc"
run sdc_noname 1 "${MS[@]}" -o "$W/sdc2" --format json --sdc "$W/noname.sdc"
lacks sdc_noname err "SDC clock relationship group"
file_has "$W/sdc2/cdc_report.json" '{"name": "clk_b", "source": "clk_b"'
file_lacks "$W/sdc2/cdc_report.json" '"name": "", '

# SDC pins inside generate-for entries resolve; a wrong index or name is still named
GP=(--top generate_pins_top "$U/generate_pins.sv")
printf 'create_clock -name ca -period 10 [get_pins g_cg[0]/u_cg/clk_o]\ncreate_clock -name cb -period 5 [get_pins g_cg[1].u_cg/clk_o]\n' >"$W/gen_ok.sdc"
run sdc_gen_ok 0 "${GP[@]}" -o "$W/sg1" --format json --sdc "$W/gen_ok.sdc"
lacks sdc_gen_ok err "matches no port"
printf 'create_clock -name cc -period 5 [get_pins g_cg[5]/u_cg/clk_o]\ncreate_clock -name cd -period 5 [get_pins g_cg[0]/u_xx/clk_o]\n' >"$W/gen_bad.sdc"
run sdc_gen_bad 0 "${GP[@]}" -o "$W/sg2" --format json --sdc "$W/gen_bad.sdc"
has sdc_gen_bad err "$W/gen_bad.sdc:1: create_clock 'cc': get_pins 'g_cg[5]/u_cg/clk_o' matches no port"
has sdc_gen_bad err "$W/gen_bad.sdc:2: create_clock 'cd': get_pins 'g_cg[0]/u_xx/clk_o' matches no port"

# --- rs-05 (emission): relationship is never empty; gated crossings say so
run clkmux 1 --top clock_mux "$F/21_clock_mux.sv" -o "$W/r21" --format json
file_lacks "$W/r21/cdc_report.json" '"relationship": ""'
file_has "$W/r21/cdc_report.json" '"relationship": "not_applicable"'
run reset_sync 1 --top missing_reset_sync "$F/19_missing_reset_sync.sv" -o "$W/r19" --format json
file_lacks "$W/r19/cdc_report.json" '"relationship": ""'
run gated 0 --top gated_clock_low_sev "$F/51_gated_clock_low_sev.sv" --sdc "$F/51_gated_clock_low_sev.sdc" \
    -o "$W/r51" --format json
file_has "$W/r51/cdc_report.json" '"relationship": "gated"'

# --- cdc-19: Markdown names the recognized synchronizer
run md_sync 0 "${TWO[@]}" -o "$W/md" --format md
file_has "$W/md/cdc_report.md" "Synchronizer: two_ff (recognized, 2 stages)"

# --- cdc-14: --glitch-free-mux-cell is what clears a submodule clock mux
run submux 1 --top submodule_clock_mux "$U/submodule_clock_mux.sv" -o "$W/sm" --format json
file_has "$W/sm/cdc_report.json" '"rule": "Ac_cdc05"'
run submux_safe 0 --top submodule_clock_mux "$U/submodule_clock_mux.sv" -o "$W/sm2" --format json \
    --glitch-free-mux-cell raw_clk_mux
run fixture34_noflag 1 --top neg_ac_cdc05_safe_mux_cell "$F/34_neg_ac_cdc05_safe_mux_cell.sv" -o "$W/f34" \
    --format json
run fixture34_flag 0 --top neg_ac_cdc05_safe_mux_cell "$F/34_neg_ac_cdc05_safe_mux_cell.sv" -o "$W/f34" \
    --format json --glitch-free-mux-cell my_clkmux_cell

# A parameter-selected clock is a static choice, not a glitching mux
run param_clk_child 0 --top param_clock_select_child "$U/param_clock_select.sv" -o "$W/pc1" --format json
file_lacks "$W/pc1/cdc_report.json" "Ac_cdc05"
run param_clk_local 0 --top param_clock_select_local "$U/param_clock_select.sv" -o "$W/pc2" --format json
file_lacks "$W/pc2/cdc_report.json" "Ac_cdc05"

# --- cdc-01: --sync-cell and cdc-config sync_cells are honoured
run synccell_none 1 --top sync_cell_top "$U/sync_cell.sv" -o "$W/sc0" --format json
run synccell_flag 0 --top sync_cell_top "$U/sync_cell.sv" -o "$W/sc1" --format json --sync-cell my_sync_cell
file_has "$W/sc1/cdc_report.json" '"sync_type": "sync_cell"'
printf 'sync_cells:\n  - my_sync_cell\n' >"$W/cfg.yaml"
run synccell_config 0 --top sync_cell_top "$U/sync_cell.sv" -o "$W/sc2" --format json --cdc-config "$W/cfg.yaml"
file_has "$W/sc2/cdc_report.json" '"sync_type": "sync_cell"'
# The top itself is never a trusted sync cell, even when it is named 'sync'
run top_named_sync 1 --top sync "$U/top_named_sync.sv" -o "$W/tns" --format json -q
has top_named_sync out "VIOLATION-1 [Ac_cdc01] sync.a_q (clk_a) -> sync.q (clk_b)"
file_lacks "$W/tns/cdc_report.json" '"sync_type": "sync_cell"'

# --- Each id series is numbered in report order, with no gaps
run id_series 1 --top id_series "$U/id_series.sv" -o "$W/ids" --format json -q
has id_series out "VIOLATION-1 [Ac_cdc01] id_series.a3 (clk_a) -> id_series.o3 (clk_b)"
file_lacks "$W/ids/cdc_report.json" 'VIOLATION-3'

# --- A function body's read of a module signal is a source: the report
# names and locates the clk_a flop itself, as for the read written in place
run func_body 6 --top func_body_read "$F/func_body_read.sv" -o "$W/fbr" --format json
crossing() { grep -Eq -- "$1" "$W/fbr/cdc_report.json" || { cat "$W/fbr/cdc_report.json" >&2; fail "no crossing in the report matches '$1'"; }; }
crossing '"source": "func_body_read.a_fn", "dest": "func_body_read.q_fn",.*"path": \["a_fn"\],.*"source_line": 26,'
crossing '"source": "func_body_read.a_nest", "dest": "func_body_read.q_nest",.*"path": \["a_nest"\],.*"source_line": 27,'
crossing '"source": "func_body_read.a_comb", "dest": "func_body_read.q_comb",.*"path": \["m"\],.*"source_line": 28,'
crossing '"source": "func_body_read.a_init", "dest": "func_body_read.q_init",.*"path": \["a_init"\],.*"source_line": 29,'
crossing '"source": "func_body_read.bus\[0\]", "dest": "func_body_read.q_bit",.*"path": \["bus"\],.*"source_line": 33,'
# A function body's read is looked up where the function is declared, not in
# the generate block calling it, which declares its own a_shadow
crossing '"source": "func_body_read.a_shadow", "dest": "func_body_read.g_shadow.q_shadow",.*"path": \["a_shadow"\],.*"source_line": 77,'
file_lacks "$W/fbr/cdc_report.json" '"source": "func_body_read.g_shadow.a_shadow"'
# --extended-checks: the clock rules no longer evaluate a user function call,
# which crashed on a call with constant arguments
run func_body_ext 6 --top func_body_read "$F/func_body_read.sv" -o "$W/fbx" --format json --extended-checks -q
has func_body_ext out "VIOLATION-6 [Ac_cdc01] func_body_read.a_shadow (clk_a) -> func_body_read.g_shadow.q_shadow (clk_b)"
# --extended-checks: a gated clock whose enable is a system function's value
# (it crashed folding that value at the design root)
run time_gated_ext 1 --top time_gated_clock "$U/time_gated_clock.sv" -o "$W/tg" --format json --extended-checks -q
has time_gated_ext out "VIOLATION-CLKMUX-1 [Ac_cdc05] time_gated_clock.gclk -> time_gated_clock.q (gclk)"
# A task's output argument is written with what the task reads
run task_output 4 --top task_output_read "$F/task_output_read.sv" -o "$W/fbr" --format json
crossing '"source": "task_output_read.a_body", "dest": "task_output_read.q_body",.*"path": \["a_body"\],.*"source_line": 23,'
crossing '"source": "task_output_read.a_arg", "dest": "task_output_read.q_arg",.*"path": \["a_arg"\],.*"source_line": 24,'
crossing '"source": "task_output_read.a_comb", "dest": "task_output_read.q_comb",.*"path": \["m"\],.*"source_line": 25,'
# A task's inout argument passes its incoming value in; one the task
# overwrites with a constant does not
run task_inout 2 --top task_inout_read "$F/task_inout_read.sv" -o "$W/tio" --format json
file_has "$W/tio/cdc_report.json" '"source": "task_inout_read.a_tmp", "dest": "task_inout_read.q_tmp"'
file_has "$W/tio/cdc_report.json" '"source": "task_inout_read.a_out", "dest": "task_inout_read.q_out"'
file_lacks "$W/tio/cdc_report.json" '"source": "task_inout_read.a_clr"'

# --- A clock-YAML group can name a clock found only on a flop's event control
printf 'domain_groups:\n  related:\n    - [aclk, pclk]\n' >"$W/eoc.yaml"
run eoc_related 0 --top event_only_clocks "$U/event_only_clocks.sv" -o "$W/eoc" --format json --clock-yaml "$W/eoc.yaml"
lacks eoc_related err "matches no clock"
file_has "$W/eoc/cdc_report.json" '"relationship": "same_source"'
printf 'domain_groups:\n  async:\n    - [aclk, no_such_clk]\n' >"$W/eoc2.yaml"
run eoc_unknown 1 --top event_only_clocks "$U/event_only_clocks.sv" -o "$W/eoc2" --format json --clock-yaml "$W/eoc2.yaml"
has eoc_unknown err "domain group clock 'no_such_clk' matches no clock in the design"
lacks eoc_unknown err "'aclk' matches no clock"

# The event contract cannot be inferred from signal names or stage count.
cat > "$W/level.sv" <<'SV'
module level(input logic a, b, d, output logic q);
  logic src, first, settled, delayed;
  always_ff @(posedge a) src <= d;
  always_ff @(posedge b) begin
    first <= src;
    settled <= first;
    delayed <= settled;
  end
  assign q = settled ^ delayed;
endmodule
SV
LEVEL=(--top level "$W/level.sv" --format json)
run level 0 "${LEVEL[@]}" -o "$W/level"
file_has "$W/level/cdc_report.json" '"rule": "Ac_cdc14"'
file_has "$W/level/cdc_report.json" '"sync_stages": 2'
run level_strict 1 "${LEVEL[@]}" -o "$W/level_strict" --strict
run level_short 1 "${LEVEL[@]}" -o "$W/level_short" --sync-stages 3
file_has "$W/level_short/cdc_report.json" '"category": "VIOLATION"'

echo "PASS: cdc cli usage"
