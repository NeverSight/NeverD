"""Capture the exact SDK-built Release CLI and the information needed to verify it on another macOS host."""
import hashlib,json,os,subprocess,tarfile
from pathlib import Path
root=Path.cwd()
source=root/"consumer"
build=source/"build-check"
dest=root/"sdk-client"
dest.mkdir(exist_ok=True)
def digest(path):
    with path.open("rb") as f:return hashlib.file_digest(f,"sha256").hexdigest()
def git(*words):return subprocess.check_output(["git",*words],cwd=source,text=True).strip()
package,=list((root/"candidate-sdk").glob("*.tar.xz"))
assert digest(package)==os.environ["SDK_DIGEST"]
cfg={n.partition(":")[0]:n.partition("=")[2] for n in (build/"CMakeCache.txt").read_text().splitlines() if "=" in n and not n.startswith(("#","/"))}
info=Path(cfg["LLVM_DIR"]).parents[2]/"BUILDINFO.txt"
rev="a18ac53d7f062522d6667c2f6afc2236764e8c29"
with tarfile.open(package) as t:
    member,=[m for m in t.getmembers() if m.name.split("/")[-1]=="BUILDINFO.txt"]
    assert t.extractfile(member).read()==info.read_bytes()
assert "llvm_commit: "+rev in info.read_text() and git("rev-parse","HEAD")==os.environ["PRODUCT"]
cli=build/"bin/neverd"
library=cli.with_name("libneverd.dylib")
env=dict(os.environ,DYLD_PRINT_LIBRARIES="1",DYLD_LIBRARY_PATH=str(cli.parent))
version=subprocess.run([cli,"--version"],env=env,capture_output=True,text=True,check=True)
assert str(library) in version.stderr
receipt=build/"neverd-build-receipt.json"
assert json.loads(receipt.read_bytes())["status"]=="success"
archive=dest/"client.tar.gz"
with tarfile.open(archive,"w:gz") as t:
    for p in (cli,library,receipt,info):
        t.add(p,arcname=p.name,recursive=False)
data=dict(head=git("rev-parse","HEAD"),fork=rev,submodule=git("rev-parse","HEAD:third_party/llvm-project"),
          cli_sha256=digest(cli),library_sha256=digest(library),package=digest(package),buildinfo=digest(info),
          build_receipt=digest(receipt),archive=digest(archive),controller=os.environ["GITHUB_SHA"],
          run=int(os.environ["GITHUB_RUN_ID"]),directions=digest(Path(__file__)))
(dest/"client.json").write_text(json.dumps(data,indent=2)+"\n")
