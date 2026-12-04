"""Replay the original saved-edit race and verify the corrected fixture against a native Release CLI."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import platform
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import time
from unittest.mock import patch

ROOT = Path.cwd()
RESULTS = ROOT / "results"
PRODUCT = os.environ["TESTED_HEAD"]
BASE = "bd7776b1e928019d55e7981044a4e9c4328f7634"
FIXTURE = "unittests/diff/cli_test.py"
CLIENT_SOURCE = "3d8b0efb91897ec916f716fc30c46d49f570991f"
R25 = "a18ac53d7f062522d6667c2f6afc2236764e8c29"
FILES = {
    "neverd": "72f04c7a4873b57445b08b8dfe5e48b8219328fe3d5c5c6429a81aaeff1e0530",
    "libneverd.dylib": "62aa71f10e44403ea119d9d8ff285f4ae181a9273fe3e5a935ab536615fcd2de",
}

def digest(data):
    return hashlib.sha256(data).hexdigest()

def checksum(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()

def save(name, value):
    (RESULTS / name).write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")

def install(tmp):
    prefix = "release-clients/old/"
    selected = {prefix + name for name in FILES} | {"products/clients.json"}
    seen = set()
    with tarfile.open(ROOT / "toolkit/native-tools.tar.gz", "r:gz") as archive:
        for member in archive:
            name = member.name.removeprefix("./")
            if name not in selected:
                continue
            assert member.isfile() and name not in seen
            seen.add(name)
            contents = archive.extractfile(member).read()
            if name == "products/clients.json":
                report = json.loads(contents)["clients"]["old"]
                assert report["source"] == CLIENT_SOURCE and report["revision"] == R25 and report["files"] == FILES
            else:
                dest = tmp / Path(name).name
                assert digest(contents) == FILES[dest.name]
                dest.write_bytes(contents)
                dest.chmod(0o755)
    assert seen == selected
    os.environ["DYLD_LIBRARY_PATH"] = str(tmp)
    cli = tmp / "neverd"
    env = dict(os.environ, DYLD_PRINT_LIBRARIES="1")
    check = subprocess.run([cli,"--version"],capture_output=True,check=True,env=env,timeout=30)
    loaded = [line.split("> ",1)[-1] for line in check.stderr.decode().splitlines()
              if line.endswith("/libneverd.dylib")]
    assert len(loaded)==1 and Path(loaded[0]).samefile(tmp/"libneverd.dylib"),loaded
    return cli, digest(check.stderr)

def load_test(revision):
    data = subprocess.check_output(["git","show",revision+":"+FIXTURE])
    if revision == BASE:
        assert digest(data) == "fe26d0ae27e1fe10c6d20e537d57c5cb787638ba36eeb8372f82c5d1803147b7"
    else:
        assert data == (ROOT/FIXTURE).read_bytes()
    spec = importlib.util.spec_from_file_location("signal_test",ROOT/FIXTURE)
    module = importlib.util.module_from_spec(spec)
    exec(compile(data,str(ROOT/FIXTURE),"exec"),module.__dict__)
    return module, digest(data)

def probe(module, cli, original, late):
    signals = []
    children = {}
    class ObservedProcess(subprocess.Popen):
        def __init__(self,args,*a,**kw):
            self.phase = None
            self.saved_stdout = None
            if "--overrides" in args and hasattr(kw.get("stdout"),"write"):
                self.phase = "write" if "--reopen" in args else "measure"
                self.target = Path(args[args.index("--save")+1])
                self.old_size = self.target.stat().st_size
                if self.phase == "write" and late:
                    self.saved_stdout = kw["stdout"]
                    kw["stdout"] = subprocess.PIPE
            super().__init__(args,*a,**kw)
            if self.phase:
                children[self.phase] = self
        def send_signal(self,sig):
            if sig != signal.SIGINT or self.phase is None:
                return super().send_signal(sig)
            if self.saved_stdout is not None:
                deadline = time.monotonic()+25
                while self.target.stat().st_size == self.old_size:
                    assert self.poll() is None and time.monotonic()<deadline
                    time.sleep(.002)
            assert self.poll() is None
            size = self.target.stat().st_size
            super().send_signal(sig)
            if self.saved_stdout is not None:
                with self.stdout as src:
                    shutil.copyfileobj(src,self.saved_stdout,1<<17)
            signals.append(dict(phase=self.phase,saved_size=size,original_size=self.old_size))
    with tempfile.TemporaryDirectory(prefix="saved-edit-") as raw:
        path = Path(raw)
        failure = None
        with patch.object(subprocess,"Popen",ObservedProcess):
            try:
                module.cancel_mapping_edits(argparse.Namespace(neverd=str(cli)),path)
            except AssertionError as error:
                failure = error
        assert set(children)=={"measure","write"} and [v["phase"] for v in signals]==["measure","write"]
        codes = {kind:child.returncode for kind,child in children.items()}
        assert codes["measure"]==3 and signals[0]["saved_size"]==signals[0]["original_size"]
        if original:
            assert late and failure is not None and failure.args[0][:2]==("edit:write ",2)
            assert "diff: edit:publish-output 0/1\n" in failure.args[0][2]
            saved = path/"edit-retained.nddiff"
            assert saved.stat().st_size>64*1024*1024 and checksum(saved)==checksum(path/"edit-stopped.json")
            with saved.open() as stream: doc=json.load(stream)
            assert len(doc["overrides"])==2 and doc["matches"][0]["confirmed"]
        elif failure is not None:
            raise failure
        if late:
            assert codes["write"]==2 and signals[1]["saved_size"]>4*1024*1024
        else:
            assert codes["write"] in (2,3)
        return dict(late=late,original=original,status=codes,signals=signals)

def main():
    assert platform.system()=="Darwin" and platform.machine()=="arm64"
    RESULTS.mkdir()
    assert subprocess.check_output(["git","rev-parse","HEAD^"],text=True).strip()==PRODUCT
    baseline,oldsum=load_test(BASE)
    candidate,newsum=load_test(PRODUCT)
    with tempfile.TemporaryDirectory(prefix="trusted-release-diff-") as raw:
        work=Path(raw)
        cli,trace=install(work)
        probes=[probe(baseline,cli,True,True)]
        for i in range(3):
            probes.append(probe(candidate,cli,False,False))
            probes.append(probe(candidate,cli,False,True))
        assert any(not p["original"] and not p["late"] and p["status"]["write"]==3 for p in probes)
        save("signals.json",probes)
        clang=subprocess.check_output(["xcrun","--find","clang"],text=True).strip()
        complete=[]
        for i in range(3):
            log=RESULTS/f"complete-{i}.log"
            with log.open("wb") as output:
                proc=subprocess.run([sys.executable,"-B",ROOT/FIXTURE,"--neverd",cli,"--library",work/"libneverd.dylib",
                                     "--compiler",clang,"--fixture",ROOT/"unittests/diff/patch_fixture.c"],
                                    stdout=output,stderr=subprocess.STDOUT,timeout=120)
            assert proc.returncode==0,(i,log.read_text(errors="replace")[-1100:])
            complete.append(dict(run=i,code=proc.returncode,stdout=checksum(log)))
        save("verified.json",dict(platform=platform.platform(),product=PRODUCT,baseline=BASE,controller=os.environ["GITHUB_SHA"],
            client=CLIENT_SOURCE,fork=R25,files=FILES,dyld=trace,old_fixture=oldsum,fixture=newsum,signals=checksum(RESULTS/"signals.json"),complete=complete))

if __name__=="__main__":
    main()
