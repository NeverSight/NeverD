from certification import *
if __name__=='__main__':
    label='candidate'
    ident=release(label)
    assert len(list((D/'frontier-screen').glob('*.json')))==len(names)==66
    groups['frontier']='frontier-screen'
    matched=set();additional=set()
    for group,folder in groups.items():
        for n in names:
            rec=rd(D/folder/(n+'.json'))
            assert rec['sources'][group]==fh(D/group/(n+'.json'))
            keys={(n,it['candidate']['site']) for it in rec['matches']}
            if group=='frontier':additional.update(keys)
            else:matched.update(keys)
    assert not additional&matched
    print('scalar matches',len(matched),'additional',len(additional),flush=True)
    if additional:
        scope='joint'
        new(scope,ident['worker_sha256'],groups)
    else:scope=label
    assert ident==release(label)
    save(D/'scope.json',dict(groups=groups,scalar_union=len(matched|additional),extra=len(additional),scope=scope,worker=ident['worker_sha256']))
