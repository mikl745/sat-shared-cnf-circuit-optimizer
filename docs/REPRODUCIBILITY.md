# Reproducibility Notes

This repository is focused on reproducing the optimizer itself, not the full
set of long-running comparison campaigns.

## What Is Included

- C++ implementation of the local SAT optimizer.
- Grouped shared-CNF optimizer.
- Small exact synthesis backend.
- BENCH parser/writer and statistics tools.
- Small example circuits.
- Minimal Python wrapper for single-circuit runs.

## What Is Not Included

- Large benchmark result directories.
- Cirbo/eSLIM comparison logs.
- Generated plots and thesis build artifacts.
- Long-running campaign orchestration scripts that are not needed for a single
  optimization run.

## Recommended Validation

Keep built-in validation enabled:

```bash
--validate 1
```

For an additional external check, validate the optimized output with ABC:

```bash
abc -c "cec input.bench optimized.bench"
```

## Main Dissertation Configuration

The main tool configuration used in the final comparison was:

```text
strategy: grouped
global budget: 600 seconds
per-window local budget: 5 seconds
grouping: full groups
grouped budget mode: per-window sum
grouped budget factor: 0.5
cut size: adaptive in the full experiment; 6 is a reasonable single-run default
cut limit: 25
fanin limit: 10000
validation: enabled
```

For single-circuit use, start with the examples in the top-level README.
