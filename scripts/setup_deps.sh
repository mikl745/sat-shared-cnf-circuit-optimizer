#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEPS_DIR="${ROOT}/deps"

mkdir -p "${DEPS_DIR}"

if [[ ! -d "${DEPS_DIR}/mockturtle" ]]; then
  git clone --depth 1 https://github.com/lsils/mockturtle.git "${DEPS_DIR}/mockturtle"
fi

if [[ ! -d "${DEPS_DIR}/kissat" ]]; then
  git clone --depth 1 https://github.com/arminbiere/kissat.git "${DEPS_DIR}/kissat"
fi

if [[ ! -f "${DEPS_DIR}/kissat/build/libkissat.a" ]]; then
  (
    cd "${DEPS_DIR}/kissat"
    ./configure
    make -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"
  )
fi

echo "Dependencies are ready:"
echo "  mockturtle: ${DEPS_DIR}/mockturtle"
echo "  kissat:     ${DEPS_DIR}/kissat"
