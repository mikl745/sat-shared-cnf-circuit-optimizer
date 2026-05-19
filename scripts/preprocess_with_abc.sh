#!/bin/zsh
set -euo pipefail

ROOT="/Users/mikhailgoncharov/Documents/Playground/thesis-cpp"
PLAYGROUND="/Users/mikhailgoncharov/Documents/Playground"
ABC="${ABC_BIN:-$PLAYGROUND/cirbo/build/temp.macosx-14.0-arm64-cpython-311/abc_wrapper/third_party/abc/abc}"
OUT_ROOT="$ROOT/out/experiments/preprocessed"

SUITE_NAME=""
BENCHMARKS_FILE=""
ABC_SCRIPT="${ABC_SCRIPT:-strash; dc2; drw; rewrite; refactor; resub; fraig}"

usage() {
  cat <<'EOF'
preprocess_with_abc.sh --suite-name NAME --benchmarks-file FILE
  [--abc_script "strash; dc2; ..."]
EOF
}

while [[ "$#" -gt 0 ]]; do
  case "$1" in
    --suite-name) SUITE_NAME="$2"; shift 2 ;;
    --benchmarks-file) BENCHMARKS_FILE="$2"; shift 2 ;;
    --abc_script) ABC_SCRIPT="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown arg: $1" >&2; usage >&2; exit 2 ;;
  esac
done

if [[ -z "$SUITE_NAME" || -z "$BENCHMARKS_FILE" ]]; then
  usage >&2
  exit 2
fi

if [[ ! -x "$ABC" ]]; then
  echo "ABC binary not found or not executable: $ABC" >&2
  exit 1
fi

if [[ ! -f "$BENCHMARKS_FILE" ]]; then
  echo "Benchmarks file not found: $BENCHMARKS_FILE" >&2
  exit 1
fi

OUT_DIR="$OUT_ROOT/$SUITE_NAME"
MANIFEST="$OUT_DIR/index.tsv"
mkdir -p "$OUT_DIR"

{
  echo -e "benchmark\tsource_bench\tpreprocessed_bench\tabc_script"
} > "$MANIFEST"

while IFS= read -r bench || [[ -n "$bench" ]]; do
  [[ -z "$bench" ]] && continue
  [[ "$bench" == \#* ]] && continue
  stem="$(basename "$bench" .bench)"
  out="$OUT_DIR/${stem}.abc_fast.bench"
  log="$OUT_DIR/${stem}.abc_fast.log"
  "$ABC" -c "read $bench; $ABC_SCRIPT; write $out" >"$log" 2>&1
  echo -e "${stem}\t${bench}\t${out}\t${ABC_SCRIPT}" >> "$MANIFEST"
done < "$BENCHMARKS_FILE"

echo "Wrote ABC-preprocessed suite to: $OUT_DIR"
echo "Manifest: $MANIFEST"
