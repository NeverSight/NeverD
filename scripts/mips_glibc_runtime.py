"""Run the static glibc exception fixture on the NeverSight microMIPS CPU models."""

import os

from mips_elf_runtime import map_image, micromips_engine
from mips_relink_linkage import SET_THREAD_AREA


# Linux MIPS UAPI unistd_o32.h, unistd_n32.h and unistd_n64.h. The startup
# path uses getrlimit on the ELF32 ABIs and prlimit64 on n64.
SYSCALLS = {
    "o32": {4045: "brk", 4076: "getrlimit", 4125: "mprotect", 4246: "exit_group", 4252: "set_tid_address",
            4298: "readlinkat", 4309: "set_robust_list", 4353: "getrandom", 4367: "rseq"},
    "n32": {6010: "mprotect", 6012: "brk", 6095: "getrlimit", 6205: "exit_group", 6213: "set_tid_address",
            6261: "readlinkat", 6272: "set_robust_list", 6317: "getrandom", 6331: "rseq"},
    "n64": {5010: "mprotect", 5012: "brk", 5205: "exit_group", 5212: "set_tid_address", 5257: "readlinkat",
            5268: "set_robust_list", 5297: "prlimit64", 5313: "getrandom", 5327: "rseq"},
}
PAGE = 4096
STACK_SIZE = 8 * 1024 * 1024
EXEC_NAME = b"/neverd/typed-program"


def page_end(address):
    return (address + PAGE - 1) & -PAGE


def initialize_process(uc, image, stack_top):
    from unicorn import UC_PROT_READ, UC_PROT_WRITE
    from unicorn import mips_const as mips

    map_image(uc, image, set(), enforce_permissions=True)
    loads = [segment for segment in image.iter_segments() if segment["p_type"] == "PT_LOAD"]
    begin = image["e_phoff"]
    end = begin + image["e_phentsize"] * image["e_phnum"]
    header_segment, = (s for s in loads if s["p_offset"] <= begin and end <= s["p_offset"] + s["p_filesz"])
    phdr = header_segment["p_vaddr"] + begin - header_segment["p_offset"]
    width = image.elfclass // 8
    order = "little" if image.little_endian else "big"
    uc.mem_map(stack_top - STACK_SIZE, STACK_SIZE, UC_PROT_READ | UC_PROT_WRITE)
    name, entropy = stack_top - 128, stack_top - 64
    uc.mem_write(name, EXEC_NAME + b"\0")
    uc.mem_write(entropy, os.urandom(16))
    # argc, argv, an empty environment and the Linux ELF auxiliary vector.
    words = [1, name, 0, 0, 3, phdr, 4, image["e_phentsize"], 5, image["e_phnum"], 6, PAGE,
             7, 0, 8, 0, 9, image["e_entry"], 11, 1000, 12, 1000, 13, 1000, 14, 1000,
             16, 0, 17, 100, 23, 0, 25, entropy, 31, name, 0, 0]
    stack = (name - len(words) * width) & -16
    uc.mem_write(stack, b"".join(value.to_bytes(width, order) for value in words))
    uc.reg_write(mips.UC_MIPS_REG_SP, stack)
    return page_end(max(s["p_vaddr"] + s["p_memsz"] for s in loads))


def execute_glibc_fixture(image, profile, expected):
    from unicorn import UC_HOOK_INTR, UC_PROT_READ, UC_PROT_WRITE
    from unicorn import mips_const as mips

    uc = micromips_engine(image, profile.release, wide=profile.abi != "o32")
    # Leave room for brk above an n64 executable linked above 4 GiB.
    stack_top = 0x200000000 if image.elfclass == 64 else 0x70000000
    heap = current_break = initialize_process(uc, image, stack_top)
    width = image.elfclass // 8
    order = "little" if image.little_endian else "big"
    mask = (1 << image.elfclass) - 1
    numbers = {**SYSCALLS[profile.abi], SET_THREAD_AREA[profile.abi]: "set_thread_area"}
    exits = []
    clear_tid = 0

    def write_output(address, data):
        # A host-side Unicorn write bypasses guest protection. Require a
        # writable destination before servicing a kernel output.
        if data and not any(start <= address and address + len(data) - 1 <= end and perm & UC_PROT_WRITE
                            for start, end, perm in uc.mem_regions()):
            raise ValueError(f"glibc fixture syscall output outside writable memory at {address:#x}")
        if data:
            uc.mem_write(address, data)

    def interrupt(engine, number, _):
        nonlocal current_break, clear_tid
        nr = engine.reg_read(mips.UC_MIPS_REG_V0)
        op = numbers.get(nr)
        a, b, c, d = (engine.reg_read(reg) & mask for reg in
                      (mips.UC_MIPS_REG_A0, mips.UC_MIPS_REG_A1, mips.UC_MIPS_REG_A2, mips.UC_MIPS_REG_A3))
        result, error = 0, 0
        if number != 17 or op is None:
            raise ValueError(f"{profile.name}: unexpected interrupt {number}, syscall {nr} at "
                             f"{engine.reg_read(mips.UC_MIPS_REG_PC):#x}")
        if op == "brk":
            if heap <= a < stack_top - STACK_SIZE:
                old, new = page_end(current_break), page_end(a)
                if new > old:
                    engine.mem_map(old, new - old, UC_PROT_READ | UC_PROT_WRITE)
                elif new < old:
                    engine.mem_unmap(new, old - new)
                current_break = a
            result = current_break
        elif op == "set_thread_area":
            engine.reg_write(mips.UC_MIPS_REG_CP0_USERLOCAL, a)
        elif op == "set_tid_address":
            clear_tid, result = a, 1
        elif op in ("rseq", "set_robust_list"):
            result, error = 89, 1  # MIPS ENOSYS, as in the distribution's qemu-user.
        elif op == "getrlimit" and a == 3:
            write_output(b, STACK_SIZE.to_bytes(width, order) + b"\xff" * width)
        elif op == "prlimit64" and (a, b, c) == (0, 3, 0):
            write_output(d, STACK_SIZE.to_bytes(8, order) + b"\xff" * 8)
        elif op == "readlinkat" and a == (-100 & mask) and bytes(engine.mem_read(b, 15)) == b"/proc/self/exe\0":
            data = EXEC_NAME[:d]
            write_output(c, data)
            result = len(data)
        elif op == "getrandom" and b == width and c == 1:
            write_output(a, os.urandom(b))
            result = b
        elif op == "mprotect" and a % PAGE == 0 and c == UC_PROT_READ:
            engine.mem_protect(a, page_end(b), UC_PROT_READ)
        elif op == "exit_group":
            if clear_tid:
                write_output(clear_tid, bytes(4))
            exits.append(a)
            engine.emu_stop()
            return
        else:
            raise ValueError(f"{profile.name}: unexpected {op} arguments {(a, b, c, d)}")
        engine.reg_write(mips.UC_MIPS_REG_A3, error)
        engine.reg_write(mips.UC_MIPS_REG_V0, result)

    uc.hook_add(UC_HOOK_INTR, interrupt)
    uc.emu_start(image["e_entry"], 0, count=4_000_000)
    if exits != [expected]:
        raise ValueError(f"{profile.name}: expected exit_group({expected}), observed {exits} "
                         f"at {uc.reg_read(mips.UC_MIPS_REG_PC):#x}")
