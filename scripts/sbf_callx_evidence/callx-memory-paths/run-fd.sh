#!/bin/sh
# Full original-budget batch with the merged frame-discipline worker (#3068): both modes,
# all three CALLX kinds. Explorer processes are paused while it runs so they
# do not consume the 60-second request budgets.
set -eu
E=$(cd "$(dirname "$0")" && pwd)
Q=${SBF_CALLX_NEVERD:-$(cd "$(dirname "$0")/../../../.." && pwd)}
CACHE=${SBF_CORPUS_ASSETS:-$(cd "$(dirname "$0")/../../../.." && pwd)/build-sbf-corpus-planning/assets}
OUT="$E/run-fd"
cd "$Q"
test "$(shasum -a 256 build-callx/bin/neverd-sbf-corpus | cut -c1-64)" = "$(cut -c1-64 "$E/merged-fd.worker")"
pids=$( (pgrep -f 'sbf-explore'; pgrep -f 'escape_repair.py') || true)
[ -n "$pids" ] && kill -STOP $pids
trap '[ -n "$pids" ] && kill -CONT $pids' EXIT
run_mode() {
  mode="$1"; shift
  python3 -B scripts/run_sbf_corpus.py --cache "$CACHE" --worker build-callx/bin/neverd-sbf-corpus --output "$OUT/$mode" --kinds callx-entry-closure callx-contexts callx-relocated-closure --timeout 60 --memory-bytes 8589934592 --jobs 2 --scratch-flow-bytes 8388608 --retain-sources "$@" > "$OUT/$mode.log" 2>&1
}
mkdir -p "$OUT"
run_mode default
run_mode conditional --assume-valid-contiguous-input --assume-zero-heap-word --assume-never-returning-syscalls
python3 -B scripts/summarize_sbf_corpus.py --callx-contracts --before "$OUT/default/report.json" --after "$OUT/conditional/report.json" --output "$OUT/coverage.md"
echo done
