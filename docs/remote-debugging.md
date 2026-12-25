# Remote debugging

`neverd debug` drives a program that runs under a GDB remote stub:
`gdbserver`, `lldb-server`, QEMU's gdbstub, or any other stub that speaks
GDB's [remote serial protocol](https://sourceware.org/gdb/current/onlinedocs/gdb.html/Remote-Protocol.html)
and describes its registers. It reaches the stub, runs the operations one
command line lists, reports each, and leaves. The support is experimental.

The stub starts or attaches to the program; NeverD is the client only. It
reaches a stub that listens, or runs the stub's command itself and speaks
to it on its standard input and output:

```sh
lldb-server gdbserver 127.0.0.1:1234 -- ./program argument
neverd debug --connect 127.0.0.1:1234 --binary ./program \
  --do "break twice; continue; regs; mem counter 4; step; continue"

neverd debug --binary ./program --do "break twice; continue" \
  -- gdbserver - ./program argument
```

```text
connected: x86_64, 138 registers, little-endian (stub), load bias 0x0 (auxv)
break 0x401136 <twice>
continue: stopped by SIGTRAP (breakpoint) at 0x401136 <twice> thread 0x38ca2e
  line 17 (next): return (uint64_t)(uint32_t)counter + (uint64_t)x * 2;
regs
  rax      0x7ffff7e19de8
  ...
  rip      0x401136 <twice>
mem 0x404018 <counter>: 07000000
step: stopped by SIGTRAP (trace) at 0x40113a <twice+0x4> thread 0x38ca2e
  line 17 (next): return (uint64_t)(uint32_t)counter + (uint64_t)x * 2;
continue: exited with status 51
```

## Options

| Option | Meaning |
| --- | --- |
| `--connect STUB` | A stub that listens: `host:port` (an empty host is this one, an IPv6 host goes in brackets), or `unix:PATH` for a Unix socket on a POSIX host. |
| `-- COMMAND...` | Instead of `--connect`, on a POSIX host: the stub's command, run with its standard input and output as the connection, as `gdbserver - PROGRAM`, `lldb-server gdbserver --fd 0 -- PROGRAM` and `qemu-system-x86_64 -gdb stdio` serve it. The command is found on the `PATH`. Its program is killed when the operations are done, unless the last one is `detach` or `kill`. |
| `--do OPERATIONS` | The operations, parted by `;`. Required. |
| `--binary FILE` | The program's file. Its functions and data symbols name addresses, addresses may be given by name, and a stop shows its line of the function's pseudocode. |
| `--load-bias OFFSET` | How far past its link addresses the file lies. Without it, for an ELF program, the bias is the entry address of the stub's auxiliary vector (`AT_ENTRY`) less the file's entry, which finds a position-independent program wherever it is loaded. |
| `--load-address ADDRESS` | Where the file's lowest link address lies, instead of the bias. |
| `--module NAME` | The file is a shared library of the process, named as the dynamic linker has it or by its file name: its bias comes from the linker's list (`qXfer:libraries-svr4`). |
| `--advance` | With `--module`: where the library is not mapped yet, or the list cannot be read, as at a program's first instruction, run the program to its entry first. The loader and what it runs execute. |
| `--no-pseudocode` | Report stops without their line of pseudocode; no function is decompiled. |
| `--byte-order little\|big` | The target's byte order. Without it: the stub's own word (`lldb-server` says it), else the header of `--binary` (ELF, Mach-O, PE), else the order GDB takes for the architecture when no program says otherwise. |
| `--reply-ms N` | How long the stub may take to answer a packet (5000). |
| `--run-ms N` | How long `continue`, `step` or `wait` waits for the program's stop (10000). |
| `--json` | One JSON object instead of text. |

## Operations

An address is a number, as the process has it; `link:` and a number, as the
file links it; or with `--binary` the name of a function or of a data
symbol. Each may be followed by `+` and an offset, as a report writes
`main+0x2b`.

| Operation | Effect |
| --- | --- |
| `state` | Why the program is stopped. |
| `regs`, `regs all` | The general registers, as `info registers` of GDB lists them, or every register. |
| `reg NAME` | One register, a part of another included where the stub describes one (`eax`). |
| `wreg NAME VALUE` | Write a register of at most 64 bits. |
| `mem ADDR SIZE` | Read memory. |
| `wmem ADDR HEX` | Write the bytes `HEX` spells. |
| `break ADDR [KIND]`, `clear ADDR [KIND]` | Set or clear a software breakpoint. `KIND` is the breakpoint's kind as the protocol has it, on most targets the size of its instruction: 1 on x86 and 4 on ARM, AArch64, RISC-V, MIPS and PowerPC unless given, so Thumb and compressed RISC-V code take `2`. |
| `hbreak ADDR [KIND]`, `hclear ADDR [KIND]` | Set or clear a hardware breakpoint. |
| `watch`, `rwatch`, `awatch ADDR SIZE` | Set a watchpoint on writes, reads or both. |
| `unwatch`, `unrwatch`, `unawatch ADDR SIZE` | Clear it. |
| `breakpoints` | The breakpoints and watchpoints this session has set. |
| `continue` | Run to the next stop; a program still running after `--run-ms` is interrupted. |
| `step` | Run the current thread one instruction. |
| `go` | Continue without waiting. Until its stop is taken, nothing of the program is read or written. |
| `wait` | Take the running program's stop; after `--run-ms` without one it reports `running`, which is no failure. |
| `interrupt` | Interrupt the running program and take its stop. |
| `threads`, `thread ID` | List the threads; read and step thread `ID` from now on. |
| `libraries` | The shared libraries of the process and the load bias of each. |
| `features` | What the stub says it supports. |
| `detach`, `kill` | Leave the program running, or end it. |

