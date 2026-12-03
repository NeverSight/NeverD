"""Compare the existing export on the same host, then run the candidate's standard CTest entries."""
import ctypes,hashlib,json,os,platform,shutil,subprocess,sys,time
from pathlib import Path
from xml.etree import ElementTree as ET
root=Path.cwd().resolve();work=root/"build-measure";out=root/"reports";out.mkdir(exist_ok=True)
cache=Path(os.environ["RUNNER_TEMP"])/"fallthrough-exports";cache.mkdir(exist_ok=True)
baseline,candidate=sys.argv[1:3];controller=os.environ["GITHUB_SHA"]
n="NeverDInterpreterMachineStateTests";g="NeverDHighControlFlowTests"
export="InterpreterMachineRegionSourceTest.ArchitecturalChoiceSourceCompactsLargeExports";guard="HighControlFlowSemantics.NestedFallthroughArmsKeepOnlyTheirOwnStatements"
platform_name=os.environ["RUNNER_OS"]
def sha(p):
 with Path(p).open("rb") as f:return hashlib.file_digest(f,"sha256").hexdigest()
def call(*cmd):
 subprocess.run(list(map(str,cmd)),cwd=root,check=True)
def git(*args):return subprocess.check_output(["git",*args],cwd=root,text=True).strip()
assert git("rev-parse","HEAD")==controller and git("rev-parse","HEAD^")==candidate and git("rev-parse","HEAD^^")==baseline
q="lib/ir/high/structure/HighCFSimplify.cpp";t="unittests/lift/core/HighControlFlowSemanticsTests.cpp"
assert set(git("diff","--name-only",baseline,candidate).splitlines())=={q,t}
assert not git("diff","--name-only",candidate,controller,"--","include","lib","scripts","third_party","unittests")
states={};samples=[]
def save():
 (out/"observations.json").write_text(json.dumps(dict(platform=platform_name,runner=os.environ.get("ImageVersion",""),machine=platform.machine(),baseline=baseline,candidate=candidate,controller=controller,states=states,samples=samples),indent=2)+"\n")
for label,rev in (("before",baseline),("after",candidate)):
 call("git","switch","--detach",rev);assert git("rev-parse","HEAD")==rev
 if label=="before":
  call("git","submodule","update","--init","--depth","1","third_party/capstone","third_party/unicorn","signatures")
 args=["-DCMAKE_BUILD_TYPE=Release","-DBUILD_TESTING=ON","-DNEVERD_LLVM_PREBUILT=ON","-DCMAKE_C_COMPILER="+os.environ["CC"],"-DCMAKE_CXX_COMPILER="+os.environ["CXX"],"-DCMAKE_C_COMPILER_LAUNCHER=sccache","-DCMAKE_CXX_COMPILER_LAUNCHER=sccache"]
 if platform_name=="Linux":args.append("-DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/14")
 call("cmake","-S",".","-B",work,"-G","Ninja",*args)
 call(sys.executable,"scripts/build.py",work,"--config","Release","--parallel","3" if platform_name=="macOS" else "4","--target",n,*([g] if label=="after" else []))
 snapshot=cache/label;snapshot.mkdir(exist_ok=True);binary=n+(".exe" if os.name=="nt" else "")
 for path in (work/"bin").iterdir():
  if path.is_file() and (path.name==binary or path.suffix.lower() in (".dylib",".dll") or ".so" in path.suffixes):
   shutil.copy2(path,snapshot/path.name)
 assert (snapshot/binary).is_file()
 receipt=work/"neverd-build-receipt.json";assert json.loads(receipt.read_bytes())["status"]=="success"
 shutil.copy2(receipt,out/(label+"-build.json"))
 states[label]=dict(head=rev,source=sha(root/q),test=sha(root/"unittests/devirtualization/InterpreterMachineRegionChoiceSourceTests.inc"),receipt=sha(receipt),files={f.name:sha(f) for f in snapshot.iterdir()});save()
