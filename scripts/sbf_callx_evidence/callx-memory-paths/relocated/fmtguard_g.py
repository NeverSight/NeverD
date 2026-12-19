"""fmtguard.py with specdead_g.Prover: reruns specdead.prove and fmtguard.analyse for the given
programs with the guarded vtable fallback (and the other specdead_g extensions), and writes the
results next to (not over) the plain ones:
  out7/specdead-g/<program>.json, out7/fmtguard-g/<program>.json, out7/fmtguard-g/fmt-ptr-loads-<program>.json

fmtguard.analyse reads the program's specdead result and writes its pointer-load file at fixed
paths; for the program being analysed those two paths are redirected to the -g files (reads of the
specdead result, writes of the pointer-load file). Every other file is read as it is, so the
inputs from the other programs (fmt-ptr-loads-*, fmt-typed-shapes*) are the plain ones and runs in
parallel do not disturb each other.
Usage: fmtguard_g.py <program>..."""
import json, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import specdead  # noqa: E402
import specdead_g  # noqa: E402
specdead_g.install()
import fmtguard  # noqa: E402
# Sites this class settled in an earlier ledger stay candidates of a rerun (fmtguard lists the
# bound-only and plain Formatter-option sites only), so a rebuild from its output keeps them.
for _rows in fmtguard.ledger.values():
    for _s, _r in list(_rows.items()):
        if _r['disposition'] == 'formatter_option_guarded_unreachable':
            _rows[_s] = dict(_r, disposition='relocated_closure_target_bound')

SDG = M / 'relocated/out7/specdead-g'
FGG = M / 'relocated/out7/fmtguard-g'
CUR = [None]
_read, _write = Path.read_text, Path.write_text


def _read_text(self, *a, **k):
    if CUR[0] and self.resolve() == (M / 'relocated/out7/specdead' / (CUR[0] + '.json')).resolve():
        self = SDG / (CUR[0] + '.json')
    return _read(self, *a, **k)


def _write_text(self, data, *a, **k):
    if CUR[0] and self.resolve() == (M / 'relocated/out7' / ('fmt-ptr-loads-%s.json' % CUR[0])).resolve():
        self = FGG / ('fmt-ptr-loads-%s.json' % CUR[0])
    elif CUR[0] and str(self.resolve()).startswith(str((M / 'relocated/out7').resolve()) + '/') and \
            not str(self.resolve()).startswith((str(SDG.resolve()), str(FGG.resolve()))):
        raise RuntimeError('fmtguard_g would write a plain result: %s' % self)
    return _write(self, data, *a, **k)


Path.read_text = _read_text
Path.write_text = _write_text


def main():
    SDG.mkdir(exist_ok=True)
    FGG.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        CUR[0] = None
        res = specdead.prove(n)
        (SDG / (n + '.json')).write_text(json.dumps(res, indent=1) + '\n')
        CUR[0] = n
        try:
            r = fmtguard.analyse(n)
        except FileNotFoundError:
            r = dict(skipped='no specdead result')
        finally:
            CUR[0] = None
        (FGG / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, [(x['write'], 'wp' if x.get('wp_implied') else ('known' if x.get('tables_known') else '-'), x.get('reason')) for x in res],
              r.get('skipped') or ('excluded %d of %d bound-only; %d dead edges, %d option loads' %
                                   (len(r['excluded']), r['bound'], len(r['dead_edges']), r['option_loads'])), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
