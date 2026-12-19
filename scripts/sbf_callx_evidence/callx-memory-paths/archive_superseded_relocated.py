"""Cold-archive superseded relocated-closure batches and certificates.

Small files (reports, receipts, logs, certificates) go into a zstd tar. Each
large output that is byte-identical to a file kept in the final batch
run-relocated/ is recorded in the index with its hash and the kept path
instead of being stored twice. The archive is decompressed into a fresh
directory and every stored member and every referenced kept file is hashed
before any original is removed.
"""
import hashlib, json, shutil, subprocess, sys, tempfile
from pathlib import Path

E = Path(__file__).resolve().parent
SOURCES = [Path(x) for x in sys.argv[1:]]           # relative to E
LARGE = 1 << 20


def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


kept = {}
for p in (E / 'run-relocated').rglob('*'):
    if p.is_file() and p.stat().st_size >= LARGE:
        kept.setdefault(sha(p), str(p.relative_to(E)))
stored, referenced = {}, {}
for src in SOURCES:
    for p in sorted((E / src).rglob('*')) if (E / src).is_dir() else [E / src]:
        if not p.is_file():
            continue
        rel, digest, size = str(p.relative_to(E)), sha(p), p.stat().st_size
        if size >= LARGE and digest in kept:
            referenced[rel] = {'sha256': digest, 'size': size, 'identical_to': kept[digest]}
        else:
            stored[rel] = {'sha256': digest, 'size': size}
name = 'superseded-relocated-batches'
archive = E / (name + '.tar.zst')
with tempfile.TemporaryDirectory() as tmp:
    listing = Path(tmp) / 'members'
    listing.write_text('\n'.join(stored) + '\n')
    subprocess.run(['tar', '-cf', str(Path(tmp) / 'a.tar'), '-T', str(listing)], check=True, cwd=E)
    subprocess.run(['zstd', '-q', '-T0', '-10', '-f', str(Path(tmp) / 'a.tar'), '-o', str(archive)], check=True)
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run(['sh', '-c', f'zstd -dc "{archive}" | tar -xf - -C "{tmp}"'], check=True)
    for rel, info in stored.items():
        assert sha(Path(tmp) / rel) == info['sha256'], rel
for rel, info in referenced.items():
    assert sha(E / info['identical_to']) == info['sha256'], rel
index = {'archive': archive.name, 'archive_sha256': sha(archive), 'stored_members': len(stored),
         'stored_bytes': sum(v['size'] for v in stored.values()),
         'referenced_members': len(referenced),
         'referenced_bytes': sum(v['size'] for v in referenced.values()),
         'verified_decompressed': True,
         'restore': 'zstd -dc %s | tar -xf - ; then copy each referenced file from identical_to' % archive.name,
         'sources': [str(s) for s in SOURCES], 'stored': stored, 'referenced': referenced}
(E / (name + '.index.json')).write_text(json.dumps(index, indent=1) + '\n')
for src in SOURCES:
    target = E / src
    shutil.rmtree(target) if target.is_dir() else target.unlink()
print(json.dumps({k: index[k] for k in ('archive_sha256', 'stored_members', 'stored_bytes',
                                         'referenced_members', 'referenced_bytes')}))
