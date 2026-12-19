#!/bin/sh
# Rebuild final/ from every certified evidence set present.
#   routes     route..route7, route14, route16 and route18 (route8/route9 certified nothing; route14/16 = repaired, route18 = escape search)
#   fd routes  certify_fd.py labels (frame-discipline premise; FD_LABELS overrides the default)
#   runs       realized explorer witnesses and verified concolic witnesses
#   projected  certified projected-origin routes
#   relocated  relocated closure certificates; --bounds keeps the target bounds
#   pruning    value-set exclusions (ipcp.json) and memory-summary exclusions (ipcp-strict.json, strict mode: no premise beyond the closure's)
#              range exclusions (rangedead/, no premise beyond the closure's), Formatter-option exclusions (fmtguard/, premises in REPORT.md)
#              UTF-8 invariant exclusions (utf8dead/, premise S in REPORT.md)
#              local field invariant exclusions (backiter/, premise R in REPORT.md)
#              panic-message exclusions (panicmsg/, premise N in REPORT.md)
#              constant-kind io::Error exclusions (iokind/, premise R)
#              and Debug-builder pretty branches (builderalt/, Formatter-option premises);
#              vtup/ (premise U: vtable addresses release upward only);
#              vtsplit/ (premise V) is NOT used: the premise fails on lifinity-v1/v2 traces
#   vtguard    tag-guarded vtable origins through result out-parameters (vtguard.py, vtguard_run.py; trace-checked)
#   iocustom   io::Error Debug Custom arm dead when every formatted io::Error is a constant non-Custom repr (iocustom.py; premise U)
#   fmtguard-g the Formatter-option exclusions rerun with specdead_g.py (guarded vtables, stack-argument words, parameter slot test)
#   nichedead  Result::unwrap Err arms whose Result<Vec<_>, E> niche is never written (nichedead.py; premise V, RawVec grow shapes)
#   asciienc   from_utf8 unwraps of bs58 output with ASCII alphabets (asciienc.py; premise E, encoder shapes)
#   escchar    single-char escape display in <str as Debug> (escchar.py; premise E2, shapes)
set -eu
E=$(cd "$(dirname "$0")" && pwd)
X=$E/../callx-synthetic-exec
cd "$E"
runs=$(ls "$X"/verify-realized/ledger.jsonl "$X"/verify-realized-r*/ledger.jsonl "$X"/concolic/verify-*/ledger.jsonl 2>/dev/null | tr '\n' ' ')
proj=$(ls "$X"/projection5/certified.json "$X"/projection6/certified.json "$X"/projection-r7/certified.json 2>/dev/null | tr '\n' ' ')
python3 -I build_ledger.py --labels route route3 route4 route5 route6 route7 route14 route16 route18 route19 route20 route21 route22 route23 route24 --runs $runs \
  --relocated relocated/out7 --ipcp relocated/out7/ipcp.json \
  --ipcp-ms relocated/out7/ipcp-strict.json --range-dead relocated/out7/rangedead --fmt-guard relocated/out7/fmtguard --fmt-guard-g relocated/out7/fmtguard-g --utf8-dead relocated/out7/utf8dead --local-invariant relocated/out7/backiter --panic-message relocated/out7/panicmsg --io-kind relocated/out7/iokind --result-niche relocated/out7/nichedead --ascii-encoder relocated/out7/asciienc --escape-char relocated/out7/escchar --builder-alt relocated/out7/builderalt --builder-alt-g relocated/out7/builderalt-g --vtable-upward relocated/out7/vtup --io-custom relocated/out7/iocustom --tuple-comma relocated/out7/tuplecomma --vtflow relocated/out7/vtflow-targets --vtguard relocated/out7/vtguard --absint relocated/out7/absint --fd-routes ${FD_LABELS:-fdm1 fdm1b fdm2 own1c own1bc own2c own3c own4c own5c own6c} \
  --projected $proj --bounds > ledger-latest.json
python3 -c "import json; d=json.load(open('ledger-latest.json')); print('still_open', d['still_open'], 'with_evidence', d.get('with_evidence'), 'bound_only', d.get('bound_only'), 'synthetic', d['new_synthetic'])"
