"""Cold-archive the fixtures of finished concolic rounds.

For each round directory: write <round>-fixtures.tar.zst and an index of
every fixture's path, size and SHA-256; extract the archive into a scratch
directory and check every hash; then delete the originals except fixtures on
the lineage of a verified witness (verify-*/ledger.jsonl), which the ledger
references and verify_hits.py re-walks. Prints what it removed."""
import hashlib, json, os, shutil, subprocess, sys, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
X = HERE.parent
rounds = sys.argv[1:]


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


keep = set()
for led in HERE.glob('verify-*/ledger.jsonl'):
    for line in open(led):
        w = json.loads(line)
        f = Path(w['fixture'])
        f = f if f.is_absolute() else X / f
        while True:
            keep.add(str(f.resolve()))
            doc = json.loads(f.read_text())
            parent = doc.get('derived', {}).get('parent')
            if not parent:
                break
            f = Path(parent)

for r in rounds:
    root = HERE / r
    files = sorted(p for p in root.glob('*/fixtures/*.json'))
    index = {str(p.relative_to(HERE)): dict(size=p.stat().st_size, sha256=sha(p)) for p in files}
    archive = HERE / (r + '-fixtures.tar.zst')
    listfile = HERE / (r + '-fixtures.list')
    listfile.write_text(''.join(k + '\n' for k in index))
    subprocess.run(['tar', '--zstd', '-cf', str(archive), '-C', str(HERE), '-T', str(listfile)], check=True)
    with tempfile.TemporaryDirectory(dir=str(HERE)) as tmp:
        subprocess.run(['tar', '--zstd', '-xf', str(archive), '-C', tmp], check=True)
        bad = [k for k, v in index.items() if sha(Path(tmp) / k) != v['sha256']]
    if bad:
        raise SystemExit('%s: %d fixtures do not match after extraction' % (r, len(bad)))
    (HERE / (r + '-fixtures.index.json')).write_text(json.dumps(dict(
        archive=archive.name, archive_sha256=sha(archive), files=len(index), verified='every file extracted and re-hashed',
        kept_in_place=sorted(k for k in index if str((HERE / k).resolve()) in keep), index=index), indent=1) + '\n')
    removed = 0
    for p in files:
        if str(p.resolve()) not in keep:
            removed += p.stat().st_size
            p.unlink()
    listfile.unlink()
    print(r, 'archived', len(index), 'fixtures', archive.stat().st_size // (1 << 20), 'MiB; removed', removed // (1 << 20), 'MiB',
          flush=True)
