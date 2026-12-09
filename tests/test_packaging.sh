#!/bin/bash
#
# Packaging regression checks for the build, install, and distribution paths.
# Each section names the usage-review finding IDs it locks.
#
# Usage: tests/test_packaging.sh <built-svlens-binary> <cmake-build-dir>
# Run from the repository root (ctest does). Needs make, cmake, python3, tar.
set -euo pipefail

if [ "$#" -ne 2 ]; then
    echo "usage: $0 <built-svlens-binary> <cmake-build-dir>" >&2
    exit 2
fi

BINARY="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
BUILD_DIR="$(cd "$2" && pwd)"
ROOT_DIR="$(pwd)"
unset SVLENS_DOCS_REF  # archive links must default to v<project version>
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

FAILS=0
fail() {
    echo "FAIL: $*" >&2
    FAILS=$((FAILS + 1))
}

VERSION="$(sed -n -E 's/^project\(svlens VERSION ([0-9][0-9.]*).*/\1/p' CMakeLists.txt)"
[ -n "$VERSION" ] || { echo "FAIL: cannot read project version" >&2; exit 1; }
REPO_BLOB="https://github.com/babyworm/svlens/blob/"

# Every relative Markdown link under $1 must resolve inside $1; every link
# into the GitHub repo must name a file that exists in this checkout.
check_doc_links() {
    python3 -I - "$1" "$ROOT_DIR" "$REPO_BLOB" <<'PY'
import re
import sys
from pathlib import Path

root, repo, blob = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
bad = []
for md in sorted(root.rglob("*.md")):
    for target in re.findall(r"\]\(([^)\n]*)\)", md.read_text()):
        path = target.split("#", 1)[0].split(" ", 1)[0]
        if not path:
            continue
        if path.startswith(blob):
            repo_path = path[len(blob):].split("/", 1)[1]
            if not (repo / repo_path).exists():
                bad.append(f"{md.relative_to(root)}: {target} (not in the repository)")
        elif not re.match(r"^[A-Za-z][A-Za-z0-9+.-]*:", path) and not (md.parent / path).exists():
            bad.append(f"{md.relative_to(root)}: {target}")
for line in bad:
    print(f"broken link: {line}", file=sys.stderr)
sys.exit(1 if bad else 0)
PY
}

# --- inst-07: make build is the assert-enabled default build; make release is optimized
HELP_OUT="$(make -s help)"
if grep -E 'make build .*Release build' <<<"$HELP_OUT" >/dev/null; then
    fail "make help still calls make build a Release build"
fi
grep -q 'make release' <<<"$HELP_OUT" || fail "make help does not list make release"
BUILD_CMDS="$(make -n build)"
if grep -q 'CMAKE_BUILD_TYPE' <<<"$BUILD_CMDS"; then
    fail "make build must keep configuring without CMAKE_BUILD_TYPE: $BUILD_CMDS"
fi
RELEASE_CMDS="$(make -n release 2>&1)" || fail "make release target missing: $RELEASE_CMDS"
grep -q -- '-B build-release .*-DCMAKE_BUILD_TYPE=Release' <<<"$RELEASE_CMDS" \
    || fail "make release must configure build-release with CMAKE_BUILD_TYPE=Release: $RELEASE_CMDS"
if grep -E '^make build .*Release build' CLAUDE.md >/dev/null; then
    fail "CLAUDE.md still calls make build a Release build"
fi

# --- inst-18 / root-18: cmake --install sets an install RPATH and installs the user docs
PREFIX="$TMP/prefix"
cmake --install "$BUILD_DIR" --prefix "$PREFIX" >/dev/null
"$PREFIX/bin/svlens" --version >/dev/null || fail "installed svlens does not run"
for doc in LICENSE install.md cli-help.md waiver-baselines.md report-integration.md user-rules.md \
           schema/connect_report.md schema/cdc_report.md schema/metrics_report.md schema/svlens_summary.md; do
    [ -f "$PREFIX/share/doc/svlens/$doc" ] || fail "cmake --install did not install share/doc/svlens/$doc"
done
if [ -f "$PREFIX/share/svlens/report_convert.py" ]; then
    python3 -I "$PREFIX/share/svlens/report_convert.py" --help >/dev/null \
        || fail "installed report_convert.py does not run"
else
    fail "cmake --install did not install share/svlens/report_convert.py"
fi
check_doc_links "$PREFIX/share/doc/svlens" || fail "installed docs link to files that are not installed"
case "$(uname -s)" in
    Darwin)
        LOAD_CMDS="$(otool -l "$PREFIX/bin/svlens")"
        grep -qF '@loader_path/../lib' <<<"$LOAD_CMDS" \
            || fail "installed binary has no @loader_path/../lib LC_RPATH" ;;
    *)
        if command -v readelf >/dev/null 2>&1; then
            RPATHS="$(readelf -d "$PREFIX/bin/svlens" | grep -E 'R(UN)?PATH' || true)"
            grep -qF '$ORIGIN/../lib' <<<"$RPATHS" \
                || fail "installed binary has no \$ORIGIN/../lib RPATH: '$RPATHS'"
        else
            fail "readelf not found; cannot check the install RPATH"
        fi ;;
esac

# --- inst-11 / rs-15 / inst-12: package-release.sh output dir, contents, links
# A stub binary keeps this independent of how the test build links fmt /
# yaml-cpp; release.yml checks runtime relocation of the real binary.
STUB_BUILD="$TMP/stub-build"
mkdir -p "$STUB_BUILD" "$TMP/cwd"
printf '#!/bin/sh\necho "svlens stub"\n' > "$STUB_BUILD/svlens"
chmod +x "$STUB_BUILD/svlens"

