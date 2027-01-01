#!/usr/bin/env bash
# ----- Local build and test check -------------------------------------------------
# ----------------------------------------------------------------------------------
# Used by:  run by hand before every commit (see AGENTS.md). There is no hosted CI.
#
# Function: Builds and tests the project plainly, then again under the address and
#           undefined-behaviour sanitizers. `--tsan` adds the thread sanitizer once
#           the daemon exists. Each configuration builds in its own directory under
#           build-check/. Exits non-zero on the first failure.
# ----------------------------------------------------------------------------------

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"

jobs="$( (sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null) || echo 4 )"
run_tsan=0
for arg in "$@"; do
    case "$arg" in
        --tsan) run_tsan=1 ;;
        -h|--help) sed -n '2,/^$/p' "$0"; exit 0 ;;
        *) echo "unknown option: $arg" >&2; exit 2 ;;
    esac
done

# check <name> <build type> <extra compiler flags>
check() {
    local name="$1" type="$2" flags="$3"
    local dir="build-check/$name"
    echo
    echo "==> $name"
    cmake -S . -B "$dir" -DCMAKE_BUILD_TYPE="$type" -DCMAKE_CXX_FLAGS="$flags" >/dev/null
    cmake --build "$dir" -j "$jobs"
    ctest --test-dir "$dir" --output-on-failure
}

check release  Release        ""
check asan     RelWithDebInfo "-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"

if [[ "$run_tsan" == 1 ]]; then
    check tsan RelWithDebInfo "-fsanitize=thread -fno-omit-frame-pointer"
fi

echo
echo "All checks passed."
