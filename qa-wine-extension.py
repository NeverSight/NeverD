import contextlib
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

from scripts import check_windows_registration_nested_try as nested

group = sys.argv[1]
root = Path("build-windows-eh").resolve()
reports = Path("wine-results") / group
reports.mkdir(parents=True)
prefix = Path(os.environ["RUNNER_TEMP"]) / "neverd-wine32"
base = [str(root/"bin/NeverDWindowsRegistrationNativeTests"), str(root/"bin/neverd")]
common = ["--test-binary", base[0], "--patch-binary", base[1]]
def run(script, args):
    return subprocess.run([sys.executable, "scripts/" + script, *map(str,args)]).returncode

if group == "source":
    names = {}
    for label, script, name, args in [
        ("native-cxx","check_windows_registration_cxx_rewrite.py","registration-cxx-rewrite.json",common+["--input-root",root/"cxx-source-inputs","--wine-prefix",prefix]),
        ("saved-esp","check_windows_registration_cxx_rewrite.py","registration-cxx-rewrite.json",common+["--input-root",root/"cxx-source-inputs","--saved-stack-probe","--wine-prefix",prefix]),
        ("prologues","check_windows_registration_prologue.py","report.json",["--test-binary",root/"bin/NeverDRegistrationEHTests","--runtime-libs",root/"cxx-source-inputs/runtime-libs","--wine","wine","--wine-prefix",prefix]),
        ("xcpt4-x64","check_windows_xcpt4_source.py","xcpt4-source.json",["--neverd",base[1],"--wine","wine","--wine-prefix",Path(os.environ["RUNNER_TEMP"])/"neverd-wine64"])]:
        dest = root / ("extra-"+label)
        status = run(script,[*args,"--output",dest])
        report = json.loads((dest/name).read_bytes())
        (reports/(label+".json")).write_text(json.dumps(report))
        names[label] = status == 0 and report["passed"]
        if label in ("native-cxx","saved-esp"):
            names[label] &= sorted((c["case"],len(c["observations"])) for c in report["cases"]) == [("reference",18),("value",18)]
        if label == "prologues":
            names[label] &= len(report["cases"]) == 24 and all(c["passed"] for c in report["cases"])
        if label == "xcpt4-x64":
            names[label] &= report.get("original_cases") == {"passed":89,"skipped":[29]}
    print(names)
    sys.exit(not all(names.values()))

profiles = {
    "nested": ["nested","objects"],
    "cleanup": ["destructors","destructor-graphs","destructor-results"],
    "members": ["reference-members","member-arguments","copies"],
    "initializers": ["initializers","delegating"]}
reference = json.loads(Path("qa-wine-reference.json").read_bytes())
actual = {}
template = Path(nested.__file__).read_text()
for original, selected in [
    ("for kind, optimization in profile.forms.items():","for kind, optimization in [(case_form, profile.forms[case_form])]:"),
    ("for control in (False, True):","for control in [case_control]:")]:
    assert template.count(original) == 1
    template = template.replace(original, selected)
scope = dict(nested.__dict__)
exec(compile(template,nested.__file__,"exec"), scope)
for name in profiles[group]:
    for form in nested.source_profile(name).forms:
        for control in (False, True):
            key = name+"-"+form+("-control" if control else "")
            scope.update(case_form=form, case_control=control)
            with tempfile.TemporaryDirectory(dir=os.environ["RUNNER_TEMP"]) as td:
                sys.argv = [nested.__file__, "--profile",name,"--test-binary",str(root/"bin/NeverDWindowsRegistrationRealignedTests"),"--patch-binary",base[1],"--runtime-libs",str(root/"cxx-source-inputs/runtime-libs"),"--output",td]
                with (reports/"observations.log").open("a") as dest, contextlib.redirect_stdout(dest):
                    status=scope["main"]()
                report=json.loads((Path(td)/"nested-try-rewrite.json").read_bytes())
                (reports/(key+".json")).write_text(json.dumps(report))
                if status == 0 and report["passed"]:
                    assert len(report["cases"]) == 1
                    images=report["cases"][0]["images"]
                    assert sorted((r["image"],r["runtime"]["exit_code"]) for r in images) == sorted((v+s+".exe",int(control)) for v in ("original","product","cli-section","cli-inplace") for s in ("","-rebased"))
                    failures=[]
                else:
                    command=report["commands"][-1]
                    failures=sorted(set(re.findall(r"^\[  FAILED  \] (\w+\.\w+) \(",command.get("stdout",""),re.M)))
                    if not failures: failures=[report.get("error") or "missing execution"]
                actual[key]=failures
                print(key,"passed" if not failures else failures,flush=True)
assert {key for key,v in reference.items() if v["profile"] in profiles[group]} == set(actual)
diff={key:{"current":failures,"previous":reference[key]["failures"]} for key,failures in actual.items() if failures and failures != reference[key]["failures"]}
summary={"admitted":[k for k,v in actual.items() if not v],"refused":{k:v for k,v in actual.items() if v},"new_or_changed_failures":diff}
(reports/"summary.json").write_text(json.dumps(summary,indent=2))
print("admitted", len(summary["admitted"]),"refused",len(summary["refused"]),"changed failures",diff)
sys.exit(any(actual.values()))
