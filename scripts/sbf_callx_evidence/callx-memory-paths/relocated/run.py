"""Run callx-relocated-closure over every frozen corpus artifact."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import hashlib, json, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

Q = Path(_SBF_NEVERD)
sys.path.insert(0, str(Q / 'scripts'))
from sbf_corpus_common import DEFAULT_MANIFEST, LIMITS, load_manifest  # noqa: E402

CACHE = Path(_SBF_ASSETS)
WORKER = Q / 'build-callx/bin/neverd-sbf-corpus'
OUT = Path(sys.argv[1])
manifest = load_manifest(DEFAULT_MANIFEST)
OUT.mkdir(parents=True, exist_ok=True)


def run(row):
    dest = OUT / (row['name'] + '.json')
    command = [str(WORKER), str(CACHE / row['file']), '--kind=callx-relocated-closure',
               '--loader=' + row['loader'], '--cluster=' + manifest['profile']['cluster'],
               '--max-input-bytes=' + str(LIMITS.max_file_bytes),
               '--max-output-bytes=' + str(LIMITS.max_output_bytes), '--output=' + str(dest)]
    if manifest['profile']['slot'] is not None:
        command.append('--slot=' + str(manifest['profile']['slot']))
    start = time.monotonic()
    done = subprocess.run(command, capture_output=True, text=True, timeout=600)
    return {'name': row['name'], 'sha256': row['sha256'], 'exit': done.returncode,
            'seconds': round(time.monotonic() - start, 3), 'stderr': done.stderr[-2000:]}


with ThreadPoolExecutor(4) as pool:
    rows = list(pool.map(run, manifest['artifacts']))
worker = hashlib.sha256(WORKER.read_bytes()).hexdigest()
(OUT / 'runs.json').write_text(json.dumps({'worker_sha256': worker, 'runs': rows}, indent=1) + '\n')
print(worker, sum(r['exit'] == 0 for r in rows), '/', len(rows), 'max', max(r['seconds'] for r in rows))
