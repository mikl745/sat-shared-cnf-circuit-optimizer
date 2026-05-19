# SAT Circuit Optimizer

This repository contains the implementation used in the dissertation
**A Tool for Iterative Boolean Circuit Optimization Using SAT-Based Local Improvements**.

The tool optimizes combinational Boolean circuits in BENCH format.  It enumerates
local subcircuits, asks a SAT solver whether a smaller equivalent replacement
exists, validates accepted rewrites, and writes an optimized BENCH circuit.

The repository intentionally contains only the optimizer, examples, and minimal
helper scripts. Large experimental logs and comparison campaigns are not part of
the main repository.

## Main Features

- **Iterative local optimization.** The tool repeatedly searches for smaller
  equivalent replacements for local subcircuits.
- **Exact SAT synthesis.** Local replacements are synthesized in the full
  two-input basis: each internal gate may implement any Boolean function of two
  variables.
- **Grouped shared-CNF mode.** Structurally similar synthesis tasks with the
  same number of inputs, outputs, and target gates can be solved together using
  one shared structural CNF and selector-guarded output blocks.
- **Per-window mode.** Local synthesis tasks can also be solved independently,
  which is useful as a baseline and for small tests.
- **BENCH input and output.** The optimizer reads a `.bench` circuit and writes
  an optimized `.bench` circuit.
- **Built-in SAT equivalence validation.** By default, optimized circuits are
  checked for functional equivalence before being accepted.
- **Utility executables.** The build also provides circuit statistics, window
  enumeration, grouped-synthesis probing, and truth-table synthesis utilities.

## Repository Layout

```text
include/thesis/       C++ headers
src/                  C++ implementation and command-line entry points
scripts/              lightweight helper scripts
examples/             small BENCH examples
docs/                 short reproducibility notes
```

## Dependencies

Required:

- CMake 3.20 or newer
- C++17 compiler
- Python 3.10 or newer for wrapper scripts
- [mockturtle](https://github.com/lsils/mockturtle)
- [Kissat](https://github.com/arminbiere/kissat)

Optional:

- ABC executable, only if you want `scripts/optimize_bench.py` to preprocess
  circuits with ABC. Set `ABC_BIN=/path/to/abc`, or put `abc` on `PATH`.

## Build

The simplest setup is:

```bash
git clone <repo-url> sat-circuit-optimizer
cd sat-circuit-optimizer

./scripts/setup_deps.sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

If dependencies are already installed, pass them explicitly:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DMOCKTURTLE_ROOT=/path/to/mockturtle \
  -DKISSAT_ROOT=/path/to/kissat \
  -DKISSAT_LIBRARY=/path/to/kissat/build/libkissat.a
cmake --build build -j
```

## Quick Start

Print circuit statistics:

```bash
./build/thesis_stats examples/ex50.bench
```

Run the basic iterative optimizer:

```bash
mkdir -p out
./build/thesis_opt \
  --in examples/ex50.bench \
  --out out/ex50.opt.bench \
  --profile hard \
  --global_time_limit_sec 60 \
  --validate 1
```

Compare before and after:

```bash
./build/thesis_stats examples/ex50.bench out/ex50.opt.bench
```

## Grouped Shared-CNF Example

The grouped mode tries compatible local synthesis tasks together.  This example
uses full groups (`--max_windows_per_chunk 0`) and a grouped budget factor of
`0.5`, which was the main dissertation configuration.

```bash
mkdir -p out
./build/thesis_grouped_scan \
  --in examples/ex50.bench \
  --out out/ex50.grouped.bench \
  --total_time_limit_ms 60000 \
  --per_group_time_limit_ms 60000 \
  --per_window_budget_ms 5000 \
  --grouped_budget_factor 0.5 \
  --max_windows_per_chunk 0 \
  --cut_size 6 \
  --cut_limit 25 \
  --fanin_limit 10000 \
  --max_cost 10 \
  --stop_on_first_sat 1 \
  --validate 1
```

## Python Wrapper Example

The wrapper can run preprocessing, per-window mode, grouped mode, or a hybrid
sequence.  ABC preprocessing is optional.

Without ABC preprocessing:

```bash
python3 scripts/optimize_bench.py \
  --in examples/mul4_aig.bench \
  --out out/mul4.optimized.bench \
  --strategy grouped \
  --time_budget_sec 120 \
  --per_window_local_sec 5 \
  --grouped_per_group_sec 120 \
  --grouped_max_windows_per_chunk 0 \
  --grouped_budget_mode per_window_sum \
  --grouped_budget_factor 0.5 \
  --abc_preprocess 0 \
  --validate 1
```

With ABC preprocessing:

```bash
ABC_BIN=/path/to/abc python3 scripts/optimize_bench.py \
  --in examples/mul4_aig.bench \
  --out out/mul4.optimized.bench \
  --strategy grouped \
  --time_budget_sec 120 \
  --abc_preprocess 1 \
  --validate 1
```

## Useful Executables

- `thesis_opt`: per-window iterative SAT local optimizer.
- `thesis_grouped_scan`: grouped shared-CNF local optimizer.
- `thesis_stats`: BENCH statistics and before/after comparison.
- `thesis_windows`: window enumeration diagnostics.
- `thesis_grouped_probe`: grouped synthesis probe for a fixed block.
- `thesis_tt_synth`: exact synthesis from truth tables.

## Notes on Reproducibility

The main dissertation comparison used a larger experiment harness and archived
logs outside this repository.  This repository is meant to reproduce the core
functionality: optimizing a BENCH circuit using the implemented SAT-based local
rewriting algorithms.

For a clean run, use the same input circuit, the same command-line parameters,
and keep validation enabled. The optimizer works at the Boolean logic level and
uses the dissertation cost model: non-input cost gates are counted, while NOT
and BUF gates are treated as free.