The first operation that fails ends the run with exit status 1; the
operations before it stay reported.

When the operations are done, a stub reached with `--connect` is left as it
is: what becomes of the program then is the stub's own rule (`gdbserver`
keeps it stopped and listens again unless started with `--once`;
`lldb-server` ends it).

## What a report holds

Text mode prints one line per operation, registers one per line, and under
a stop its line of pseudocode. `--json` prints:

```json
{
  "architecture": "x86_64",
  "byte_order": "little", "byte_order_from": "stub",
  "load_bias": "0x0", "load_bias_from": "auxv",
  "operations": [
    {"op": "break", "address": "0x401136", "symbol": "twice"},
    {"op": "continue", "stop": {"kind": "stopped", "signal": 5,
      "signal_name": "SIGTRAP", "reason": "breakpoint", "pc": "0x401136",
      "symbol": "twice", "thread": "0x38ca2e",
      "pseudocode": {"line": 17, "anchor": "next",
        "text": "return (uint64_t)(uint32_t)counter + (uint64_t)x * 2;"}}}
  ]
}
```

- `byte_order_from` is `given`, `stub`, `binary` or `architecture`;
  `load_bias_from` is `given`, `auxv`, `module` or `none` (a stub without an
  auxiliary vector, or a program that is no ELF file: the program is taken
  at its link addresses, and a warning says so). `at_end` is `killed` where
  the program of a stub's command was killed when the operations were done.
- A stop's `kind` is `stopped` (with `signal`), `exited` (with `status`) or
  `terminated` (with the `signal` that ended the program). `signal_name` is
  present where the number has one name: GDB's numbering unless the stub
  says it reports its host's, and then Linux's numbers on the architectures
  that share its general table, else only the numbers every host shares.
- `reason` is the stub's own (`lldb-server`), or `breakpoint` and
  `watchpoint` from GDB's stop keys; `watch_address` and `watch_symbol` say
  what a watchpoint's access touched. `output` is what the program wrote
  before it stopped, where the stub forwards it.
- `pseudocode` is the stop's line in the C that `neverd decompile --func`
  writes for the function, counted from 1, without its indentation.
  `anchor` says how the line was found: `exact` where a statement was made
  from the instruction at the program counter; `next` for the first
  statement made from a later instruction, which is the statement the
  instruction leads to; `last` where none follows. A function that does
  not decompile gives `pseudocode_error` with the reason, and the stop
  stands without a line.
- `go` and `wait` report `"running": true` while the program has not
  stopped.
- A register row has `name`, `bits`, `bytes` in the target's order, and
  `value` for registers of at most 64 bits; `value` is `null` where the
  stub has no value. `symbol` names what the value points into.
- A failed operation has `error` in place of its result.

## How the session works

- **Registers** come from the stub's target description (`target.xml` and
  the files it includes). GDB's descriptions give registers in the order of
  their numbers; `lldb-server` gives each an offset of its own, and parts of
  registers. Both layouts are read. A register past the end of the `g`
  packet is read on its own.
- **Stepping off a breakpoint.** A breakpoint where the thread stands is
  lifted for one step and set again before the program continues, as GDB
  does, so the program does not stop where it already is.
- **Symbols** are the functions NeverD finds in `--binary` and its data
  symbols. An address inside a function is `name+0x10`. Where the file gives
  a function no size, it reaches to the next function, as far as the image
  holds bytes.
- **A shared library** is debugged with its own file as `--binary` and
  `--module`: breakpoints by its function names, stops named and shown with
  their pseudocode as in a program.
- **After the program ends** nothing of it is read, written or resumed: the
  operation fails with `the program has ended`.

## Limits

- The protocol has no authentication and no encryption. Connect to a stub
  on this host or through a tunnel you trust; whoever reaches the stub's
  port controls the program. A stub's command after `--` is run as given,
  with this user's rights.
- All-stop mode only: no non-stop mode, no reverse execution, no
  tracepoints, no host file access, and no launching or attaching through
  the stub (`extended-remote`).
- No stack walk and no local variables. A stop's line is a line of NeverD's
  pseudocode, not of the program's source, and it follows the instruction
  each statement was made from: an instruction the decompiler folded into
  another statement shows the next statement after it in address order.
- One file is named in a session: the program, or with `--module` one
  shared library. Addresses in the others have no names. A data symbol is
  named where the file itself holds it; where the program holds a copy of
  a library's variable, the copy is at another address.
- A breakpoint's kind is not read from the code: Thumb and compressed
  RISC-V code need `break ADDR 2`.
- On an x86 system in real mode the program counter is an offset in its code
  segment while breakpoints take linear addresses; the two differ.
- A stub's command needs a POSIX host, as a Unix socket does. What the
  command writes on its standard output outside the protocol's packets is
  dropped, as GDB drops it.
- There is no GUI or agent surface for a session yet.

The tests serve stubs of their own in both register layouts, on a socket
and as a command, and run programs under `lldb-server` or `gdbserver` where
the host has one; see [testing](testing.md). By hand the client was also
run against QEMU's gdbstub with an x86-64 system.
