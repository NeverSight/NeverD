"""Confirm that each published command starts and resolves the packaged dependent library on Windows."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile

def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()

def run_cli(program,args):
    completed=subprocess.run([program,*args],capture_output=True,timeout=60)
    return dict(status=completed.returncode,status_hex=f"{completed.returncode & 0xffffffff:08x}",
                stdout=len(completed.stdout),stderr=len(completed.stderr),
                first=(completed.stdout[:520]+completed.stderr[:520]).decode("utf-8",errors="replace"))

archive=Path("native-tools.tar.gz");assert digest(archive)=="75c2068c028860c3dae9fc5b6ec441a78f1296ce435723216f43aaa91f196cce"
report={}
with tarfile.open(archive) as tar:
    tar.extractall(filter="data")
meta=json.loads(Path("products/clients.json").read_bytes())
for key in ("old","stock","selected"):
    src=Path("release-clients")/key
    with tempfile.TemporaryDirectory(prefix="neverd-actual-kit-") as td:
        slot=Path(td);program=slot/"neverd.exe"
        for file in src.iterdir():shutil.copy2(file,slot/file.name)
        assert {p.name:digest(p) for p in slot.iterdir()}==meta["clients"][key]["files"]
        row={"files":meta["clients"][key]["files"]}
        for name,args in (("version",["--version"]),("help",["--help-hidden"]),("patch-help",["patch","--help-hidden"])):
            row[name]=run_cli(program,args)
        with subprocess.Popen([program,"--help-hidden"],stdout=subprocess.PIPE,stderr=subprocess.STDOUT) as process:
            probe="Get-Process -Id "+str(process.pid)+" -ErrorAction SilentlyContinue | ForEach-Object { $_.Modules } | Where-Object ModuleName -eq 'neverd.dll' | ForEach-Object FileName"
            query=subprocess.run(["powershell.exe","-NoProfile","-NonInteractive","-Command",probe],capture_output=True,text=True,timeout=45)
            block=process.communicate(timeout=45)[0]
        paths=[Path(x) for x in query.stdout.splitlines() if x.strip()]
        row["binding"]=dict(query_status=query.returncode,stderr=query.stderr[:800],modules=[str(p) for p in paths],
                            same=bool(len(paths)==1 and paths[0].samefile(slot/"neverd.dll")),
                            help_bytes=len(block),help_status=process.returncode,help_prefix=block[:400].decode("utf-8","replace"))
        report[key]=row
        print(key,json.dumps({k:v for k,v in row.items() if k!="files"},ensure_ascii=True),flush=True)
Path("windows-startup.json").write_text(json.dumps(report,indent=2)+"\n")
