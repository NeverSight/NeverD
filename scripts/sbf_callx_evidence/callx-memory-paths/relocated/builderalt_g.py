"""builderalt.py on the spec extent fmtguard_g.py derives (out7/fmtguard-g: specdead_g's frame-cell
and tag-guarded readings), for programs whose plain fmtguard run has no spec extent. Same checks and
premises as builderalt.py plus those of fmtguard_g.py (the tag-guarded reading of result
out-parameters, vtguard.py). Writes out7/builderalt-g/<program>.json; the ledger class is
formatter_builder_guarded_unreachable.
Usage: builderalt_g.py <program>..."""
import collections, json, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(M / 'relocated'))
import builderalt  # noqa: E402


def main():
    ledger = collections.defaultdict(dict)
    for r in map(json.loads, open(M / 'final/confirmed.jsonl')):
        ledger[r['sample']][r['slot']] = r
    outd = M / 'relocated/out7/builderalt-g'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        try:
            r = builderalt.analyse(n, ledger, 'fmtguard-g', ('formatter_builder_unreachable',
                                                             'formatter_builder_guarded_unreachable'))
        except FileNotFoundError:
            r = dict(skipped='no fmtguard-g result')
        if not r.get('skipped'):
            r['premise'] = 'the Formatter-option premises with the guarded reading (fmtguard-g spec extent)'
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only; %d builders, %d dead edges' % (
            len(r['excluded']), r['bound'], len(r['builders']), len(r['dead_edges'])), flush=True)


if __name__ == '__main__':
    main()
