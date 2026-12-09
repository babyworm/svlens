#!/bin/bash
# One wording per command-line error in every mode. The same error classes
# run through conn, cdc, metrics and all; each case must exit 255, print
# exactly one line "svlens <mode>: error: <message>" (nothing on stdout) and
# create nothing: it runs in an empty directory that must stay empty, and the
# fixture files it names must stay as they were.
#
# Usage (from the repo root): tests/test_cli_wording.sh <svlens binary>
set -euo pipefail

BIN="$1"
if [ ! -x "$BIN" ]; then
    echo "FAIL: missing binary: $BIN" >&2
    exit 1
fi
BIN="$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")"

SV="$(pwd)/tests/cdc/basic/02_missing_sync.sv"
TOP=missing_sync
[ -f "$SV" ] || { echo "FAIL: run from the repo root ($SV not found)" >&2; exit 1; }

W="$(mktemp -d "${TMPDIR:-/tmp}/svlens_cli_wording.XXXXXX")"
trap 'rm -rf "$W"' EXIT
F="$W/fixtures"
NOPE="$F/does_not_exist"
make_fixtures() {
    rm -rf "$F"
    mkdir -p "$F/adir"
    printf 'x\n' >"$F/plain"
    printf 'module bad(;\n' >"$F/bad.sv"
}
make_fixtures
fixtures_before="$(cd "$F" && find . | sort)"

CASES=0
FAILED=0

# expect <mode> <message> <svlens <mode> args...>
expect() {
    local mode="$1" message="$2"
    shift 2
    CASES=$((CASES + 1))
    local run="$W/run$CASES"
    mkdir "$run"
    set +e
    (cd "$run" && "$BIN" "$mode" "$@") >"$run.out" 2>"$run.err"
    local rc=$?
    set -e
    local want="svlens $mode: error: $message"
    local problems=()
    [ "$rc" -eq 255 ] || problems+=("exit $rc, expected 255")
    [ "$(cat "$run.err")" = "$want" ] || problems+=("stderr is not the one expected line")
    [ ! -s "$run.out" ] || problems+=("stdout is not empty")
    [ -z "$(ls -A "$run")" ] || problems+=("created: $(cd "$run" && find . -mindepth 1 | sort | tr '\n' ' ')")
    [ "$(cd "$F" && find . | sort)" = "$fixtures_before" ] || problems+=("changed the fixtures under $F")
    if [ "${#problems[@]}" -gt 0 ]; then
        FAILED=$((FAILED + 1))
        {
            echo "FAIL: svlens $mode $*"
            printf '  %s\n' "${problems[@]}"
            echo "  expected: $want"
            sed 's/^/  stderr:   /' "$run.err"
        } >&2
        make_fixtures
    fi
    rm -rf "$run" "$run.out" "$run.err"
}

