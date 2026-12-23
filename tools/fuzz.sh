#!/bin/bash
# Builds the fuzz targets (fuzz/*.cpp: clang, libFuzzer, address and
# undefined-behaviour sanitizers) and runs each one for a while. Linux only;
# needs clang (sudo apt-get install clang). CI runs it on every push.
#
#   tools/fuzz.sh                   every target, 60 seconds each
#   tools/fuzz.sh 600 fuzz_map      one target, ten minutes
#
# Inputs found so far are kept in build/fuzz/corpus/TARGET; an input that
# crashes is written to build/fuzz/crash-TARGET-* (rerun it with
# bin/fuzz-Release/TARGET FILE).
set -euo pipefail
cd "$(dirname "$0")/.."

SECONDS_EACH=${1:-60}
[ $# -gt 0 ] && shift
TARGETS=("$@")
[ ${#TARGETS[@]} -eq 0 ] && TARGETS=(fuzz_messages fuzz_server fuzz_handshake fuzz_snapshot fuzz_ticket fuzz_map fuzz_model)

PREMAKE=tools/bin/linux/premake5
[ -x "$PREMAKE" ] || PREMAKE=premake5
"$PREMAKE" --fuzz --file=premake5.lua gmake
make -C build/fuzz config=release -j"$(nproc)" "${TARGETS[@]}"

export ASAN_OPTIONS=detect_leaks=1:abort_on_error=1
export UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
failed=0
for target in "${TARGETS[@]}"; do
    corpus=build/fuzz/corpus/$target
    mkdir -p "$corpus"
    seeds=()
    case $target in
        fuzz_map) seeds=(data/maps) ;;
        fuzz_model) seeds=(data/models) ;;
    esac
    echo "== $target: ${SECONDS_EACH}s"
    if ! bin/fuzz-Release/"$target" -max_total_time="$SECONDS_EACH" -timeout=10 -rss_limit_mb=4096 \
            -print_final_stats=1 -artifact_prefix="build/fuzz/crash-$target-" "$corpus" "${seeds[@]}"; then
        echo "== $target FAILED (see build/fuzz/crash-$target-*)"
        failed=1
    fi
done
exit $failed
