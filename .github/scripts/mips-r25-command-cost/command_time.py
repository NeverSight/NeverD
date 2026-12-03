"""Measure elapsed time and CPU of a command including its waited-for descendants."""
import os
import subprocess
import sys
import time


class WindowsJob:
    def __init__(self):
        import ctypes as c
        from ctypes import wintypes as w
        from ctypes import WinDLL

        class Accounting(c.Structure):
            _fields_ = [(name, c.c_longlong) for name in ("user", "kernel", "period_user", "period_kernel")]
            _fields_ += [(name, w.DWORD) for name in ("faults", "processes", "active", "terminated")]

        api = WinDLL("kernel32", use_last_error=True)
        api.CreateJobObjectW.argtypes = [w.LPVOID, w.LPCWSTR]
        api.CreateJobObjectW.restype = w.HANDLE
        api.GetCurrentProcess.argtypes = []
        api.GetCurrentProcess.restype = w.HANDLE
        api.AssignProcessToJobObject.argtypes = [w.HANDLE, w.HANDLE]
        api.AssignProcessToJobObject.restype = w.BOOL
        api.QueryInformationJobObject.argtypes = [w.HANDLE, c.c_int, w.LPVOID, w.DWORD, c.POINTER(w.DWORD)]
        api.QueryInformationJobObject.restype = w.BOOL
        self.job = api.CreateJobObjectW(None, None)
        if not self.job or not api.AssignProcessToJobObject(self.job, api.GetCurrentProcess()):
            raise c.WinError(c.get_last_error())
        self.api = api
        self.record = Accounting()

    def sample(self):
        import ctypes as c
        if not self.api.QueryInformationJobObject(self.job, 1, c.byref(self.record), c.sizeof(self.record), None):
            raise c.WinError(c.get_last_error())
        # The measuring process belongs to the job before it spawns the CLI.
        # Subtract its CPU from the cumulative counters for the process tree.
        return (100 * (self.record.user + self.record.kernel) - time.process_time_ns(), self.record.processes)


class Clock:
    def __init__(self):
        self.job = WindowsJob() if os.name == "nt" else None

    def measure(self, args, directory):
        before = self.job.sample() if self.job else None
        start = time.perf_counter_ns()
        with subprocess.Popen(args, cwd=directory, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as child:
            if self.job:
                stderr = child.communicate(timeout=180)[1]
                elapsed = time.perf_counter_ns() - start
                cpu, processes = self.job.sample()
                cpu -= before[0]
                processes -= before[1]
            else:
                pid, status, usage = os.wait4(child.pid, 0)
                elapsed = time.perf_counter_ns() - start
                assert pid == child.pid
                child.returncode = os.waitstatus_to_exitcode(status)
                stderr = child.stderr.read()
                cpu = round((usage.ru_utime + usage.ru_stime) * 1e9)
                processes = None
            if child.returncode:
                raise RuntimeError((child.returncode, stderr.decode(errors="replace")[-1200:]))
        return dict(cpu=cpu, wall=elapsed, processes=processes)

    def check(self, directory):
        child = "import time\ns=time.process_time()\nwhile time.process_time()-s<0.125: pass"
        parent = "import sys,subprocess;subprocess.run([sys.executable,'-c',sys.argv[1]],check=True)"
        observed = self.measure([sys.executable, "-c", parent, child], directory)
        if observed["cpu"] < 100_000_000 or self.job and observed["processes"] != 2:
            raise RuntimeError(("grandchild CPU calibration", observed))
        return observed
