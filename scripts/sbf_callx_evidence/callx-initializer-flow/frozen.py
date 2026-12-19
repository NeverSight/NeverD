from initflow import *
import replay_inputs,archive
def originals(restore=False):
    idx=rd(W/'verified-inputs.json')['files']
    assert idx and set(n.split('/')[0] for n in idx)=={'traces','images','bank-programs'}
    if restore:
        inputs.z=D;replay_inputs.z=D
        if not (D/'images').exists():inputs.images()
        replay_inputs.restore()
    assert fh(D/'sources.json')==fh(V/'sources.json')==fh(W/'sources.json')
    archive.z=D
    files={str(f.relative_to(D)):f for d in ['traces','bank-programs','images'] for f in archive.tree(d)}
    assert files.keys()==idx.keys()
    for name,f in files.items():assert f.stat().st_size==idx[name]['size'] and fh(f)==idx[name]['sha256']
    print('frozen inputs',len(files),sum(x['size'] for x in idx.values()))
    return idx
if __name__=='__main__':originals(True)
