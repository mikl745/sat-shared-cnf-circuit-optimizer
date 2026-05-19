#!/usr/bin/env python3
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("THESIS_BUILD_DIR", ROOT / "build")).resolve()
THESIS_STATS = BUILD / "thesis_stats"
ABC_BIN = Path(os.environ["ABC_BIN"]).resolve() if "ABC_BIN" in os.environ else None
DEFAULT_ABC_SCRIPT = "strash; dc2; drw; rewrite; refactor; resub; fraig"


def run_checked(cmd: list[str], timeout_sec: int, log_path: Path | None = None) -> subprocess.CompletedProcess[str]:
    started = time.monotonic()
    try:
        cp = subprocess.run(
            cmd,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout_sec,
            check=False,
        )
    except subprocess.TimeoutExpired as ex:
        output = ex.stdout or ""
        if isinstance(output, bytes):
            output = output.decode("utf-8", errors="replace")
        if log_path is not None:
            log_path.write_text(output + "\n[TIMEOUT]\n", encoding="utf-8")
        raise
    if log_path is not None:
        log_path.write_text(cp.stdout, encoding="utf-8")
    cp.elapsed_sec = time.monotonic() - started  # type: ignore[attr-defined]
    return cp


def preprocess_with_abc(src: Path, dst: Path, abc_script: str, timeout_sec: int) -> None:
    abc_bin = ABC_BIN
    if abc_bin is None:
        found = shutil.which("abc")
        if found is not None:
            abc_bin = Path(found)
    if abc_bin is None or not abc_bin.exists():
        raise FileNotFoundError(
            "ABC binary not found. Set ABC_BIN=/path/to/abc or put abc on PATH, "
            "or run with --abc_preprocess 0."
        )
    cmd = [str(abc_bin), "-c", f"read {src}; {abc_script}; write {dst}"]
    cp = run_checked(cmd, timeout_sec)
    if cp.returncode != 0 or not dst.exists():
        raise RuntimeError(f"ABC preprocessing failed for {src}\n{cp.stdout}")


def parse_stats(bench: Path) -> dict[str, int]:
    cp = subprocess.run(
        [str(THESIS_STATS), str(bench)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        check=False,
    )
    if cp.returncode != 0:
        raise RuntimeError(f"thesis_stats failed for {bench}\n{cp.stdout}")
    patterns = {
        "cost": re.compile(r"^\s*Cost:\s+(\d+)\s*$"),
        "depth": re.compile(r"^\s*Depth:\s+(\d+)\s*$"),
    }
    stats: dict[str, int] = {}
    for line in cp.stdout.splitlines():
        for key, pattern in patterns.items():
            match = pattern.match(line)
            if match:
                stats[key] = int(match.group(1))
    if "cost" not in stats:
        raise RuntimeError(f"Could not parse cost for {bench}\n{cp.stdout}")
    return stats


def init_replacement_trace(path: Path | None) -> None:
    if path is None:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        "elapsed_ms\titeration\tstrategy\told_cost\tnew_cost\tdelta\toutput_bench\n",
        encoding="utf-8",
    )


def append_replacement_trace(
    path: Path | None,
    *,
    elapsed_sec: float,
    iteration: int,
    strategy: str,
    old_cost: int,
    new_cost: int,
    output_bench: Path,
) -> None:
    if path is None:
        return
    with path.open("a", encoding="utf-8") as f:
        f.write(
            f"{int(round(elapsed_sec * 1000))}\t{iteration}\t{strategy}\t"
            f"{old_cost}\t{new_cost}\t{old_cost - new_cost}\t{output_bench}\n"
        )


def parse_result(output: str, strategy: str) -> tuple[bool, str]:
    if strategy == "grouped":
        improved = "applied_replacement: yes" in output
        return improved, "grouped"
    improved = "Result: improved" in output
    return improved, "per_window"


