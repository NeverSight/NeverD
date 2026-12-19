"""Write each selected group once, then verify every member from the compressed stream."""
from common import *
def allfiles(folder):
    return [f for f in folder.rglob('*') if f.is_file() and not f.is_symlink()]
def members(group):
    if group=='bank-captures':
        return allfiles(h/'transactions')+allfiles(h/'pilots')
    if group=='worker-results':
        return allfiles(h/'validated')+allfiles(h/'path-checks')
    if group=='static-outputs':
        return [f for d in [h/'static-final',h/'entry-default-all72',h/'entry-conditional-all72',h/'focus'] for f in d.rglob('output.*.json')]
    if group=='intermediate-analysis':
        return allfiles(h/'summaries')+allfiles(h/'observed-args')+[h/f for f in ('generic-expression-sites.json','original-entry-default.json','original-entry-conditional.json')]
    if group=='replay-sources':
        src=list(h.glob('*.py'))+list(h.glob('*.rs'))
        for directory in ['whirl-source','public-config','public-pools']:
            src+=allfiles(h/directory)
        keep=['kit/Cargo.lock','kit/Cargo.toml','kit/test-kit/Cargo.toml','kit/test-kit/src/lib.rs','kit/test-kit/src/lifecycle.rs',
              'saros-ref/src/constants/saros-default.js','saros-ref/src/swap/sarosSwapIntructions.js']
        for name in ('kit','saros-ref','saber-ref','phoenix-ref','phoenix-sdk','manifest-ref','jup-impl'):
            src.extend(f for f in (h/name).glob('LICENSE*') if f.is_file())
        return src+[h/f for f in keep]+[h/'fixture-provenance.json']
    raise ValueError(group)
def package(group):
    archive=h/(group+'.tar.gz');idx=h/(group+'.index.json')
    if not idx.exists():
        paths=sorted(set(members(group)));assert paths and all(f.is_relative_to(h) and f.is_file() and not f.is_symlink() for f in paths)
        files={str(f.relative_to(h)):{'size':f.stat().st_size,'sha256':fh(f)} for f in paths}
        tmp=archive.with_suffix('.tmp')
        with tarfile.open(tmp,'w:gz',compresslevel=2) as tar:
            for f in paths:tar.add(f,arcname=str(f.relative_to(h)),recursive=False)
        tmp.replace(archive)
    else:
        prev=rd(idx);assert fh(archive)==prev['archive_sha256']
        files=prev['files']
    seen=set()
    with tarfile.open(archive,'r|gz') as tar:
        for m in tar:
            assert m.isfile() and m.name not in seen and m.name in files
            assert files[m.name]=={'size':m.size,'sha256':hashlib.file_digest(tar.extractfile(m),'sha256').hexdigest()}
            seen.add(m.name)
    assert seen==files.keys()
    result={'archive':archive.name,'archive_sha256':fh(archive),'members':len(files),'decompressed_verified':len(seen),'bytes':archive.stat().st_size,'expanded_bytes':sum(x['size'] for x in files.values()),'files':files}
    if idx.exists():assert result==prev
    else:save(idx,result)
    print(group,len(seen),'members verified',result['bytes'],flush=True)
    return result
if __name__=='__main__':
    for n in sys.argv[1:]:package(n)
