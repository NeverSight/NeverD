set -eu
D=$(cd "$(dirname "$0")" && pwd)
cd ${SBF_CALLX_NEVERD:-$(cd "$(dirname "$0")/../../../.." && pwd)}
tag="$1"
git log -1 --format='%H%n%T%n%P' > "$D"/"$tag".commit
test -z "$(git status --porcelain)"
git diff --check HEAD^1 HEAD
sh "$D"/build-release.sh "$tag"
python3 -B -m unittest scripts.tests.test_sbf_corpus scripts.tests.test_sbf_artifacts scripts.tests.test_sbf_artifact_producers > "$D"/"$tag"-python.log 2>&1 || { tail -20 "$D"/"$tag"-python.log;exit 1; }
grep -E '^Ran |^OK' "$D"/"$tag"-python.log
python3 -B scripts/check_docs_i18n.py > "$D"/"$tag"-docs.log 2>&1
cat "$D"/"$tag"-docs.log
git status -sb