# Runs package-release.sh from $TMP/cwd; ldd's "not a dynamic executable"
# for the stub is expected, so stderr is only shown on failure.
package() {
    if ! (cd "$TMP/cwd" && "$ROOT_DIR/scripts/package-release.sh" "$@" >/dev/null 2>"$TMP/package.err"); then
        cat "$TMP/package.err" >&2
        return 1
    fi
}
ABS_OUT="$TMP/abs-out"
package "$STUB_BUILD" svlens-pkgtest "$ABS_OUT" || fail "package-release.sh with an absolute output dir"
[ -f "$ABS_OUT/svlens-pkgtest.tar.gz" ] || fail "absolute output dir ignored: no $ABS_OUT/svlens-pkgtest.tar.gz"
package ../stub-build svlens-rel rel-out || fail "package-release.sh with a relative output dir"
[ -f "$TMP/cwd/rel-out/svlens-rel.tar.gz" ] || fail "relative output dir not resolved against the current directory"
if package "$STUB_BUILD" ../escape rel-out 2>/dev/null; then
    fail "package-release.sh accepted an artifact name with a path separator"
fi

if [ -f "$ABS_OUT/svlens-pkgtest.tar.gz" ]; then
    EXTRACT="$TMP/extract"
    mkdir -p "$EXTRACT"
    tar -xzf "$ABS_OUT/svlens-pkgtest.tar.gz" -C "$EXTRACT"
    PKG="$EXTRACT/svlens-pkgtest"
    for f in svlens LICENSE README.md docs/install.md docs/cli-help.md docs/waiver-baselines.md \
             docs/report-integration.md docs/user-rules.md docs/schema/connect_report.md \
             scripts/report_convert.py; do
        [ -e "$PKG/$f" ] || fail "release archive is missing $f"
    done
    head -n 3 "$PKG/README.md" | grep -q 'prebuilt archive' \
        || fail "archive README does not start with the prebuilt-archive note"
    check_doc_links "$PKG" || fail "archive docs link to files the archive does not ship"
    grep -qF "${REPO_BLOB}v${VERSION}/CONTRIBUTING.md" "$PKG/README.md" \
        || fail "archive README does not link CONTRIBUTING.md to the v${VERSION} tag"
fi

# --- inst-14: setup-deps.sh option values and existing-slang version check
SETUP="$ROOT_DIR/scripts/setup-deps.sh"
# None of these cases may download or build slang; a git stub makes a
# regression that reaches `git clone` fail fast instead of fetching.
mkdir -p "$TMP/nogit"
printf '#!/bin/sh\necho "git disabled by test_packaging.sh" >&2\nexit 97\n' > "$TMP/nogit/git"
chmod +x "$TMP/nogit/git"
run_setup() {
    set +e
    PATH="$TMP/nogit:$PATH" "$SETUP" "$@" >"$TMP/setup.out" 2>"$TMP/setup.err"
    SETUP_RC=$?
    set -e
}
run_setup --prefix
[ "$SETUP_RC" -eq 2 ] || fail "setup-deps.sh --prefix (no value) exit $SETUP_RC, want 2"
grep -q -- '--prefix requires a value' "$TMP/setup.err" || fail "setup-deps.sh --prefix (no value) message: $(cat "$TMP/setup.err")"
[ ! -s "$TMP/setup.out" ] || fail "setup-deps.sh usage error wrote to stdout"
run_setup --prefix --offline
[ "$SETUP_RC" -eq 2 ] || fail "setup-deps.sh --prefix --offline exit $SETUP_RC, want 2"
run_setup --bogus
[ "$SETUP_RC" -eq 2 ] || fail "setup-deps.sh --bogus exit $SETUP_RC, want 2"
grep -q 'unknown option: --bogus' "$TMP/setup.err" || fail "setup-deps.sh --bogus message: $(cat "$TMP/setup.err")"
grep -q 'Usage:' "$TMP/setup.err" || fail "setup-deps.sh --bogus prints no usage on stderr"

FAKE="$TMP/fake-prefix"
mkdir -p "$FAKE/lib/cmake/slang"
: > "$FAKE/lib/cmake/slang/slangConfig.cmake"
echo 'set(PACKAGE_VERSION "9.1.0")' > "$FAKE/lib/cmake/slang/slangConfigVersion.cmake"
run_setup --prefix "$FAKE" --offline
[ "$SETUP_RC" -eq 1 ] || fail "setup-deps.sh accepted slang 9.1.0 for v10.0 (exit $SETUP_RC)"
grep -q '9.1.0' "$TMP/setup.err" || fail "setup-deps.sh version mismatch message: $(cat "$TMP/setup.err")"
echo 'set(PACKAGE_VERSION "10.0.0")' > "$FAKE/lib/cmake/slang/slangConfigVersion.cmake"
run_setup --prefix "$FAKE" --offline
[ "$SETUP_RC" -eq 0 ] || fail "setup-deps.sh rejected slang 10.0.0 for v10.0 (exit $SETUP_RC): $(cat "$TMP/setup.err")"
run_setup --prefix "$FAKE" --offline --slang-tag v10.1
[ "$SETUP_RC" -eq 1 ] || fail "setup-deps.sh accepted slang 10.0.0 for --slang-tag v10.1 (exit $SETUP_RC)"

if [ "$FAILS" -ne 0 ]; then
    echo "test_packaging: $FAILS check(s) failed" >&2
    exit 1
fi
echo "PASS: packaging"
