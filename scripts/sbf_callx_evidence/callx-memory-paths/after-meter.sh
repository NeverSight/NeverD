set -eu
cd "$E"
test ! -e meter.worker
while ! grep -q 'Linking CXX executable bin/neverd-sbf-corpus' meter-build.log; do
  if grep -Eq 'FAILED:|ninja: build stopped|^Error:|fatal error:' meter-build.log; then tail -8 meter-build.log; exit 1; fi
  sleep 15
done
bin="$Q"/build-callx/bin/neverd-sbf-corpus
shasum -a 256 "$bin" >meter.worker
if cmp -s "$bin" baseline-worker; then exit 2;fi
for name in SBFCallXPath SBFCallXContextFlow; do
 cmp "$name.meter" "$Q"/lib/sbf/analysis/"$name.cpp"
 cp original/"$name.cpp" "$Q"/lib/sbf/analysis/
done
git -C "$Q" status -sb
python3 -Bu measure.py >meter.log 2>&1 || { tail -14 meter.log;exit 1; }
python3 -Bu compare.py >compare.log 2>&1 || { tail -14 compare.log;exit 1; }
cat meter.log;head -9 compare.log;tail -4 lifinity.meter