# --- every mode, same arguments ---------------------------------------------
for mode in conn cdc metrics all; do
    # repeated single-value option, named as typed
    expect "$mode" "-o given more than once" --top "$TOP" "$SV" -o out -o out2
    expect "$mode" "--output given more than once" --top "$TOP" "$SV" --output out --output out2
    expect "$mode" "--output given more than once" --top "$TOP" "$SV" -o out --output out2
    expect "$mode" "-o given more than once" --top "$TOP" "$SV" --output=out -o out2
    expect "$mode" "--top given more than once" --top "$TOP" "$SV" -o out --top "$TOP"

    # missing value: at the end of the command line, or followed by an option
    expect "$mode" "-o requires a value" --top "$TOP" "$SV" -o
    expect "$mode" "--output requires a value" --top "$TOP" "$SV" --output
    expect "$mode" "--top requires a value" "$SV" -o out --top
    expect "$mode" "--top requires a value" --top -o out "$SV"
    # a slang option (forwarded) without its value
    expect "$mode" "no value provided for argument '-I'" --top "$TOP" "$SV" -o out -I

    # empty value
    expect "$mode" "--top requires a non-empty value" --top= "$SV" -o out
    expect "$mode" "--top requires a non-empty value" --top "" "$SV" -o out
    expect "$mode" "-o requires a non-empty value" --top "$TOP" "$SV" -o ""
    expect "$mode" "--output requires a non-empty value" --top "$TOP" "$SV" --output=

    # unknown option
    expect "$mode" "unknown command line argument '--bogus-option'" --top "$TOP" "$SV" -o out --bogus-option

    # -o that cannot be a directory: checked before compiling (bad.sv does
    # not parse), and nothing is written
    for out in "$F/plain" "$F/plain/" "$F/plain/sub" "$F/plain/sub/deeper"; do
        expect "$mode" "cannot create output directory (-o) '$out': Not a directory" --top "$TOP" "$SV" -o "$out"
        expect "$mode" "cannot create output directory (-o) '$out': Not a directory" --top bad "$F/bad.sv" -o "$out"
    done

    # missing --top
    expect "$mode" "--top <module> is required (see 'svlens help $mode')" "$SV" -o out
done

# --- a repeated mode-specific option ------------------------------------------
expect conn "--format given more than once" --top "$TOP" "$SV" -o out --format json --format md
expect cdc "--format given more than once" --top "$TOP" "$SV" -o out --format json --format md
expect metrics "--topk given more than once" --top "$TOP" "$SV" -o out --topk 1 --topk 2
expect all "--metrics-topk given more than once" --top "$TOP" "$SV" -o out --metrics-topk 1 --metrics-topk 2
expect all "--cdc-format given more than once" --top "$TOP" "$SV" -o out --cdc-format=json --cdc-format md
expect metrics "--topk requires a non-empty value" --top "$TOP" "$SV" -o out --topk=
expect all "--metrics-topk requires a non-empty value" --top "$TOP" "$SV" -o out --metrics-topk=
expect metrics "--format requires a value" --top "$TOP" "$SV" --format -o out
expect all "--conn-format requires a value" --top "$TOP" "$SV" --conn-format -o out

# --- every input-file option of every mode --------------------------------------
# input_file <mode> <option as typed> <reason for a directory>
input_file() {
    local mode="$1" option="$2" directory="$3"
    expect "$mode" "$option '$NOPE': cannot open file" --top "$TOP" "$SV" -o out "$option" "$NOPE"
    expect "$mode" "$option '$F/adir': $directory" --top "$TOP" "$SV" -o out "$option" "$F/adir"
    expect "$mode" "$option requires a non-empty value" --top "$TOP" "$SV" -o out "$option="
    expect "$mode" "$option requires a non-empty value" --top "$TOP" "$SV" -o out "$option" ""
    expect "$mode" "$option requires a value" --top "$TOP" "$SV" -o out "$option"
}
NOT_REGULAR="not a regular file (it is a directory)"
NOT_BASELINE="is a directory, not a metrics_report.json file"
for option in --waiver --expect --convention --user-rules --diff; do
    input_file conn "$option" "$NOT_REGULAR"
    input_file all "--conn-${option#--}" "$NOT_REGULAR"
done
for option in --sdc --waiver --clock-yaml; do
    input_file cdc "$option" "$NOT_REGULAR"
    input_file all "--cdc-${option#--}" "$NOT_REGULAR"
done
# cdc's own --cdc-config keeps its name in 'svlens all'
input_file cdc --cdc-config "$NOT_REGULAR"
input_file all --cdc-config "$NOT_REGULAR"
input_file metrics --baseline "$NOT_BASELINE"
input_file all --metrics-baseline "$NOT_BASELINE"

if [ "$FAILED" -gt 0 ]; then
    echo "FAIL: $FAILED of $CASES cases" >&2
    exit 1
fi
echo "PASS: $CASES cases: every mode words each command-line error the same way"
