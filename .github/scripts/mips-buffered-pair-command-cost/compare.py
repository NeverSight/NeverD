"""Compare all 96 trusted compiler-produced bitcode members using each native toolchain."""
import hashlib
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from zipfile import ZipFile
from build import REVISIONS, ROOT, checksum

FIXTURES = ROOT / ".github/scripts/mips-r25-command-cost"

def run(args, cwd):
    return subprocess.check_output(list(map(str,args)), cwd=cwd, timeout=45)

def digest(blob):
    return hashlib.sha256(blob).hexdigest()

def main():
    builds=json.loads((ROOT/"readers/build.json").read_bytes())["variants"]
    tools={version:ROOT/"readers"/version for version in REVISIONS}
    for version, folder in tools.items():
        assert all(checksum(folder/name)==h for name,h in builds[version]["inspection_tools"].items())
    records={}
    with TemporaryDirectory(prefix="mips-bitcode-records-") as raw:
        work=Path(raw)
        for kind, name in (("retained","inputs"),("matching-r26","fresh")):
            files=FIXTURES/(name+".zip")
            assert checksum(files)==files.with_suffix(".sha256").read_text().split()[0]
            with ZipFile(files) as pack:
                cases=json.loads(pack.read("inputs.json"))["cases"]
                for target, data in sorted(cases.items()):
                    if target.endswith("/native"):
                        continue
                    key=data["inputs"]["retained.a"]
                    archive=pack.read("objects/"+key)
                    assert digest(archive)==key
                    (work/"input.a").write_bytes(archive)
                    ar=tools["r25"]/"llvm-ar"
                    for member in run([ar,"t","input.a"],work).decode().splitlines():
                        blob=run([ar,"p","input.a",member],work)
                        (work/"member.bc").write_bytes(blob)
                        decoded={digest(run([folder/"llvm-bcanalyzer","-dump","member.bc"],work)) for folder in tools.values()}
                        symbols={digest(run([folder/"llvm-nm","--format=posix","member.bc"],work)) for folder in tools.values()}
                        assert len(decoded)==len(symbols)==1
                        records["/".join((kind,target,member))]=dict(object=digest(blob),dump=decoded.pop(),symbols=symbols.pop())
    assert len(records)==96
    (ROOT/"readers/decoded-records.json").write_text(json.dumps(records,sort_keys=True,indent=2)+"\n")
    print("All 96 symbol lists and complete record dumps agree across the three native builds.")

if __name__=="__main__":
    main()
