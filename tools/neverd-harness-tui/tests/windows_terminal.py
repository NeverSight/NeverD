"""Drive the console executable through Windows 10 1809+ ConPTY.

Win32 setup and shutdown contract:
https://learn.microsoft.com/windows/console/creating-a-pseudoconsole-session
"""

from contextlib import ExitStack, contextmanager
import ctypes
from ctypes import wintypes as w
import msvcrt
import os
import queue
import struct
import subprocess
import threading

kernel = ctypes.WinDLL("kernel32", use_last_error=True)


def function(name, result, *args):
    api = getattr(kernel, name)
    api.restype = result
    api.argtypes = args
    return api


class Coord(ctypes.Structure):
    _fields_ = [("X", w.SHORT), ("Y", w.SHORT)]


class StartupInfo(ctypes.Structure):
    _fields_ = [
        ("cb", w.DWORD), ("reserved", w.LPWSTR), ("desktop", w.LPWSTR), ("title", w.LPWSTR),
        ("x", w.DWORD), ("y", w.DWORD), ("width", w.DWORD), ("height", w.DWORD),
        ("columns", w.DWORD), ("rows", w.DWORD), ("fill", w.DWORD), ("flags", w.DWORD),
        ("show", w.WORD), ("reserved_size", w.WORD), ("reserved_data", w.LPVOID),
        ("input", w.HANDLE), ("output", w.HANDLE), ("error", w.HANDLE),
    ]


class StartupInfoEx(ctypes.Structure):
    _fields_ = [("startup", StartupInfo), ("attributes", w.LPVOID)]


class ProcessInfo(ctypes.Structure):
    _fields_ = [("process", w.HANDLE), ("thread", w.HANDLE), ("pid", w.DWORD), ("tid", w.DWORD)]


size_t = ctypes.c_size_t
create_console = function("CreatePseudoConsole", w.LONG, Coord, w.HANDLE, w.HANDLE, w.DWORD,
                          ctypes.POINTER(w.HANDLE))
resize_console = function("ResizePseudoConsole", w.LONG, w.HANDLE, Coord)
close_console = function("ClosePseudoConsole", None, w.HANDLE)
initialize_attributes = function("InitializeProcThreadAttributeList", w.BOOL, w.LPVOID,
                                 w.DWORD, w.DWORD, ctypes.POINTER(size_t))
update_attribute = function("UpdateProcThreadAttribute", w.BOOL, w.LPVOID, w.DWORD, size_t,
                            w.LPVOID, size_t, w.LPVOID, ctypes.POINTER(size_t))
delete_attributes = function("DeleteProcThreadAttributeList", None, w.LPVOID)
create_process = function("CreateProcessW", w.BOOL, w.LPCWSTR, w.LPWSTR, w.LPVOID, w.LPVOID,
                          w.BOOL, w.DWORD, w.LPVOID, w.LPCWSTR,
                          ctypes.POINTER(StartupInfoEx), ctypes.POINTER(ProcessInfo))
wait = function("WaitForSingleObject", w.DWORD, w.HANDLE, w.DWORD)
exit_code = function("GetExitCodeProcess", w.BOOL, w.HANDLE, ctypes.POINTER(w.DWORD))
terminate = function("TerminateProcess", w.BOOL, w.HANDLE, w.UINT)
close_handle = function("CloseHandle", w.BOOL, w.HANDLE)


def checked(ok):
    if not ok:
        raise ctypes.WinError(ctypes.get_last_error())


def check_hresult(result):
    if result < 0:
        raise OSError(f"ConPTY failed with HRESULT 0x{result & 0xffffffff:08x}")


class ConsoleProcess:
    def __init__(self, info):
        self.handle = info.process
        self.pid = info.pid

    def poll(self):
        if self.handle is None:
            return self.returncode
        result = wait(self.handle, 0)
        if result == 258:  # WAIT_TIMEOUT
            return None
        if result != 0:  # WAIT_OBJECT_0
            raise ctypes.WinError(ctypes.get_last_error())
        status = w.DWORD()
        checked(exit_code(self.handle, ctypes.byref(status)))
        return status.value

    def close(self):
        self.returncode = None
        try:
            if self.poll() is None:
                if not terminate(self.handle, 1):
                    failure = ctypes.WinError(ctypes.get_last_error())
                    if self.poll() is None:
                        raise failure
                result = wait(self.handle, 10000)
                if result == 258:
                    raise TimeoutError("Windows console process did not stop")
                if result != 0:
                    raise ctypes.WinError(ctypes.get_last_error())
            self.returncode = self.poll()
        finally:
            checked(close_handle(self.handle))
            self.handle = None


