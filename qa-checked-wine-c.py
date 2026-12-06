from pathlib import Path
import json,os,subprocess,sys
from scripts.replay_windows_registration import source_cases
base=Path('build-windows-eh'); runtime=base/'cxx-source-inputs/runtime-libs'
all_cases=list(source_cases('all')); assert len(set(all_cases))==len(all_cases)>=243
selected=all_cases[int(os.environ['WINE_PART'])::4]; observations=0
for case in selected:
 out=base/'evidence'/('source-'+case)
 subprocess.run([sys.executable,'scripts/check_windows_registration_rewrite.py','--test-binary',str(base/'bin/NeverDWindowsRegistrationNativeTests'),'--patch-binary',str(base/'bin/neverd'),'--case',case,'--output',str(out),'--runtime-root',str(runtime),'--wine-prefix',os.environ['WINEPREFIX']],check=True)
 r=json.loads((out/'registration-rewrite.json').read_bytes())
 assert r['passed'] and len(r['observations'])==20,case
 observations+=len(r['observations'])
print(len(selected),'profiles,',observations,'observations')