assert states["before"]["test"]==states["after"]["test"]
# Preserve the upstream timeout and fixture for both candidate CTest entries.
standard=["ctest","--test-dir",work,"-C","Release","-R","^("+export.replace(".","\\.")+"|"+guard.replace(".","\\.")+")$","--output-on-failure","--output-junit",out/"standard.xml"]
with (out/"standard.log").open("wb") as f:std=subprocess.run(list(map(str,standard)),cwd=root,stdout=f,stderr=subprocess.STDOUT)
print((out/"standard.log").read_text(errors="replace")[-1300:],flush=True)
if os.name=="nt":
 from ctypes import wintypes
 class Memory(ctypes.Structure):
  _fields_=[("cb",wintypes.DWORD),("PageFaultCount",wintypes.DWORD),*[(f,ctypes.c_size_t) for f in ("PeakWorkingSetSize","WorkingSetSize","QuotaPeakPagedPoolUsage","QuotaPagedPoolUsage","QuotaPeakNonPagedPoolUsage","QuotaNonPagedPoolUsage","PagefileUsage","PeakPagefileUsage")]]
 def windows_metrics(proc):
  h=wintypes.HANDLE(int(proc._handle));m=Memory();m.cb=ctypes.sizeof(m);ok=ctypes.windll.psapi.GetProcessMemoryInfo(h,ctypes.byref(m),m.cb)
  c,e,k,u=[wintypes.FILETIME() for _ in range(4)]
  assert ok and ctypes.windll.kernel32.GetProcessTimes(h,*[ctypes.byref(f) for f in (c,e,k,u)])
  return m.PeakWorkingSetSize,sum((f.dwHighDateTime<<32)+f.dwLowDateTime for f in (k,u))/10_000_000
for pair,order in enumerate((("before","after"),("after","before"),("after","before"),("before","after"))):
 for slot,label in enumerate(order):
  loc=cache/label;prog=loc/binary;assert states[label]["files"]=={f.name:sha(f) for f in loc.iterdir()}
  env=dict(os.environ,PATH=str(loc)+os.pathsep+os.environ["PATH"]);env["DYLD_LIBRARY_PATH" if platform_name=="macOS" else "LD_LIBRARY_PATH"]=str(loc)
  key=f"{pair}-{slot}-{label}";xml=out/(key+".xml");log=out/(key+".log");peak=0;timed_out=False
  with log.open("wb") as f:
   start=time.perf_counter();proc=subprocess.Popen([str(prog),"--gtest_filter="+export,"--gtest_output=xml:"+str(xml)],stdout=f,stderr=subprocess.STDOUT,cwd=root,env=env)
   if os.name=="nt":
    while proc.poll() is None:
     peak=max(peak,windows_metrics(proc)[0])
     if time.perf_counter()-start>480:timed_out=True;proc.kill();proc.wait();break
     time.sleep(.10)
    final_peak,cpu=windows_metrics(proc);peak=max(peak,final_peak)
   else:
    while True:
     child,status,usage=os.wait4(proc.pid,os.WNOHANG)
     if child:break
     if time.perf_counter()-start>480:
      timed_out=True;proc.kill();_,status,usage=os.wait4(proc.pid,0);break
     time.sleep(.10)
    proc.returncode=os.waitstatus_to_exitcode(status);cpu=usage.ru_utime+usage.ru_stime;peak=usage.ru_maxrss*(1024 if platform_name=="Linux" else 1)
   wall=time.perf_counter()-start
  valid=False
  if xml.exists():
   r,=ET.parse(xml).iter("testcase");valid=r.get("classname")+"."+r.get("name")==export and r.get("status")=="run" and r.find("failure") is None and r.find("skipped") is None
  samples.append(dict(pair=pair,slot=slot,label=label,exit=proc.returncode,valid=valid,timed_out=timed_out,cpu=cpu,wall=wall,peak=peak,xml=sha(xml) if xml.exists() else None,log=sha(log)))
  save();print(key,round(cpu,2),round(wall,2),peak,"bytes peak",flush=True)
assert std.returncode==0 and (out/"standard.xml").is_file()
rows=list(ET.parse(out/"standard.xml").iter("testcase"));assert len(rows)==2 and {r.get("name") for r in rows}=={export,guard}
assert all(r.find("failure") is None and r.find("skipped") is None for r in rows) and all(r["valid"] and r["exit"]==0 for r in samples if r["label"]=="after")
