"""Restore the previously verified Release process and library without recompiling them."""
import hashlib, json, os, shutil, subprocess, tarfile
from pathlib import Path
def digest(p):
    with p.open("rb") as f:
        return hashlib.file_digest(f,"sha256").hexdigest()
pins={'head': '3acb09a91e14a67573fe0cfcb41f8e324d11d0e9', 'fork': 'a18ac53d7f062522d6667c2f6afc2236764e8c29', 'run': 47020687003, 'controller': 'a29fcef8be2b786e1462af6608a44e6b3e0bc48a', 'archive': '9e063679e441f5db74b0db8ea2333fca13b379203b3d6f326e7fe44cd3045626', 'cli_sha256': '6a7c644e4197b4e7ade01df14f55402a3a804421e6ca6352bc808f4abc6647a9', 'library_sha256': 'a95f8a4e2173a01fed9e21dd9108618f78b6049a6d6199b96c531215af2c4f81', 'build_receipt': '4cfa6f64e3f3de426c7b0136e658e98007f2666734219acf1d02f35a3de021a7', 'buildinfo': '703be4568a83294129e9c4a3a28f2ca02e3de0097b10f8f4044fb59a0b154a8c', 'package': 'c8c2af5f7cbf64854a89c6d217db259d47305f0e0aa79ec726fc81cb771b07b7'}
src=Path("sdk-client");client=json.loads((src/"client.json").read_bytes())
assert all(client[k]==v for k,v in pins.items())
archive=src/"client.tar.gz";assert digest(archive)==pins["archive"]
base=Path("consumer").resolve()
assert subprocess.check_output(["git","rev-parse","HEAD"],cwd=base,text=True).strip()==pins["head"]
output=base/"build-check/bin";output.mkdir(parents=True)
members={"neverd":"cli_sha256","libneverd.dylib":"library_sha256","neverd-build-receipt.json":"build_receipt","BUILDINFO.txt":"buildinfo"}
with tarfile.open(archive) as tar:
    assert sorted(tar.getnames())==sorted(members)
    for name,field in members.items():
        member=tar.getmember(name)
        assert member.isfile()
        dest=output/name
        with tar.extractfile(member) as stream,dest.open("wb") as f:
            shutil.copyfileobj(stream,f)
        assert digest(dest)==pins[field]
        if name in ("libneverd.dylib","neverd"):
            dest.chmod(0o755)
env=dict(os.environ,DYLD_PRINT_LIBRARIES="1",DYLD_LIBRARY_PATH=str(output))
version=subprocess.run([output/"neverd","--version"],cwd=base,env=env,capture_output=True,text=True,check=True)
assert str(output/"libneverd.dylib") in version.stderr
