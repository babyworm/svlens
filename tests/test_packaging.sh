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

if [ "$FAILS" -ne 0 ]; then
    echo "test_packaging: $FAILS check(s) failed" >&2
    exit 1
fi
echo "PASS: packaging"
