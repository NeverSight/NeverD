set -eu
V=$(cd "$(dirname "$0")" && pwd)
cd ${SBF_CALLX_NEVERD:-$(cd "$(dirname "$0")/../../../.." && pwd)}
name="$1"
test -z "$(git status --porcelain)"
test "$(git rev-parse HEAD)" = "$(head -1 "$V"/"$name".commit)"
test "$(git rev-parse HEAD^{tree})" = "$(sed -n '2p' "$V"/"$name".commit)"
python3 -B scripts/build.py build-callx --target neverd-sbf-corpus NeverDSBFAnalyzerTests NeverDSBFProgramImageTests NeverDSBFISAConformanceTests NeverDSBFSemanticTests NeverDSBFSolanaModelTests --parallel 8 >"$V"/"$name"-build.log 2>&1 || { tail -12 "$V"/"$name"-build.log;exit 1; }
tail -4 "$V"/"$name"-build.log;git status -sb
shasum -a 256 build-callx/bin/neverd-sbf-corpus |tee "$V"/"$name".worker
test -z "$(git status --porcelain)"
NEVERD_RUN_SBF_PROTOCOL_CEILING_SCALE=1 ctest --test-dir build-callx -C Release -L '^(NeverDSBFAnalyzerTests|NeverDSBFProgramImageTests|NeverDSBFISAConformanceTests|NeverDSBFSemanticTests|NeverDSBFSolanaModelTests)$' -j 4 --output-on-failure >"$V"/"$name"-ctest.log 2>&1 || { tail -12 "$V"/"$name"-ctest.log;exit 1; }; tail -12 "$V"/"$name"-ctest.log
