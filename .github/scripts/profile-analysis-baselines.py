"""Run the original assertions twice and record stage timings and proof outcomes."""
from pathlib import Path
from xml.etree import ElementTree as ET
import hashlib
import json
import os
import subprocess
import time

out=Path("reports")
out.mkdir(exist_ok=True)
def digest(p):
    with p.open("rb") as f:return hashlib.file_digest(f,"sha256").hexdigest()
receipt=Path("build-check/neverd-build-receipt.json")
assert json.loads(receipt.read_bytes())["status"]=="success"
info=dict(head=os.environ["GITHUB_SHA"],base="bd157dba7f9d24444a3339ac82acd4efaa925ef4",os=os.environ["RUNNER_OS"],receipt=digest(receipt),tests=[])
for exe,case in (("NeverDPEFixedImageTests","PEFixedImageTest.ReturningCallResultObjectKeepsNullAndBoundedWrites"),
                 ("NeverDInterpreterMachineStateTests","InterpreterMachineRegionSourceTest.ArchitecturalChoiceSourceCompactsLargeExports")):
    prog=Path("build-check/bin")/(exe+(".exe" if os.name=="nt" else ""))
    for i in range(2):
        xml=out/(exe+str(i)+".xml");log=xml.with_suffix(".log");start=time.perf_counter()
        with log.open("wb") as f:
            result=subprocess.run([str(prog.resolve()),"--gtest_filter="+case,"--gtest_output=xml:"+str(xml.resolve())],stdout=f,stderr=subprocess.STDOUT,timeout=600)
        row,=ET.parse(xml).iter("testcase")
        assert row.get("classname")+"."+row.get("name")==case and row.get("status")=="run" and row.find("skipped") is None
        info["tests"].append(dict(name=case,repeat=i,exit=result.returncode,seconds=time.perf_counter()-start,binary=digest(prog),xml=digest(xml),log=digest(log)))
        print(log.read_text(errors="replace")[-3500:],flush=True)
(out/"observations.json").write_text(json.dumps(info,indent=2)+"\n")
