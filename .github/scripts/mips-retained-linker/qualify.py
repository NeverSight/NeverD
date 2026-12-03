"""Build and exercise native MIPS linkers with the current or retained IR symbol reader."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
from tempfile import TemporaryDirectory
from zipfile import ZipFile

ROOT = Path(os.environ.get("GITHUB_WORKSPACE", Path.cwd())).resolve()
FORK = ROOT / "fork"
CONSUMER = ROOT / "consumer"
OLD = "57cbd6a13f0d5a926416ad79ba38318bc2498637"
NEW = "a18ac53d7f062522d6667c2f6afc2236764e8c29"
SOURCE = "3acb09a91e14a67573fe0cfcb41f8e324d11d0e9"
EXE = ".exe" if os.name == "nt" else ""
ARCHIVES = {
    "Darwin": ("neverd-llvm-macos-arm64.tar.xz","f474eba9eea34034cc5c840d409af30de84fb69f36a68eab74aea7615526d58b"),
    "Linux": ("neverd-llvm-linux-x86_64.tar.xz","611e2487b5f639e7156e8d1f68cd5581f4e1a4b554b4dc9db940f158332d54a7"),
    "Windows": ("neverd-llvm-windows-x64.zip","7d1c0b21b6968967d0a83777f117079043a7ff391b927ac98ba87a59439c9d02"),
}

def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()

def read(path):
    return json.loads(path.read_bytes())

def write(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n")

def output(*args, cwd=ROOT):
    return subprocess.check_output(list(map(str,args)), cwd=cwd, text=True).strip()

def invoke(*args, cwd=ROOT):
    subprocess.run(list(map(str,args)), cwd=cwd, check=True)

def llvm_library(prefix, component):
    name = component + ".lib" if EXE else f"lib{component}.a"
    return prefix / "lib" / name

def unpack_current_sdk():
    pins = read(Path(__file__).with_name("native-sdk.json"))
    assert pins["source"] == NEW and pins["run"] == 47014235756
    pin = pins["packages"][platform.system()]
    archive = ROOT / "candidate-sdk" / pin["filename"]
    assert digest(archive) == pin["sha256"]
    sidecar = archive.with_name(archive.name + ".sha256")
    assert sidecar.read_text().split() == [pin["sha256"], archive.name]
    destination = ROOT / "native-sdk"
    if archive.suffix == ".zip":
        shutil.unpack_archive(archive, destination, "zip")
    else:
        shutil.unpack_archive(archive, destination, "xztar", filter="data")
    prefix = destination / archive.name.removesuffix(".zip" if EXE else ".tar.xz")
    assert "llvm_commit: " + NEW in (prefix / "BUILDINFO.txt").read_text()
    return prefix, pin["sha256"]

def build_drivers():
    assert not {"LLVM_FORCE_VC_REVISION","LLVM_OVERRIDE_PRODUCER","LLD_VERSION"} & os.environ.keys()
    assert output("git","rev-parse","HEAD",cwd=CONSUMER)==SOURCE
    assert output("git","rev-parse","HEAD:third_party/llvm-project",cwd=CONSUMER)==OLD
    assert output("git","rev-parse","HEAD",cwd=FORK)==NEW
    invoke("git","merge-base","--is-ancestor",OLD,NEW,cwd=FORK)
    assert not output("git","diff","--name-only",OLD,NEW,"--","llvm/lib/Object",
                      "llvm/include/llvm/Object","llvm/lib/IR/Mangler.cpp",
                      "llvm/include/llvm/IR/Mangler.h","llvm/include/llvm/IR/Module.h",
                      "llvm/include/llvm/IR/GlobalValue.h",cwd=FORK)
    invoke("git","remote","set-url","origin","https://github.com/NeverSight/llvm-project",cwd=FORK)
    cli_build=CONSUMER/"build-check"
    cache=(cli_build/"CMakeCache.txt").read_text().splitlines()
    llvm=Path(next(s.split("=",1)[1] for s in cache if s.startswith("LLVM_DIR:PATH=")))
    prefix=llvm.parents[2]
    archive, expected=ARCHIVES[platform.system()]
    info=prefix/"BUILDINFO.txt"
    assert digest(prefix.parent/archive)==expected
    assert "llvm_commit: "+OLD in info.read_text()
    current, current_digest = unpack_current_sdk()
    reader_config = Path(__file__).with_name("retained-reader.cmake").resolve()
    components = ("LLVMObject", "LLVMBinaryFormat", "LLVMCore", "LLVMBitReader", "LLVMBitstreamReader",
                  "LLVMLTO", "LLVMMipsCodeGen", "LLVMMipsDesc", "LLVMMipsInfo")
    cmake=["-G","Ninja","-DCMAKE_BUILD_TYPE=Release","-DCMAKE_C_COMPILER_LAUNCHER=sccache",
           "-DCMAKE_CXX_COMPILER_LAUNCHER=sccache","-DLLVM_INCLUDE_TESTS=OFF"]
    if platform.system()=="Linux":
        cmake.append("-DLLVM_USE_LINKER=lld")
    generator=ROOT/"build-tablegen"
    invoke("cmake","-S",FORK/"llvm","-B",generator,*cmake,"-DLLVM_TARGETS_TO_BUILD=Mips",
           "-DLLVM_INCLUDE_EXAMPLES=OFF","-DLLVM_INCLUDE_BENCHMARKS=OFF","-DLLVM_ENABLE_LIBXML2=OFF",
           "-DLLVM_ENABLE_ZLIB=OFF","-DLLVM_ENABLE_ZSTD=OFF")
    invoke("cmake","--build",generator,"--target","llvm-tblgen","--parallel","4")
    tablegen=generator/"bin"/("llvm-tblgen"+EXE)
    result=ROOT/"drivers";result.mkdir()
    for rev, label in [(OLD,"original"),(NEW,"current"),(NEW,"retained")]:
        invoke("git","checkout","--detach",rev,cwd=FORK)
        assert output("git","rev-parse","HEAD",cwd=FORK)==rev
        sdk = prefix if label == "original" else current
        sdk_digest = expected if label == "original" else current_digest
        build = ROOT / ("build-lld-original" if label == "original" else "build-lld-current")
        reader = llvm_library(current if label == "current" else prefix, "LLVMObject")
        imports = ["-DCMAKE_PROJECT_lld_INCLUDE:FILEPATH=" + reader_config.as_posix(),
                   "-DNEVERD_RETAINED_LLVM_OBJECT:FILEPATH=" + reader.as_posix()]
        invoke("cmake","-S",FORK/"lld","-B",build,*cmake,*imports,
               "-DLLVM_DIR:PATH="+(sdk/"lib/cmake/llvm").as_posix(),
               "-DLLVM_TABLEGEN_EXE:FILEPATH="+tablegen.as_posix(),"-DLLVM_PARALLEL_LINK_JOBS=1")
        paths = {name: Path(path) for name, path in (line.split("=",1) for line in
                 (build/"retained-reader-libraries.txt").read_text().splitlines())}
        assert set(paths) == set(components)
        assert paths["LLVMObject"] == reader
        assert all(paths[c] == llvm_library(sdk, c) for c in components if c != "LLVMObject")
        target = "bin/lld" + EXE
        query = output("ninja", "-t", "query", target, cwd=build)
        inputs = {(build / line.strip().lstrip("| ")).resolve()
                  for line in query.splitlines() if line.startswith("    ")}
        assert all(p.resolve() in inputs for p in paths.values())
        if label == "retained":
            assert llvm_library(current, "LLVMObject").resolve() not in inputs
        invoke("cmake","--build",build,"--parallel","4","--target","lld")
        dest=result/label; dest.mkdir()
        exe=dest/("ld.lld"+EXE)
        shutil.copy2(build/"bin"/("lld"+EXE),exe)
        version=output(exe,"--version")
        assert rev in version and rev in (build/"Common/VCSVersion.inc").read_text(),(label,version)
        write(dest/"BUILDINFO.json",dict(lld=rev,llvm=rev,reader=NEW if label=="current" else OLD,
              llvm_tree=output("git","rev-parse",rev+":llvm",cwd=FORK),
              lld_tree=output("git","rev-parse",rev+":lld",cwd=FORK),native_host=platform.system(),machine=platform.machine(),
              version=version,sha256=digest(exe),sdk_file=archive,sdk_sha256=sdk_digest,
              reader_sdk_sha256=current_digest if label=="current" else expected,
              buildinfo_sha256=digest(sdk/"BUILDINFO.txt"),llvm_libraries={c:digest(p) for c,p in paths.items()},
              tablegen_sha256=digest(tablegen),controller=os.environ["GITHUB_SHA"]))
        if label == "retained":
            shutil.copy2(FORK / "lld/LICENSE.TXT", dest / "LLD-LICENSE.TXT")
            shutil.copy2(sdk / "share/licenses/llvm/LICENSE.TXT", dest / "LLVM-LICENSE.TXT")

def restore(archive, case, work):
    work.mkdir()
    for name, expected in case["inputs"].items():
        if Path(name).name != name:
            raise ValueError(name)
        path = work / name
        path.write_bytes(archive.read("objects/" + expected))
        assert digest(path) == expected
    write(work / "manifest.json", case["manifest"])

def direct(driver, case, mode, output_path, work):
    spec = case["manifest"]
    flags = ["-static","-pie","--no-dynamic-linker"] if case["pie"] else ["-static"]
    objects = list(spec["objects"])
    if mode != "original":
        objects[objects.index(spec["original"])] = spec["replacement"]
    layout = spec["sectionLayout" if mode == "section" else "layout"]
    invoke(driver, *flags, "-T", layout, "-o", output_path, *objects, cwd=work)

def link_inputs(candidate, baseline, cli, inputs, products, current):
    assert digest(inputs)=="8e8d6b7fc7bba903111162c646b1182b6d101a7fdfa6af483d05aa30be12667e"
    products.mkdir(parents=True,exist_ok=True)
    cases={}
    with ZipFile(inputs) as archive, TemporaryDirectory(prefix="MIPS retained inputs ") as temp:
        data=json.loads(archive.read("inputs.json"))
        assert data["producer"]==OLD and len(data["cases"])==24
        for shape,case in data["cases"].items():
            work=Path(temp)/shape
            restore(archive, case, work)
            dest=products/shape;dest.mkdir()
            # r24 cannot link mixed n32 bitcode. Its compiler still produced this archive.
            old=candidate if "-n32-" in shape else baseline
            original=dest/"original.elf"
            direct(old, case, "original", original, work)
            hashes={"original":digest(original)}
            for mode in ("section","inplace"):
                out=dest/(mode+".elf")
                invoke(cli,"patch",original,"--relink=manifest.json","--mode="+mode,
                       "--original-linker-path="+str(old),"--linker-path="+str(candidate),"-o",out,cwd=work)
                direct(candidate, case, mode, work/"independent.elf", work)
                assert out.read_bytes()==(work/"independent.elf").read_bytes()
                direct(current, case, mode, work/"current-sdk.elf", work)
                assert out.read_bytes()==(work/"current-sdk.elf").read_bytes()
                hashes[mode]=digest(out)
            cases[shape]=dict(original_linker=NEW if old==candidate else OLD,sha256=hashes)
    write(products/"products.json",dict(revision=NEW,core=NEW,reader=OLD,consumer=SOURCE,producer=OLD,
          cli=digest(cli),original_driver=digest(baseline),driver=digest(candidate),
          current_driver=digest(current),inputs=digest(inputs),cases=cases))

def run_programs(root, hosts=("Linux", "macOS", "Windows")):
    receipts={}
    outputs={}
    for folder in sorted(root.glob("products-*")):
        manifest=read(folder/"products.json")
        assert (manifest["revision"],manifest["core"],manifest["reader"],manifest["consumer"])==(NEW,NEW,OLD,SOURCE)
        assert len(manifest["cases"])==24
        runs={}
        for shape,case in manifest["cases"].items():
            lto,image,abi,order=shape.split("-")
            assert case["original_linker"]==(NEW if abi=="n32" else OLD)
            driver="qemu-"+{"o32":"mips","n32":"mipsn32","n64":"mips64"}[abi]+("el" if order=="le" else "")
            for mode in ("original","section","inplace"):
                path=folder/shape/(mode+".elf");sha=digest(path);assert sha==case["sha256"][mode]
                path.chmod(0o755)
                observed=subprocess.run([driver,path],capture_output=True,timeout=30)
                size=8 if abi=="n64" else 4;endian="little" if order=="le" else "big"
                assert len(observed.stdout)==size and not observed.stderr
                pc=int.from_bytes(observed.stdout,endian)-8
                entry=int.from_bytes(path.read_bytes()[24:24+size],endian)
                assert observed.returncode==(34 if mode=="original" else 46)
                bias=pc-entry
                assert (bias>0 and bias%65536==0) if image=="pie" else bias==0
                key=shape+"/"+mode
                assert outputs.setdefault(key,sha)==sha
                runs[key]=dict(sha256=sha,exit=observed.returncode,entry=entry,runtimeEntry=pc)
        receipts[folder.name]=runs
    assert set(receipts)=={"products-"+h for h in hosts} and len(outputs)==72
    write(root/"execution.json",dict(programs=outputs,runs=receipts,lld=NEW,llvm=NEW,reader=OLD,consumer=SOURCE))

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action",choices=("build","link","execute"))
    args=parser.parse_args()
    if args.action=="build":
        build_drivers()
    elif args.action=="link":
        link_inputs(ROOT/"drivers/retained"/("ld.lld"+EXE),ROOT/"drivers/original"/("ld.lld"+EXE),
                    CONSUMER/"build-check/bin"/("neverd"+EXE),ROOT/".github/scripts/mips-lto-cost/inputs.zip",ROOT/"products",
                    ROOT/"drivers/current"/("ld.lld"+EXE))
    else:
        run_programs(ROOT/"artifacts")
