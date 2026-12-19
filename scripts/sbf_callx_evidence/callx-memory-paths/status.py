import pathlib,json,collections
def main():
 for g in ('revisit','numeric','guided','sibling','register','aligned'):
    keys=set();count=0;src=list(pathlib.Path(g).glob('*.json'));matches=set()
    if not src:continue
    for f in src:
        for v in json.loads(f.read_bytes())['candidates']:keys.add((f.stem,v['site']));count+=1
    checked=list(pathlib.Path(g+'-ok').glob('*.json'))
    for f in checked:
        for r in json.loads(f.read_bytes())['matches']:
            c=r['candidate'];k=(f.stem,c['site'])
            if k in matches:continue
            matches.add(k)
    print(g,len(src),count,len(keys),len(checked),len(matches),collections.Counter(n for n,s in matches).most_common(18))
if __name__=='__main__':main()