def choose_auto_strategy(only_inputs: int | None, only_outputs: int | None, exact_cost: int | None) -> str:
    if only_inputs is not None and only_outputs is not None and exact_cost is not None:
        if only_inputs >= 5 and only_outputs >= 3 and exact_cost >= 5:
            return "grouped"
    return "per_window"


def build_per_window_cmd(src: Path, out: Path, args: argparse.Namespace, global_sec: int, local_sec: int) -> list[str]:
    cmd = [
        str(BUILD / "thesis_opt"),
        "--in",
        str(src),
        "--out",
        str(out),
        "--passes",
        "1",
        "--time_limit_sec",
        str(local_sec),
        "--global_time_limit_sec",
        str(global_sec),
        "--validate",
        "1" if args.validate else "0",
    ]
    if args.profile:
        cmd.extend(["--profile", args.profile])
    cmd.extend(
        [
            "--cut_size",
            str(args.cut_size),
            "--cut_limit",
            str(args.cut_limit),
            "--fanin_limit",
            str(args.fanin_limit),
            "--max_subckt_size",
            str(args.max_subckt_size),
        ]
    )
    if args.only_inputs is not None or args.only_outputs is not None or args.exact_cost is not None:
        cmd.extend(["--skip_whole_network", "1"])
    if args.only_inputs is not None:
        cmd.extend(["--only_window_inputs", str(args.only_inputs)])
    if args.only_outputs is not None:
        cmd.extend(["--only_window_outputs", str(args.only_outputs)])
    if args.exact_cost is not None:
        cmd.extend(["--only_window_cost", str(args.exact_cost)])
    return cmd


def build_grouped_cmd(src: Path, out: Path, args: argparse.Namespace, total_sec: int, per_group_sec: int) -> list[str]:
    cmd = [
        str(BUILD / "thesis_grouped_scan"),
        "--in",
        str(src),
        "--out",
        str(out),
        "--total_time_limit_ms",
        str(total_sec * 1000),
        "--per_group_time_limit_ms",
        str(per_group_sec * 1000),
        "--stop_on_first_sat",
        "1",
        "--validate",
        "1" if args.validate else "0",
        "--cut_size",
        str(args.cut_size),
        "--cut_limit",
        str(args.cut_limit),
        "--fanin_limit",
        str(args.fanin_limit),
    ]
    if args.only_inputs is not None:
        cmd.extend(["--only_inputs", str(args.only_inputs)])
    if args.only_outputs is not None:
        cmd.extend(["--only_outputs", str(args.only_outputs)])
    if args.exact_cost is not None:
        cmd.extend(["--exact_cost", str(args.exact_cost)])
    effective_max_cost = args.max_cost if args.max_cost is not None else args.max_subckt_size
    if effective_max_cost is not None:
        cmd.extend(["--max_cost", str(effective_max_cost)])
    if args.grouped_max_windows_per_chunk > 0:
        cmd.extend(["--max_windows_per_chunk", str(args.grouped_max_windows_per_chunk)])
    if args.grouped_budget_mode == "per_window_sum":
        cmd.extend(
            [
                "--per_window_budget_ms",
                str(args.per_window_local_sec * 1000),
                "--grouped_budget_factor",
                str(args.grouped_budget_factor),
            ]
        )
    return cmd


