from pathlib import Path
import collections,json,runpy
runpy.run_path('progress.py.local')
for b in ('default','conditional'):
  records=[json.load(f.open()) for f in (Path('run-candidate')/b).glob('*/result.json')]
  if not records:continue
  failed=[(r['name'],k,v['process_state'],round(v['elapsed_seconds'],2)) for r in records for k,v in r['requests'].items() if v['process_state']!='passed']
  print(b,len(records),failed,sorted([(round(x['requests']['callx-contexts']['elapsed_seconds'],1),x['name']) for x in records if 'callx-contexts' in x['requests']],reverse=True)[:3])
