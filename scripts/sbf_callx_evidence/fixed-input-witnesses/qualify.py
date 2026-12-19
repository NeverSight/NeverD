import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
from pathlib import Path
import hashlib, json, os, re, subprocess, sys, time

root=Path(__file__).resolve().parent
repo=Path(sys.argv[1]).resolve()
build=repo/'build-entry-witness'
worker=build/'bin/neverd-sbf-corpus'
fixed=root/'static-final'
fixed.mkdir(exist_ok=True)
def run(cmd, log, env=None):
    cmd=list(map(str,cmd))
    print('start',log,flush=True)
    with (root/log).open('wb') as fd:
        subprocess.run(cmd,cwd=repo,stdout=fd,stderr=subprocess.STDOUT,check=True,env=env)
    print('pass',log,flush=True)
def git(*args):return subprocess.check_output(['git',*args],cwd=repo,text=True).strip()
def sha(p):
    with p.open('rb') as fd:return hashlib.file_digest(fd,'sha256').hexdigest()
def write(p,data):p.write_text(json.dumps(data,indent=2)+'\n')
if len(sys.argv)>2:
    pid=sys.argv[2]
    while 'scripts/build.py build-entry-witness --target neverd-sbf-corpus' in subprocess.run(
            ['ps','-p',pid,'-o','command='],capture_output=True,text=True).stdout:
        time.sleep(4)
head=git('rev-parse','HEAD')
assert not git('status','--porcelain','--untracked-files=normal')
targets=['neverd-sbf-corpus','NeverDSBFProgramImageTests','NeverDSBFAnalyzerTests',
         'NeverDSBFSemanticTests','NeverDSBFISAConformanceTests','NeverDSBFSolanaModelTests']
run([sys.executable,'scripts/build.py',build.name,'--target',*targets,'--parallel','6'],'build-final.log')
identity={'head':head,'tree':git('rev-parse','HEAD^{tree}'),'base':git('rev-parse','HEAD^'),
          'worker_sha256':sha(worker),'manifest_sha256':sha(repo/'unittests/sbf/corpus/solana-dex-2026-10-24.json'),
          'submodules':git('submodule','status').splitlines(),'targets':targets,
          'build_cache':[line for line in (build/'CMakeCache.txt').read_text().splitlines()
              if re.match(r'^(CMAKE_BUILD_TYPE|BUILD_TESTING|NEVERD_LLVM_PREBUILT|LLVM_DIR|CMAKE_CXX_COMPILER):',line)]}
write(root/'identity.json',identity)
run([sys.executable,'scripts/check_clang_format.py','--base',identity['base'],'--head',head],'format.log')
run(['git','diff','--check',identity['base'],head],'diff-check.log')
run([sys.executable,'scripts/check_docs_i18n.py'],'docs-final.log')
run([sys.executable,'-m','unittest','scripts.tests.test_sbf_corpus','scripts.tests.test_sbf_artifacts','scripts.tests.test_sbf_artifact_producers'],'python-final.log')
run([build/'bin/NeverDSBFProgramImageTests','--gtest_filter=SBFRegisterTraceTest.*'],'trace-unit.log')
run(['ctest','--test-dir',build,'-C','Release','-L','^NeverDSBF(ProgramImageTests|AnalyzerTests|SemanticTests|ISAConformanceTests|SolanaModelTests)$',
     '--output-on-failure','--no-tests=error','--parallel','4'],'ctest.log',dict(os.environ,NEVERD_RUN_SBF_PROTOCOL_CEILING_SCALE='1'))
run([sys.executable,root/'check-production.py',worker],'production-check.log')
assert sha(worker)==identity['worker_sha256'] and git('rev-parse','HEAD')==head
run([sys.executable,root.parent.parent/'run-final-original-budgets-dec02.py',repo,fixed,worker],'fixed-driver.log')
assert sha(worker)==identity['worker_sha256'] and git('rev-parse','HEAD')==head
run([sys.executable,root/'focus-final.py',repo,worker],'lifinity-final.log')
print('all final runs finished',head,identity['worker_sha256'])
