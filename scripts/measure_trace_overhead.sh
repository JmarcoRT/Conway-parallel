#!/usr/bin/env bash
# Compila y ejecuta measure_trace_overhead.cpp con g++ y OpenMP.
# Uso: bash scripts/measure_trace_overhead.sh   (CXX=clang++ para otro compilador)
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/conway-trace-overhead.XXXXXX")
trap 'rm -rf -- "$work"' EXIT

compiler=${CXX:-g++}
flags=(-std=c++20 -O2 -fopenmp -Wall -Wextra -Wpedantic -Wconversion -Wshadow)

"$compiler" "${flags[@]}" -I"$root/include" \
    "$root/scripts/measure_trace_overhead.cpp" \
    "$root/src/core/game.cpp" \
    "$root/src/core/engines/sequential.cpp" \
    "$root/src/core/engines/openmp.cpp" \
    "$root/src/core/bs23.cpp" \
    "$root/src/input/input.cpp" \
    -o "$work/measure_trace_overhead"

echo "Fecha: $(date -u '+%Y-%m-%d %H:%M UTC')"
echo "Compilador: $("$compiler" --version | head -n 1)"
echo "Flags: ${flags[*]}"
echo "CPU: $(grep -m1 'model name' /proc/cpuinfo 2>/dev/null | cut -d: -f2- | sed 's/^ //' || true)"
echo "Nucleos logicos (nproc): $(nproc 2>/dev/null || echo desconocido)"
echo
"$work/measure_trace_overhead"
