set -eu
cd "$(dirname "$0")"
label="$1";shift
while ! test -f "$label"-ctest.log || ! grep -q '100% tests passed, 0 tests failed' "$label"-ctest.log; do
  if test -f "$label"-ctest.log && grep -q -E 'The following tests FAILED|No tests were found' "$label"-ctest.log;then exit 1;fi
  if grep -q -E 'FAILED:|ninja: build stopped' "$label"-build.log;then exit 1;fi
  sleep 5
done
for step in "$@";do
   out="$label-$step.log"
   if test -e "$out";then echo "log exists: $out";exit 2;fi
   python3 -Bu certification.py "$step" "$label" > "$out" 2>&1 || { tail -24 "$out";exit 1; }
   tail -2 "$out"|cut -c1-390
done
