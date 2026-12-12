from pathlib import Path
import hashlib,json,platform,subprocess,sys
requested=sys.argv[1]
assert platform.system()=='Darwin' and platform.machine()==requested
calls=[]
def checked(cmd):
 out=subprocess.run(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,check=True,text=True)
 return out.stdout
for view in ('native','high','llvm'):
 q=Path('fixtures')/requested/view
 syms={'open':'open','fcntl':'fcntl'} if view=='native' else json.loads((q/'symbols.json').read_text())
 for opt in ('-O0','-O2'):
  flags=[opt,'-std=c11'];objects=[];signals={}
  if view!='native':
   for name in ('open','fcntl'):
    ob='fixture-'+name+'.o';src=q/(name+'.c')
    checked(['clang',*flags,'-c',str(src),'-o',ob])
    dis=checked(['otool','-tvV',ob]);first=dis.split('_'+syms[name]+':',1)[1].splitlines()[1]
    op='jmp' if requested=='x86_64' else 'b'
    assert op in first and ('_'+name in first or '_'+name in checked(['nm','-u',ob])),first
    objects.append(ob);signals[name]=dict(sha256=hashlib.sha256(src.read_bytes()).hexdigest(),entry=first)
  checked(['clang',*flags,'control.c','-DTEST_OPEN='+syms['open'],'-DTEST_FCNTL='+syms['fcntl'],*objects,'-o','control'])
  result=checked(['./control']);assert result.startswith('open omitted'),result
  calls.append(dict(view=view,optimization=opt,result=result,definitions=signals))
  print(json.dumps(calls[-1],sort_keys=True),flush=True)
Path('receipt.json').write_text(json.dumps(dict(host=platform.platform(),arch=requested,cases=calls),indent=2))
