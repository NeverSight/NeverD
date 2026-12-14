# Linux x86 site replay

Use a disposable, diskless QEMU guest. The reference and each projection run
as separate test modules so WARN_ONCE state cannot leak between cases.
The test uses public Linux static-key operations; it never loads code on the host.

Prepare on a host with a Release NeverD CLI, Clang, ld.lld and pyelftools.
Use a fresh output directory for each run.

```sh
for arch in amd64 i386; do
  python3 scripts/verify_x86_linux_sites.py prepare "$arch" /tmp/sites \
    --neverd build-release/bin/neverd
done
```

Boot on Linux with QEMU system emulation, cpio, GCC, binutils, a static
BusyBox for the guest architecture and the matching configured kernel build
tree. Use test kernels with modules and unloading enabled, jump labels,
verbose BUG records, a serial console and nonfatal warnings. The fixture
uses x86-64 relative and i386 absolute BUG records and relative jump labels.
Use only guest kernels that accept the test module. Example for Debian
6.1; change the paths and compiler prefixes to match the two builds.

```sh
python3 scripts/verify_x86_linux_sites.py boot amd64 /tmp/sites \
  --kernel /inputs/amd64.bzImage --headers /usr/src/linux-headers-6.1.0-50-amd64 \
  --busybox /inputs/amd64/busybox --cross-compile x86_64-linux-gnu-
python3 scripts/verify_x86_linux_sites.py boot i386 /tmp/sites \
  --kernel /inputs/i386.bzImage --headers /usr/src/linux-headers-6.1.0-50-686-pae \
  --busybox /inputs/i386/busybox --cross-compile i686-linux-gnu-
```

Each architecture runs the assembly reference and three C projections
(HighC, LLVMC, LLVMC with LLVM optimization disabled), each compiled
unchanged at Clang O0 and O2. LLVMC external storage comes from the
fixture's ELF load segments. The callbacks observe the path taken by the
nested guard. Traces 13, 23 and 3 mean first then finish, second then
finish, and finish alone.

Check `ARCH/serial.log` for the two distinct warning locations per case,
two continuations from the once site but only one report, and all five
observations of the normal and inverted two- and five-byte branches.
Guest initialization fails on wrong return values or callback order. The
host rejects missing, extra or out-of-order observations and incomplete
boots. Passing qualifies these paths on the tested build, not arbitrary
kernel functions, other table layouts or physical processors.