@contextmanager
def launch(command, cwd, console):
    size = size_t()
    initialize_attributes(None, 1, 0, ctypes.byref(size))
    if not size.value:
        raise ctypes.WinError(ctypes.get_last_error())
    attributes = ctypes.create_string_buffer(size.value)
    checked(initialize_attributes(attributes, 1, 0, ctypes.byref(size)))
    try:
        # PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE takes the HPCON itself.
        checked(update_attribute(attributes, 0, 0x00020016, console,
                                 ctypes.sizeof(w.HANDLE), None, None))
        startup = StartupInfoEx()
        startup.startup.cb = ctypes.sizeof(startup)
        # Without explicit null handles, Windows can duplicate CTest's
        # redirected streams even when handle inheritance is disabled.
        # Let ConPTY populate all three (microsoft/terminal#11276).
        startup.startup.flags = subprocess.STARTF_USESTDHANDLES
        startup.attributes = ctypes.cast(attributes, w.LPVOID)
        info = ProcessInfo()
        argv = [os.fspath(value) for value in command]
        line = ctypes.create_unicode_buffer(subprocess.list2cmdline(argv))
        checked(create_process(argv[0], line, None, None, False, 0x00080000,  # EXTENDED_STARTUPINFO_PRESENT
                               None, os.fspath(cwd), ctypes.byref(startup), ctypes.byref(info)))
    finally:
        delete_attributes(attributes)
    process = ConsoleProcess(info)
    try:
        checked(close_handle(info.thread))
        yield process
    finally:
        process.close()


def encode_text(text):
    # ConPTY can synthesize Alt+numpad keys with no UnicodeChar even for
    # a BMP symbol such as ✨. Send Unicode as Win32 key records, one press
    # and release per UTF-16 unit (CSI Vk;Sc;Uc;Kd;Cs;Rc _). Leave the
    # ASCII VT sequences for movement, mouse and function keys intact.
    data = bytearray()
    for char in text:
        if char.isascii():
            data.extend(char.encode())
            continue
        for (unit,) in struct.iter_unpack("<H", char.encode("utf-16-le")):
            for down in (1, 0):
                data.extend(f"\x1b[0;0;{unit};{down};0;1_".encode("ascii"))
    return bytes(data)


class WindowsTerminal:
    def __init__(self, console, process, input_requests, chunks):
        self.console = console
        self.process = process
        self.input_requests = input_requests
        self.chunks = chunks

    def write(self, data):
        # A synchronous Win32 pipe write can block when the child stops
        # taking input. Leave the caller free to enforce the expect/quit
        # deadline. One writer preserves the ordering of every keystroke.
        # A draft can also be typed directly, without an eventual submit.
        # Translate at the console boundary so both paths type the same text.
        data = bytes(data)
        if data == b"\x1b":
            # A lone Escape is a key, not the start of a pending VT sequence.
            data = b"\x1b[27;1;27;1;0;1_\x1b[27;1;27;0;0;1_"
        elif not data.isascii():
            data = encode_text(data.decode())
        self.input_requests.put(data)

    def read(self, timeout):
        try:
            item = self.chunks.get(timeout=timeout)
        except queue.Empty:
            return b""
        if isinstance(item, OSError):
            raise item
        return item

    def resize(self, columns, rows=40):
        check_hresult(resize_console(self.console, Coord(columns, rows)))


def send_input(input_file, requests, chunks):
    try:
        for data in iter(requests.get, None):
            remaining = memoryview(data)
            while remaining:
                written = input_file.write(remaining)
                if not written:
                    raise BrokenPipeError("Windows console input was closed")
                remaining = remaining[written:]
    except OSError as error:
        chunks.put(error)


def drain(output, chunks):
    try:
        while data := output.read(65536):
            chunks.put(data)
    except OSError as error:
        if getattr(error, "winerror", None) not in (109, 232):  # broken pipe or closing pipe
            chunks.put(error)
    finally:
        chunks.put(b"")


@contextmanager
def windows_terminal(command, cwd, columns, rows):
    with ExitStack() as owned:
        input_r, input_w = os.pipe()
        input_read = owned.enter_context(os.fdopen(input_r, "rb", buffering=0))
        input_write = owned.enter_context(os.fdopen(input_w, "wb", buffering=0))
        output_r, output_w = os.pipe()
        output_read = owned.enter_context(os.fdopen(output_r, "rb", buffering=0))
        output_write = owned.enter_context(os.fdopen(output_w, "wb", buffering=0))
        chunks = queue.SimpleQueue()
        reader = threading.Thread(target=drain, args=(output_read, chunks), daemon=True)
        reader.start()
        console = w.HANDLE()
        requests = queue.SimpleQueue()
        writer = threading.Thread(target=send_input, args=(input_write, requests, chunks), daemon=True)
        try:
            check_hresult(create_console(Coord(columns, rows), msvcrt.get_osfhandle(input_r),
                                         msvcrt.get_osfhandle(output_w), 0, ctypes.byref(console)))
            with launch(command, cwd, console) as process:
                # conhost owns its ends now.
                input_read.close()
                output_write.close()
                writer.start()
                yield WindowsTerminal(console, process, requests, chunks)
        finally:
            requests.put(None)
            # Release these even on a failed CreateProcessW. Keep draining
            # output while closing HPCON, including on hosts before 24H2
            # where ClosePseudoConsole waits for conhost to finish.
            input_read.close()
            output_write.close()
            if console.value is not None:
                close_console(console)
            reader.join(timeout=10)
            if writer.ident is not None:
                writer.join(timeout=10)
            if reader.is_alive() or writer.is_alive():
                raise TimeoutError("Windows console pipes did not close")
