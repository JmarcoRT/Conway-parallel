#!/usr/bin/env bash
# Compila y corre game_engine_tests con g++, sin CMake ni MPI.
# Uso: bash tests/run_game_engine_tests.sh
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/conway-game-engine.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
compiler=${CXX:-g++}
flags=(-std=c++20 -O2 -fopenmp -Wall -Wextra -Wpedantic -Wconversion -Wshadow)

"$compiler" "${flags[@]}" -I"$root/include" \
    "$root/tests/game_engine_tests.cpp" \
    "$root/src/core/game.cpp" \
    "$root/src/core/engines/sequential.cpp" \
    "$root/src/core/engines/openmp.cpp" \
    "$root/src/core/bs23.cpp" \
    "$root/src/input/input.cpp" \
    -o "$work/game_engine_tests"

"$work/game_engine_tests" "$root"
