from before import *
stages=['chain','tagged','ancestry','other','chainbacks','untag','bind','extra','outside','rebalance','residual']
def get(stage):
 out={}
 for file in sorted((V/stage).glob('*.json')):
    rec=rd(file);n=file.stem
    assert rec['sample']==n and rec['worker']==worker_sha
    for r in rec['hits']:
        c=r['candidate'];k=n,c['site']
        assert k in todo and k not in out
        out[k]=c
 return out
def selected(stages=stages):
 acc={}
 for s in stages:
    for k,c in get(s).items():acc.setdefault(k,(s,c))
 return acc
if __name__=='__main__':
 for d in stages:
    a=get(d)
    if a:print(d,len(a),len(a.keys()&both))
 old=selected()
 print('total',len(old),'both',len(both&old.keys()),Counter(before[k]['outstanding_proof'] for k in old),Counter(before[k]['origin_audit'].get('field_offset') for k in old))
 print('remaining both',Counter(before[k]['origin_audit'].get('field_offset') for k in both-old.keys()))
