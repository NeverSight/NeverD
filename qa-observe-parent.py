import hashlib, json, os, re, subprocess, sys, tempfile
from pathlib import Path

image = Path(sys.argv[1]).resolve()
if hashlib.sha256(image.read_bytes()).hexdigest() != '57edc0c2dff4ea80b4a2f0a85acbd31be23238d03219d3448fec5470915a4ada':
    raise ValueError('unexpected original image')
cdb = Path(os.environ['ProgramFiles(x86)']) / 'Windows Kits/10/Debuggers/x86/cdb.exe'
out = Path('dispatch-evidence').resolve()
out.mkdir()
with tempfile.TemporaryDirectory() as path:
    directory = Path(path)
    command = directory / 'commands.txt'
    command.write_text(r""".expr /s masm
sxn av
sxn dz
sxn 0xc0000095
sxn 0xc000008e
sxn 0xc0000094
sxn *
bp /1 @$exentry
g
r $t0 = @$exentry-0x6e36
bp /1 @$t0+0x176d
g
.printf "NDA raise %x %x %x %x %x %x\n", @eip-@$t0, dwo(@ebp-4), dwo(@ebp-0x1c), dwo(@esp), dwo(@esp+4), dwo(@$teb)
sxe 0xc0000095
g
.lastevent
.exr -1
sxn 0xc0000095
bp /1 @$t0+0x17a3
gh
.printf "NDA failure %x %x %x %x %x %x\n", @eip-@$t0, dwo(@ebp-4), dwo(@ebp-0x1c), dwo(@esp)-@$t0, dwo(@esp+4), dwo(@$teb)
bp /1 @$t0+0x17a8
g
.printf "NDA after %x %x %x %x %x %x\n", @eip-@$t0, dwo(@ebp-4), dwo(@ebp-0x1c), dwo(@esp)-@$t0, dwo(@esp+4), dwo(@$teb)
g
q
""", encoding='ascii')
    with (out/'program.out').open('wb') as output, (out/'cdb.log').open('wb') as log:
        child = subprocess.Popen([str(image)], cwd=image.parent, stdin=subprocess.DEVNULL,
                                 stdout=output, stderr=subprocess.STDOUT, creationflags=4)
        try:
            run = subprocess.run([str(cdb), '-hd', '-y', path, '-cf', str(command), '-pb', '-pr', '-p', str(child.pid)],
                                 cwd=directory, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, timeout=90)
            if run.returncode or child.wait(timeout=10): raise RuntimeError('CDB or subject exited unsuccessfully')
        finally:
            if child.poll() is None: child.kill()
            child.wait()
log = (out/'cdb.log').read_text(errors='replace')
matches = re.findall(r'^NDA (raise|failure|after) ([a-fA-F0-9 ]+)$',log,re.M)
stops = [(name,[int(q,16) for q in row.split()]) for name,row in matches]
assert len(stops)==3 and [v[0] for v in stops]==['raise','failure','after'], stops
at, inside, after=(v[1] for v in stops)
assert at[:5] == [0x176d,3,1,0xc0000095,0] and inside[:5]==[0x17a3,0xffffffff,1,0xa0bc,1] and after[:5]==[0x17a8,*inside[1:5]] and at[-1]==inside[-1]==after[-1], stops
assert re.search(r'ExceptionCode:\s*c0000095',log,re.I) and 'first chance' in log.lower()
rows=re.findall(r'^\s*test(\d+)\.\.\.(.*)$',(out/'program.out').read_text(errors='replace'),re.M)
assert [int(k) for k,v in rows]==list(range(1,91)) and rows[3][1].strip().lower().startswith('failed') and re.search(r'\b1\b',rows[3][1]), rows
from scripts.check_windows_xcpt4_source import check_runtime
original=subprocess.run([str(image)],cwd=image.parent,capture_output=True,text=True,timeout=30,check=True)
check_runtime(dict(stdout=original.stdout,stderr=original.stderr,exit_code=original.returncode),pe32=True)
expected=re.findall(r'^\s*test(\d+)\.\.\.(.*)$',original.stdout,re.M)
assert all(x==y for x,y in zip(rows,expected,strict=True) if x[0]!='4') and expected[3]==('4','succeeded')
assert hashlib.sha256(image.read_bytes()).hexdigest() == '57edc0c2dff4ea80b4a2f0a85acbd31be23238d03219d3448fec5470915a4ada'
(out/'normal.out').write_text(original.stdout)
result=dict(image=hashlib.sha256(image.read_bytes()).hexdigest(), native_ucrt=hashlib.sha256((Path(os.environ['SystemRoot'])/'SysWOW64/ucrtbase.dll').read_bytes()).hexdigest(),test4=rows[3][1].strip(),other_passed=84,other_skipped=5,program_exit=0,stops=dict(stops))
(out/'result.json').write_text(json.dumps(result,indent=2))
print(result)
