import pathlib,json,subprocess,time,hashlib,os,sys,resource
d=pathlib.Path(__file__).resolve().parent
v=d.parent/'callx-origin-chains'
def request(mode,n,k='callx-contexts'):
 j=json.loads((v/'run-candidate'/mode/n/'result.json').read_bytes())['requests'][k]
 return [s for s in j['command'] if not s.startswith('--output=')]
if __name__=='__main__':
 c=request('conditional','lifinity-v1')
 f=d/'profile-output.json'
 print(c,flush=True)
 start=time.monotonic()
 with (d/'profile.out').open('wb') as out:
    proc=subprocess.Popen([*c,'--output='+str(f)],stdout=out,stderr=subprocess.STDOUT)
    try:
        time.sleep(2)
        for i in range(3):
            if proc.poll()!=None:break
            subprocess.run(['sample',str(proc.pid),'5','2','-file',str(d/f'profile{i}.txt')],timeout=25)
            time.sleep(7)
        rc=proc.wait(timeout=150)
        print('diagnostic only',rc,round(time.monotonic()-start,3),hashlib.sha256(f.read_bytes()).hexdigest() if f.exists() else None)
    finally:
        if proc.poll()==None:proc.terminate();proc.wait()