def main() -> int:
    parser = argparse.ArgumentParser(description="Simple wrapper around thesis-cpp optimization tools")
    parser.add_argument("--in", dest="in_path", required=True)
    parser.add_argument("--out", dest="out_path", required=True)
    parser.add_argument("--strategy", choices=["per_window", "grouped", "hybrid", "auto"], default="auto")
    parser.add_argument("--time_budget_sec", type=int, default=600)
    parser.add_argument("--passes", type=int, default=100)
    parser.add_argument("--per_window_local_sec", type=int, default=5)
    parser.add_argument("--grouped_per_group_sec", type=int, default=600)
    parser.add_argument("--grouped_max_windows_per_chunk", type=int, default=0)
    parser.add_argument("--grouped_budget_mode", choices=["fixed", "per_window_sum"], default="fixed")
    parser.add_argument("--grouped_budget_factor", type=float, default=1.0)
    parser.add_argument("--profile", choices=["easy", "medium", "hard"], default=None)
    parser.add_argument("--validate", type=int, default=1)
    parser.add_argument("--abc_preprocess", type=int, default=1)
    parser.add_argument("--abc_script", default=DEFAULT_ABC_SCRIPT)
    parser.add_argument("--cut_size", type=int, default=6)
    parser.add_argument("--cut_limit", type=int, default=25)
    parser.add_argument("--fanin_limit", type=int, default=10000)
    parser.add_argument("--max_subckt_size", type=int, default=10)
    parser.add_argument("--only_inputs", type=int, default=None)
    parser.add_argument("--only_outputs", type=int, default=None)
    parser.add_argument("--exact_cost", type=int, default=None)
    parser.add_argument("--max_cost", type=int, default=None)
    parser.add_argument("--keep_temps", type=int, default=0)
    parser.add_argument("--replacement_trace_tsv", type=Path, default=None)
    args = parser.parse_args()

    src = Path(args.in_path).resolve()
    out = Path(args.out_path).resolve()
    out.parent.mkdir(parents=True, exist_ok=True)

    strategy = args.strategy
    if strategy == "auto":
        strategy = choose_auto_strategy(args.only_inputs, args.only_outputs, args.exact_cost)
    init_replacement_trace(args.replacement_trace_tsv)

    with tempfile.TemporaryDirectory(prefix="thesis-opt-") as tmpdir_str:
        tmpdir = Path(tmpdir_str)
        work_in = src
        if args.abc_preprocess:
            preprocessed = tmpdir / f"{src.stem}.abc_fast.bench"
            preprocess_with_abc(src, preprocessed, args.abc_script, timeout_sec=max(60, args.time_budget_sec))
            work_in = preprocessed

        def run_one(run_strategy: str, run_in: Path, run_out: Path, budget_sec: int, iteration: int) -> tuple[bool, str, float]:
            log_path = tmpdir / f"{run_strategy}.iter{iteration}.log"
            hard_timeout = max(1, budget_sec + 2)
            try:
                if run_strategy == "per_window":
                    cmd = build_per_window_cmd(run_in, run_out, args, global_sec=budget_sec, local_sec=args.per_window_local_sec)
                    cp = run_checked(cmd, timeout_sec=hard_timeout, log_path=log_path)
                else:
                    cmd = build_grouped_cmd(run_in, run_out, args, total_sec=budget_sec, per_group_sec=min(args.grouped_per_group_sec, budget_sec))
                    cp = run_checked(cmd, timeout_sec=hard_timeout, log_path=log_path)
            except subprocess.TimeoutExpired:
                output = log_path.read_text(encoding="utf-8") if log_path.exists() else "[TIMEOUT]\n"
                return False, output, float(hard_timeout)
            improved, _ = parse_result(cp.stdout, run_strategy)
            return improved, cp.stdout, cp.elapsed_sec  # type: ignore[attr-defined]

        current = work_in
        current_cost = parse_stats(current)["cost"]
        total_elapsed = 0.0
        total_improvements = 0
        last_winner = "none"

        for iteration in range(1, max(1, args.passes) + 1):
            remaining_budget = args.time_budget_sec - int(total_elapsed)
            if remaining_budget <= 0:
                break

            if strategy in {"per_window", "grouped"}:
                iter_out = tmpdir / f"{src.stem}.{strategy}.iter{iteration}.bench"
                improved, output, elapsed = run_one(strategy, current, iter_out, remaining_budget, iteration)
                total_elapsed += elapsed
                print(output, end="" if output.endswith("\n") else "\n")
                if improved and iter_out.exists():
                    new_cost = parse_stats(iter_out)["cost"]
                    append_replacement_trace(
                        args.replacement_trace_tsv,
                        elapsed_sec=total_elapsed,
                        iteration=iteration,
                        strategy=strategy,
                        old_cost=current_cost,
                        new_cost=new_cost,
                        output_bench=iter_out,
                    )
                    current = iter_out
                    current_cost = new_cost
                    total_improvements += 1
                    last_winner = strategy
                    print(
                        f"Wrapper iteration {iteration}: strategy={strategy} improved=yes "
                        f"elapsed_sec={elapsed:.2f} remaining_sec={max(0, args.time_budget_sec - int(total_elapsed))}"
                    )
                    continue
                print(
                    f"Wrapper iteration {iteration}: strategy={strategy} improved=no "
                    f"elapsed_sec={elapsed:.2f} remaining_sec={max(0, args.time_budget_sec - int(total_elapsed))}"
                )
                break

            per_window_budget = max(1, remaining_budget // 2)
            per_window_out = tmpdir / f"{src.stem}.per_window.iter{iteration}.bench"
            improved, output, elapsed = run_one("per_window", current, per_window_out, per_window_budget, iteration)
            total_elapsed += elapsed
            print(output, end="" if output.endswith("\n") else "\n")
            if improved and per_window_out.exists():
                new_cost = parse_stats(per_window_out)["cost"]
                append_replacement_trace(
                    args.replacement_trace_tsv,
                    elapsed_sec=total_elapsed,
                    iteration=iteration,
                    strategy="per_window",
                    old_cost=current_cost,
                    new_cost=new_cost,
                    output_bench=per_window_out,
                )
                current = per_window_out
                current_cost = new_cost
                total_improvements += 1
                last_winner = "per_window"
                print(
                    f"Wrapper iteration {iteration}: strategy=hybrid winner=per_window improved=yes "
                    f"elapsed_sec={elapsed:.2f} remaining_sec={max(0, args.time_budget_sec - int(total_elapsed))}"
                )
                continue

            remaining_budget = args.time_budget_sec - int(total_elapsed)
            if remaining_budget <= 0:
                print(
                    f"Wrapper iteration {iteration}: strategy=hybrid winner=none improved=no "
                    f"elapsed_sec={elapsed:.2f} remaining_sec=0"
                )
                break

            grouped_budget = remaining_budget
            grouped_out = tmpdir / f"{src.stem}.grouped.iter{iteration}.bench"
            improved2, output2, elapsed2 = run_one("grouped", current, grouped_out, grouped_budget, iteration)
            total_elapsed += elapsed2
            print(output2, end="" if output2.endswith("\n") else "\n")
            if improved2 and grouped_out.exists():
                new_cost = parse_stats(grouped_out)["cost"]
                append_replacement_trace(
                    args.replacement_trace_tsv,
                    elapsed_sec=total_elapsed,
                    iteration=iteration,
                    strategy="grouped",
                    old_cost=current_cost,
                    new_cost=new_cost,
                    output_bench=grouped_out,
                )
                current = grouped_out
                current_cost = new_cost
                total_improvements += 1
                last_winner = "grouped"
                print(
                    f"Wrapper iteration {iteration}: strategy=hybrid winner=grouped improved=yes "
                    f"elapsed_sec={elapsed + elapsed2:.2f} remaining_sec={max(0, args.time_budget_sec - int(total_elapsed))}"
                )
                continue

            print(
                f"Wrapper iteration {iteration}: strategy=hybrid winner=none improved=no "
                f"elapsed_sec={elapsed + elapsed2:.2f} remaining_sec={max(0, args.time_budget_sec - int(total_elapsed))}"
            )
            break

        shutil.copyfile(current, out)
        print(
            f"Wrapper summary: strategy={strategy} improvements={total_improvements} "
            f"last_winner={last_winner} elapsed_sec={total_elapsed:.2f}"
        )

        if args.keep_temps:
            keep_dir = ROOT / "out" / "user_runs" / f"{src.stem}_{int(time.time())}"
            keep_dir.mkdir(parents=True, exist_ok=True)
            for item in tmpdir.iterdir():
                shutil.copy2(item, keep_dir / item.name)
            print(f"Kept temp files in: {keep_dir}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
