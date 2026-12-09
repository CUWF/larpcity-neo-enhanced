#!/bin/bash
# bench.sh <larp_bench.exe> <refdiff.exe of the Rust harness> <scratch dir> [larp_bench options, e.g. --reps 41]
#
# Runs the C++ micro-benchmarks, then the released Rust's on the same inputs, one after the other, and prints
# one table (tools/bench-compare.py). The zlib corpus is made in the scratch folder when it is not there
# (tools/bench-corpus.py). Both programs pin their thread and write their log lines to a file there.
# Nothing else should run meanwhile: on the shared machine, hold the build lock around this.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cpp=$1; rust=$2; scratch=$3; shift 3
mkdir -p "$scratch"
[ -s "$scratch/bench-zlib.bin" ] || python -I "$here/bench-corpus.py" "$scratch/bench-zlib.bin" >/dev/null
args=(--zlib "$scratch/bench-zlib.bin" --programs "$here/../tests/unit/structure_programs_1500.txt" --scratch "$scratch" "$@")
"$cpp" "${args[@]}" > "$scratch/bench-cpp.md" 2> "$scratch/bench-cpp.log"
"$rust" bench "${args[@]}" > "$scratch/bench-rust.md" 2> "$scratch/bench-rust.log"
rm -f "$scratch/bench-cpp.log" "$scratch/bench-rust.log"
python -I "$here/bench-compare.py" "$scratch/bench-cpp.md" "$scratch/bench-rust.md" ${BENCH_BEFORE:+"$BENCH_BEFORE"} | tee "$scratch/bench.md"
