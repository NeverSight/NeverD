**Languages**: [English](sbf.md) | [简体中文](zh-CN/sbf.md) | [繁體中文](zh-TW/sbf.md) | [日本語](ja/sbf.md) | [한국어](ko/sbf.md) | [Français](fr/sbf.md) | [Deutsch](de/sbf.md) | [Español](es/sbf.md) | [Italiano](it/sbf.md) | [Русский](ru/sbf.md) | [العربية](ar/sbf.md)

# Solana SBF decompilation

[← Documentation Index](README.md)

NeverD loads Solana deploy artifacts as first-class SBF programs and exposes
the complete path through the CLI and `libneverd`:

```text
SBF ELF
  → version-aware ELF loader and verifier
  → lossless LowIR + CFG
  → normalized MedIR + register facts
  → recovered functions, syscalls, CPI/account observations, and regions
  → Solana program facts: program id, Anchor dispatch, addresses, lints
       ├─ verified LLVM IR
       ├─ portable C11
       └─ safe stable Rust
```

The implementation follows the current Anza `sbpf` VM rather than treating
Solana programs as generic Linux eBPF. Its version, opcode, syscall, relocation,
call-argument ABI, and protocol metadata live in the `.def` databases under
`include/neverd/sbf/`; loaders and backends consume generated typed tables
instead of duplicating encodings or spellings.

The closed tables include `SBFVersions.def`, `SBFVersionFeatures.def`,
`SBFOpcodes.def`, `SBFRelocations.def`, `SBFArgumentRegisters.def`,
`SBFProtocolLimits.def`, `SBFValidationRules.def`, `SBFFaultCodes.def`,
`SBFEdgeKinds.def`, `SBFSyscalls.def`, `SBFSyscallMemory.def`,
`SBFSyscallRegistration.def`,
`SBFSourceStatuses.def`, `SBFCPIABI.def`, `SBFProgramInstructions.def`,
`SBFKnownAddresses.def`, `SBFAnchorNamespaces.def`, `SBFAnchorNames.def`,
`SBFAccountLayout.def`, `SBFLints.def`, and `SBFUpstreamSources.def`; ordinary
one-use diagnostics and LLVM block names remain local, matching LLVM's own
`.def` policy. These are typed registries for versions/features, syscalls,
faults, CFG edges, and generated-source ABI status, not stringly typed switches.
`SBFFaultCodes.def` owns stable execution-fault values;
`SBFSourceStatuses.def` separately owns the generated-source host ABI.

`SBFProtocolLimits.def` makes the numeric contract unambiguous: the enforced
current program-account-data/decode ceiling is 10 MiB, exactly `10'485'760`
bytes. The 65,536-instruction value is retained only as historical provenance
and a regression-test datum; it is not an active execution or decode limit.

After relocation, one immutable, VM-addressed `ProgramImage` is the semantic
source of truth. The decoder, interpreter, string recovery, LLVM backend, and
C/Rust backends all consume that same image; there is no independent rodata or
text copy that can drift from loader semantics.

The legacy loader is raw-first: it preserves file offsets and exact ELF
relocation provenance, fixes relative CALLs, then applies raw relocations once
in ELF ordinal order before materializing VM regions. Its fail-closed error
precedence is equally deliberate: text file/VM identity, relative CALL target,
relocation kind/site, entrypoint, then packed read-only layout. File-offset to
VM mapping is gap-aware, so sparse holes never shift later bytes or become
invented readable memory. Strict v3+ loading instead trusts bounded program
headers for runtime mapping and treats section/symbol tables only as optional
debug enrichment.

## Supported input and VM versions

The input is an ELF64 little-endian Solana program (`.so`). NeverD supports the
two layouts used by the current VM:

| SBF version | ELF layout | Machine IDs | Important ISA behavior | Status |
|-------------|------------|-------------|------------------------|--------|
| v0 | legacy sections and relocations | `EM_BPF`, `EM_SBPF` | fixed frames with virtual gaps, LDDW, legacy memory opcodes | legacy |
| v1 | legacy sections and relocations | `EM_BPF`, `EM_SBPF` | manually adjusted stack frames | legacy |
| v2 | legacy sections and relocations | `EM_BPF`, `EM_SBPF` | PQR arithmetic, moved memory encodings, swapped immediate subtraction, source-register CALLX | legacy, non-monotonic |
| v3 | strict program headers, no dynamic relocations | `EM_BPF` | static syscalls/calls, JMP32, destination-register CALLX, bytecode at `0x100000000`, rodata at zero | current deployed toolchain format |
| v4 | strict program headers, no dynamic relocations | `EM_BPF` | v3 ISA plus the aligned memory-mapping contract | current upstream `sbpf`; cluster availability may vary |

The default `RuntimeVersionPolicy::ChainProfile` follows the pinned Agave
runtime at the selected cluster and slot. The `SBF_RUNTIME_VERSION` rows bind
V1, V2, and V3 to their official enable-feature accounts, so a historical
profile advances its maximum ISA from V0 to V1, V2, then V3 as those gates
activate; the current maximum remains V3. An explicit `--sbf-version=v4`
request selects
`RuntimeVersionPolicy::UpstreamToolchain`, allowing expert offline analysis of
the v4 contract supported by pinned `sbpf` without pretending that Agave has
activated v4 on chain. Auto-detection remains chain-conservative; relaxed mode
changes diagnostics, not this provenance boundary.

The v2 changes intentionally do not leak into v3. Feature checks are explicit,
not `version >= N` guesses.

A version number is not itself a specification, so `SBFVersionFeatures.def`
holds the behavioural changes and the version table composes them. Each record
carries the SIMD proposal that accepted the change and the predicate
`anza-xyz/sbpf` exposes for the same question, because several proposals land
in one version and one proposal changes several unrelated things: SIMD-0173
both moves the memory instruction classes and retires `lddw`, while SIMD-0174
independently adds the PQR class in the same version. Recording the proposal on
the feature rather than on the version is what keeps a recovered version claim
traceable to the document that decided it, and it is why the two `callx` rules
are separate features: SIMD-0173 reads the source register and SIMD-0377 reads
the destination.

Strict mode is the default and rejects malformed
headers, ranges, alignments, unsupported writable legacy sections, invalid
continuations, bad registers, illegal frame-pointer writes, invalid branches,
and version-inactive opcodes with instruction slot and virtual address.

## The runtime a description is about

The ISA version comes from the file. Almost nothing else does. Which syscalls
resolve depends on the chain and the slot; which bytes an account field sits at
depends on the loader that owns the program; whether the entrypoint receives a
second argument depends on a switch the chain throws; and whether a program can
be deployed is a different question from whether it runs. A single version
switch cannot express any of that, so these are separate axes with separate
tables.

`SBFRuntimeFeatures.def` records clusters, purposes, and the gates that change
what NeverD reports, each with the runtime identifier, the feature account
whose state records activation, and the slot each cluster activated it at. A
pending account can exist without enabling its gate; a gate with no activation
row for a cluster has not been activated there. `simd-0321` is on for every
cluster; `simd-0449` and the SHA-512 syscall are on for testnet and devnet and
off for mainnet, which is exactly why a program that works on devnet fails on
mainnet.

At the pinned Agave revision, the `syscall_parameter_address_restrictions`
gate (`simd-0459`) tightens the VM-address and alignment contract for syscall
and CPI parameters; finalized RPC state records activation at slots 429,840,000
on mainnet, 407,468,256 on testnet, and 462,240,000 on devnet. The
`account_data_direct_mapping` gate changes account data from an input-buffer
copy to directly backed memory regions when the adjusted address space is in
use; it is not activated on mainnet and activates at slots 408,332,256 on
testnet and 463,968,000 on devnet. Neither gate creates a new account ABI or
changes logical ABIv0/ABIv1 field offsets: the owning loader still selects the
serialization, while NeverD records both gates as runtime topology metadata.

Feature bits are append-only. The observable snapshot now exceeds one 32-bit
word, so `RuntimeFeatureMask` is the single `uint64_t` storage and host-ABI
type. `RuntimeFeatureDisposition` keeps current `RuntimeBranch` use sites
separate from `FoldedBranch` rows whose active behaviour is unconditional in
the pin but whose pre-activation behaviour still matters for historical slots;
this prevents a historical fact from being advertised as a fake current Agave
branch. The finalized RPC audit recorded these loader, syscall, CPI, and VM
facts (`—` means no activation on that cluster):

| Feature gate | Domain / disposition | mainnet | testnet | devnet |
|--------------|----------------------|---------|---------|--------|
| `disable_deploy_of_alloc_free_syscall` | `ProgramAdmission` / `FoldedBranch` | 209,088,008 | 195,356,264 | 224,208,000 |
| `enable_bpf_loader_set_authority_checked_ix` | `LoaderManagement` / `RuntimeBranch` | 251,424,000 | 247,628,260 | 255,744,000 |
| `remove_bpf_loader_incorrect_program_id` | `LoaderManagement` / `FoldedBranch` | 237,168,000 | 224,300,256 | 247,104,000 |
| `simplify_alt_bn128_syscall_error_codes` | `SyscallSemantics` / `FoldedBranch` | 274,320,000 | 278,300,256 | 308,448,000 |
| `abort_on_invalid_curve` | `SyscallSemantics` / `RuntimeBranch` | 311,904,000 | 300,764,256 | 342,576,000 |
| `deplete_cu_meter_on_vm_failure` | `VMFaultPolicy` / `RuntimeBranch` | 327,888,000 | 319,340,257 | 364,176,000 |
| `fix_alt_bn128_multiplication_input_length` | `SyscallSemantics` / `FoldedBranch` | 361,152,000 | 346,988,256 | 397,440,000 |
| `raise_cpi_nesting_limit_to_8` | `CPIExecution` / `RuntimeBranch` | — | — | — |
| `increase_cpi_account_info_limit` | `CPIExecution` / `FoldedBranch` | 403,056,000 | 385,868,256 | 435,456,000 |
| `poseidon_enforce_padding` | `SyscallSemantics` / `FoldedBranch` | 406,080,000 | 385,868,256 | 438,048,000 |
| `fix_alt_bn128_pairing_length_check` | `SyscallSemantics` / `FoldedBranch` | 406,944,000 | 385,868,256 | 438,480,000 |
| `alt_bn128_little_endian` | `SyscallSemantics` / `RuntimeBranch` | 425,088,000 | 406,604,256 | 456,192,000 |
| `enable_alt_bn128_g2_syscalls` | `SyscallSemantics` / `RuntimeBranch` | 425,520,000 | 406,604,256 | 457,056,000 |
| `loader_v3_minimum_extend_program_size` | `LoaderManagement` / `RuntimeBranch` | 432,864,000 | 416,540,256 | 470,880,000 |

This scope deliberately does not claim the whole Agave `FeatureSnapshot`.
NeverD includes loader, verifier, VM, entry/input, syscall, and CPI
infrastructure gates only when they directly change decoding or the emitted
host contract. Transaction scheduling, fees, consensus, transaction-level
precompile verification, and `CPI target built-in` business semantics belong to
the `external runtime`; adding their bits without implementing those built-ins
would advertise a capability NeverD does not have.

`SBFLoaders.def` records ownership and serialization. Deploying and executing
stopped being the same answer years ago: `loader-v1` and `loader-v2` refuse
every management instruction they are sent and keep running the programs they
already own, which is why their serialization still has to be readable.

| Loader | Serialization | Deploys | Executes |
|--------|---------------|---------|----------|
| loader-v1 | `abi-v0` | no | yes |
| loader-v2 | `abi-v1` | no | yes |
| loader-v3 | `abi-v1` | yes | yes |
| loader-v4 | `abi-v1` | no | no (built-in removed) |

`SBFAccountLayout.def` places each account field under each serialization. The
two do not merely differ in padding — they order the fields differently, so at
offset three the unaligned form has the first byte of the account's address and
the aligned form has its executable flag, and nothing about the value announces
which one was read. A repeated account also occupies one byte in `abi-v0` and
eight in `abi-v1`, which misaligns a walk over the entries rather than a single
field.

Whether a call resolves is three questions, not one, so
`SBFSyscallLifecycle.def` holds how settled the published signature is and
`SBFSyscallRegistration.def` holds the rest: which registry a syscall appears
in, which gate governs it, and which way that gate points. Direction matters
because a gate can take something away as easily as add it — activating
`disable_fees_sysvar` is what removed the fees sysvar syscall — and reading a
removing gate as an adding one inverts the answer for every cluster at once.
`sol_alloc_free_` remains registered for execution on both sides of the
boundary. Deployment registered it before
`disable_deploy_of_alloc_free_syscall`, then rejects it at and after the
cluster-specific activation slot. The pinned Agave revision has folded the
active deployment side into its registry construction, but NeverD preserves
the gate so a historical profile gets the pre-activation answer.

On a runtime that has activated `simd-0321` the entrypoint also receives the
address of the instruction data in `r2`. NeverD models it as its own kind of
value rather than a constant, because where it lands depends on the accounts:
inventing an address would let a load through it be reported as a named account
field. Before activation the register arrives zero, and a program that reads it
reads a zero. Generated LLVM, C, and Rust entry points therefore take the input
buffer and the instruction data, because a callable that cannot be given the
second cannot reproduce a program that reads it.

The current Solana toolchain builds programs with `cargo build-sbf`. Modern
v3+ production programs are Rust-oriented; the upstream C toolchain does not
target v3. This does not limit NeverD's output backends: any accepted SBF input
can be rendered as either C or Rust.

Authoritative moving references:

- [Solana programs](https://solana.com/docs/core/programs)
- [Program execution](https://solana.com/docs/core/programs/program-execution)
- [Syscall reference](https://solana.com/docs/core/programs/syscall-reference)
- [Anza sbpf VM](https://github.com/anza-xyz/sbpf)
- [Agave changelog](https://github.com/anza-xyz/agave/blob/master/CHANGELOG.md)

## Loader trust boundary and runtime image

Strict v3/v4 loading trusts bounded executable program headers. Section and
symbol tables are optional debug enrichment: absent or malformed metadata is
reported with a typed enrichment status but cannot invalidate an otherwise
valid runtime image. This mirrors the runtime boundary and permits stripped or
sectionless programs without weakening instruction verification.

Legacy v0-v2 loading builds the upstream read-only image from `.text`,
`.rodata`, `.data.rel.ro`, and `.eh_frame`, with checked gaps and non-overlap.
`R_BPF_64_64`, `R_BPF_64_RELATIVE`, and `R_BPF_64_32` are applied exactly once
before the image becomes immutable. This includes the old non-text relative
relocation behavior required by deployed function-pointer/data fixtures.

## CLI

```bash
# Confirm the detected machine, version, layout, VM addresses, and sections.
neverd info program.so
neverd headers --json program.so

# Inspect every analysis stage. The high dump ends with the recovered Solana
# program facts: addresses, Anchor dispatch, CPI targets, account fields, lints.
neverd lift --dump-low program.so
neverd lift --dump-med program.so
neverd lift --dump-high program.so

# Name instruction handlers from the program's own IDL instead of the built-in
# dictionary. The file is read locally; NeverD never fetches it.
neverd lift --dump-high --sbf-idl=program.json program.so

# Verified LLVM IR.
neverd lift -o program.ll program.so

# Both source backends are first-class.
neverd decompile --language=c -o program.c program.so
neverd decompile --language=rust -o program.rs program.so

# Decode a fixture with an explicit VM contract, or retain malformed input for
# forensic inspection. Auto-detection and strict verification are preferred.
neverd lift --sbf-version=v2 program.so
neverd lift --sbf-relaxed --dump-low program.so

# Say which runtime the answer is about. None of this is in the program file.
neverd lift --dump-high --sbf-cluster=devnet program.so
neverd lift --dump-high --sbf-slot=410400000 program.so
neverd lift --dump-high --sbf-loader=loader-v1 program.so
neverd lift --dump-high --sbf-purpose=deployment program.so
```

`--sbf-cluster`, `--sbf-slot`, `--sbf-loader`, and `--sbf-purpose` select the
runtime profile. The defaults describe mainnet-beta as it stands, under
`loader-v3`, for a program that is already deployed. Asking about deployment
instead reports the syscalls that would keep a program off the chain even
though the chain would keep running it.

`--sbf-version=auto|v0|v1|v2|v3|v4` changes instruction semantics after the
ELF has passed its detected-layout checks. It is intended for damaged or
research fixtures; it must not be used to reinterpret an untrusted file as a
different packaging standard.

## Analysis and recovery

LowIR retains each eight-byte encoding, raw fields, LDDW continuations,
resolved calls, syscall hashes, blocks, edges, reachability, and diagnostics.
MedIR normalizes version-specific encodings into typed 32/64-bit operations,
explicit immediate/result extension, guarded arithmetic, memory widths, and
call kinds. Register dataflow tracks constants plus stack/rodata addresses.

HighIR recovers entry/internal functions, direct call edges, official syscall
names, strings, natural loops, reducible conditionals, and conservative
Solana-specific observations. Calls to `sol_invoke_signed_rust` or
`sol_invoke_signed_c` are marked as CPI. Memory based on the input register is
marked as account/input access.

CFG ownership and dataflow are per-function: typed call edges never become
same-frame CFG predecessors, a tail reached from multiple function entries is
reported as shared rather than assigned by traversal order, and all latches of
one natural loop form one multi-latch region. Dependency worklists and flattened
ownership are guarded by 10,000-function, 10,000-reverse-block, and
10,000-conditional-latch fixtures; the contract is completion and linear-space
shape, not a machine-specific elapsed-time number.

Public SBF call graphs use `callgraph-budget=fail-closed`: typed input,
provenance, node, edge, element, and `CallGraphOutputByteBudget` limits make the
JSON exact-or-empty. Exhaustion returns `{"nodes":[],"edges":[]}` and sets
`neverd_last_error()`; it never publishes a partial relation.

### Conditional CALLX caller evidence

`recoverCallXContexts` analyzes complete recognized function CFGs with
context-keyed function summaries. The loader-entry root uses the shared initial
ABI register facts, before unrelated CFG predecessors join the block. Its own
solver still joins real loop backedges. Ordinary calls to that same slot keep
their caller inputs; other recognized roots receive no loader-input assumption.
An equality edge can also refine an unknown full-width load to the compared
constant in the current memory facts. The load must be in the same block,
with an unchanged address base and no intervening store or call. Exact 64-bit
register copies can carry the loaded value to the comparison. Narrow loads
do not establish the remaining bytes. This is a path condition, not a guest
write or a non-aliasing assumption; scanning uses the existing visit budget.
Keys project away entry registers that every
path overwrites before reading, using a conservative interprocedural dependency
fixed point. Its continuation dependencies stop at matched nonreturning calls;
callee dependencies still participate. Scratch inputs are omitted only when the
callee neither reads nor writes memory. A callee consisting only of `EXIT`
does not require incoming r0 when its scalar return is unused. Backward input
dependencies and concrete summary reuse share that decision; the call and its
register transfer still execute. Live returns and callees with additional
instructions retain their input dependencies. Exact keys retain full-word scratch
facts, pointer kinds and memory-coordinate lanes. Once all four specialization
slots are occupied, a completed summary can also be reused when its conservative
read footprint proves that every changed word is unread. Loads, syscall read
windows and nested callees share the footprint's address/alias rules. Unknown
reads require matching the complete snapshot. Register and memory reads in a
structurally nonreturning subtree guard reuse only when that subtree retains
proven target evidence, including a target instantiated on its incoming edge.
A query with validated contiguous input visits the program entry first, then
the remaining roots in ascending slot order. Other queries visit all roots
in ascending order. The report records the schedule in
`specialization_root_order`. With four variants per entry, this order can
change which callers receive specialized evidence.
A returning child always keeps its input guards; reusing unknown evidence never
creates a proof for different inputs. Register guards are relaxed only at the
four-variant limit and for a stronger return or field result, preserving the
existing exploration order while space remains. Reuse applies
may-writes to the actual caller memory and restores proven output fields, never
the old unread snapshot. The footprint and temporary comparisons consume the
existing retained-state budget. Arguments and memory enter nested direct calls and
proven literal CALLX targets; converged returns supply r0 and memory effects.
The shared transfer owns register clobbers and syscall effects. A returning
syscall replaces only r0; r1-r5 retain their argument values, including values
loaded before a memory-writing syscall. Memory windows still invalidate stored
facts, so retaining a loaded register does not authorize a later reload.
Calls that may execute guest code keep the conservative r0-r5 clobber before
proven summary outputs are applied. Callee-saved registers survive a return;
automatic frames advance by the VM stride. The same call-register rule drives
ordinary block transfer, contextual values, origins, input expressions,
input dependencies and missing-fact attribution.
Parameterized fields, saved expressions and deferred copies also survive a
callee-frame write when their complete destination extent precedes that frame
under the same formal base. They use the ordinary memory-effect frame boundary;
different formal bases, unknown frames and overlapping writes still invalidate
the facts. This preserves older-frame fields without assuming that independent
parameters cannot alias.
Resolved syscalls depend on their five exposed host-ABI argument carriers;
unexposed return, callee-saved and frame registers do not create new summary
variants unless the function itself reads them. Unknown calls still depend on
all registers and memory. Dependency propagation stops at a statically proven
nonreturning direct call: unreachable continuation loads and CALLX sites do
not consume inputs or specialization demand. Dependencies and target evidence
inside the nonreturning callee still participate, including calls executed
before a mandatory loop or recursion cycle.

Contextual joins retain complete sets of up to four register/stored-word
alternatives. Numeric literals and ranges already contained in an unsigned
range are removed before checking that limit. This preserves the complete numeric set
and prevents one returned pointer from acquiring a redundant literal/range
alias split. Frame-relative and captured identities remain distinct from
numeric ranges. Transfers lift the canonical scalar operation over those sets;
for example two immutable table bases can load the same target. Arithmetic
result unions use the same captured-address bounds as CFG and typed-memory
joins. A 64-bit register addition whose complete literal result product exceeds
that limit can retain an enclosing numeric range. Every product must evaluate;
an unknown or symbolic result prevents this fallback. Constant-plus-range and
range-plus-constant use the same canonical affine transfer. Ordinary integer
CFG joins keep their existing widening policy.
When captured identities exceed the alternative limit, their proven
numeric bounds can still fit that limit and preserve disjoint memory facts;
capture names alone never establish non-aliasing. A complete overflowing set of
literal heap addresses can likewise retain its enclosing unsigned range. This
does not enumerate the intervening values as CALLX targets or widen ordinary
integer/code-address disjunctions. Unknown is absorbing and
unrepresentable overflow widens to unknown, never a truncated list. Multiple
remaining literal CALLX values are analyzed by refining the actual call-register
input for each alternative and reusing the same caller ABI and memory-effect
transfer as a singleton call. All returning register and memory outcomes are
joined, while every alternative contributes conservative effects and a separate
summary dependency. Unknown, symbolic and overflowed target sets never select a
known subset. Unsupported entries, recursion, depth and resource barriers remain
explicit; a nonreturning callee does not invent a return. Retained alternative
and joined states share the existing memory budget. Callee outputs are consumed
before requesting another specialization, so cache reclamation cannot invalidate
a pending output pointer. Ordinary block and Solana recovery retain the
singleton must-analysis policy.

The scalar transfer and raw interpreter share width-normalized wrapping ALU
evaluation, including bitwise operations, masked shifts and multiplication.
Only proven constants enter numeric folding. A proven register offset can
advance a typed address through the same affine rule as an immediate offset;
symbolic frame/input identities are never evaluated as numbers. Byte-moving
syscalls can retain complete typed words within a proven copy range even when
other source bytes are unknown. Partial words and the unknown bytes stay
unknown; copied symbolic words never become literal VM addresses.

A separate symbolic lane describes entry-register-relative return expressions
and may-write intervals, including pointer spills through local scratch. Its
symbolic bases are never VM addresses or literal target values. At a call,
parameter-relative intervals are substituted using the proven caller inputs.
Automatic callee/descendant frame writes invalidate their own and higher frame
coordinates while preserving earlier frames; absolute/frame aliasing remains
conservative. Intervals can include holes between writes, so these are may-write
footprints, not must-write facts. Unknown addresses, opaque calls, legacy runtime
precedence and recursion retain conservative havoc. Generic frame anchors and
return expressions are instantiated before they can escape to a caller.
Catalog return annotations do not override the configured host callback outcome;
possible syscall continuations remain in the CFG.

Replacement searches examine only the entry's live variants in creation order,
including after reclamation. Their index is charged to the retained-state
budget; historical stable IDs do not enlarge the four-variant limit.

Full-width stores also produce entry-relative must-value postconditions. Joins
intersect cell presence and union complete stored-value alternatives under the
same four-value limit. Nested calls compose the formal origins, then substitute
every complete actual argument alternative before the canonical store transfer
applies them. Missing stores, unknown substitutions and more than four distinct
results drop the affected fact. Finite literal loads from these postconditions
can feed later full-width stores; private formal and frame coordinates cannot
become literal VM integers. Dynamic alternative storage is included in the
existing retained-state estimate. Distinct formal pointers may alias: partial
writes, unknown writes and stores through another formal pointer invalidate the
affected postconditions.
This lets a generalized setter return a newly stored function pointer without
reusing another caller's specialized scratch snapshot. Summary JSON reports
`output_parameterized_words` and per-edge `applied_stored_values` separately
from the conservative may-write intervals.

A full-width stored value can also retain an entry-input expression when its
source was loaded from memory and has no complete affine origin. Generic
callers compose those expressions before adding the callee's writes. Actual
callers evaluate them against their pre-call memory snapshot through the same
guarded evaluator used for target expressions, then apply the result through
the canonical typed store. Expressions captured before a source overwrite
retain their earlier value; a write before the load remains part of its guard.
Complete copies preserve captured field expressions, and full-width reloads
can recover them after a spill. Alias invalidation, partial writes, missing
stores and incompatible expressions at joins still discard the affected fact.
Callee-relative expression IDs cannot escape without explicit substitution,
and frame-tagged values cannot become literal code addresses. Schema 8 adds
`output_field_value_expressions` per summary and
`instantiated_stored_value_input_expressions` for applied field expressions.
The existing work, retained-state and output budgets remain in force.

Schema 10 also evaluates a live generic return expression against the actual
caller's pre-call parameters and scratch, before invalidating callee writes.
This uses the same guarded expression evaluator as target and output-field
instantiation; a target-only overlay does not supply the return fact. Every
union member must evaluate completely, including captured-load timing and
alias invalidation. Summary edges expose `instantiated_return_input_expression`,
and `instantiated_return_input_expressions` counts successful computations
(including solver contexts later reclaimed), separately from target coverage.

The symbolic origin lane uses the same complete finite domain as concrete
registers. A register selecting several entry parameters can feed a common
store or return after the join; nested summaries substitute every origin and
actual argument alternative. Unknown origins and more than four distinct
results absorb the fact. Canonical register and store transfers preserve
pointer tags in both lanes. Memory write addresses still require a singleton
origin, so a finite pointer list does not imply non-aliasing. Schema 5 adds
`return_input_alternatives` for complete non-singleton affine parameter or
constant origins; the singleton `return_input_expression` remains available.
Retained origin alternatives and published return metadata use the existing
memory and output-element budgets. A complete affine origin set can also form
an `entry_input_alternatives` expression whose leaves are entry registers or
constants, either at CALLX or before an entry-snapshot load. Common full-width
loads can therefore follow a selected input pointer when every path still
preserves entry memory. The actual caller binds every leaf and the
proof records their complete union. Unknown bindings and more than four values
supply no proof. An unbound affine leaf can be rejected before evaluating a
transfer. Target-expression evidence retains the generic callee's conservative
return and memory effects.

Schema 10 additionally accepts complete loaded-expression members at CFG,
return and full-width output-field joins. Each member retains its preceding
write guard, and unary transfers can consume a nested union. The same
four-alternative limit applies throughout; an unknown member still absorbs
the complete expression.

Blocks join every remaining CFG predecessor, including the initial loop entry.
A conditional successor is excluded only when every value alternative agrees
on the outcome using the VM's normalized comparison semantics. Unknown or mixed
outcomes retain both paths; abstract frame coordinates never stand in for
scalar VM operands. The raw interpreter shares the comparison evaluator.
Excluding a proven impossible path can remove an older target-site count;
these conditional proof counts are not execution coverage or a promise of
monotonic growth. Other caller inputs remain open.
Only final replay of converged entries publishes evidence and dependencies.
Solver-only summaries not referenced by a final edge or root may be reclaimed
when a caller loop widens their inputs. Unrelated inputs within one root use the
existing specialization limit instead of evicting and recomputing each other.
When a later root supplies a different image-backed argument and all four
retained variants repeat one image argument, an old published dependency may
make room. Forwarding wrappers with no CALLX sites of their own can also explore
an image binding absent from every variant, once per entry register. The generic
node remembers explored registers across evictions; ordinary scalar changes do
not select this extra work. An old published dependency may be generalized only
if its caller-visible return and memory transfer agree
exactly with the completed generic summary. This currently requires unknown
memory effects, no returned scratch/postcondition cells, the same scalar return
alternatives and the same constant, unsigned-range or unknown return origin.
Equal numeric ranges carry no affine pointer identity, so they do not prevent
reclaiming an otherwise equivalent result. Any target facts
in the dependency graph must also remain under the same caller entry and call
instruction, through an independently published sibling or through the original
edge's independently retained caller. Keeping only its callee is insufficient.
Complete finite target sets remain distinct from separate singleton proofs.
Instantiated
expression proofs must retain the same expression, input values and loaded
values; matching target addresses from different fields do not cover each
other's conditions. The comparison borrows existing bounded witnesses and
charges its target index to the retained-state budget. A node's own proven
targets must also be established by the generic replacement. If the generic
summary cannot preserve either the return alternatives or those targets,
a completed independently published sibling may instead receive the old
incoming edges when the complete return values and origins, own site results,
expressions and missing-fact diagnostics agree exactly. The old opaque memory
transfer is preserved even if the sibling retains additional memory facts. Equal finite return sets remain eligible even when the generic return
is unknown; different finite sets cannot be merged just because neither has a
singleton return value. Descendant proof coverage is still required. This
coalesces results already computed for those callers; it does
not broaden the sibling's input cache key or authorize reuse for new inputs.
Completed caller edges whose original result had opaque memory can share an
independently published sibling's proof graph when the scalar return, its input
expression and origins, and all target witnesses agree. The sibling may retain
additional memory facts, but they never apply retroactively to the completed
call. Such an edge records `completed_opaque_memory_transfer`; its caller keeps
the original memory invalidation. This coalescence does not change the sibling's
input key or authorize reuse for new inputs. Existing equal-transfer replacements
are considered first; opaque projection is attempted only if none can release
an entry, preserving the established admission order for those replacements.
A standalone root with the generic unknown entry facts can also demand its
ordinary exploration by coalescing such equal published results. Its locally
known nested call inputs are not analyzed in generic mode. This preserves the
same four-variant limit and all completed-result and proof-graph checks; it does
not retry unrelated caller inputs or grant another root traversal.
Those edges record `coalesced_proven_equivalent_summary_results`. A first
captured input binding absent from all retained variants can demand one such
exploration per entry register, without supplying target or nonalias facts.
A forwarding wrapper can also explore one different frame descriptor per entry
register when all retained known bindings repeat the same descriptor. The
completed-result and descendant-proof preservation checks still apply; frame
membership alone provides no alias fact.
Schema 14 also coalesces completed returned-object results to admit a new
scalar selector when variants repeat an old binding. Both results must have
unknown write effects, one owned return capture from the same capturing
call and source capture, and identical bounds. Only one non-frame-pointer
frame argument may differ. Every returned typed cell and every applied concrete
postcondition must agree after translating that frame displacement and renaming
the return capture; field widths and all other identities remain exact. Copies,
deferred expressions, unequal fields and different capture sources prevent
this replacement. The existing site, descendant-proof and publication checks
still apply. This is an equality check of completed abstract transfers, not an
allocation-freshness assumption or permission to reuse a new input.
An edge's `completed_result_binding` records the replacement summary's capture,
the original summary's capture and the frame displacement back to the original
result. Repeated replacements compose that displacement while retaining the
original capture. Completed callers keep their already-applied fields and
capture identities. Comparison workspace and the added report metadata are
charged to the existing retained-state budget.
A forwarding wrapper can admit further unrepresented image bindings by
coalescing these equal, more precise sibling results. Results already equal to
the generic summary retain the original once-per-register exploration rule.
Complete target alternatives, roots and active caller graphs are not discarded. Image membership selects work; it does not prove a target or alias
relationship. Old incoming edges distinguish specialization-limit generalization
from equivalent-result coalescing; `generalized_redundant_published_summaries`
counts these replacements. The
four-variant and resource budgets remain unchanged. Other pinned proofs stay
live. When a later root needs a specialization,
unused earlier parents and their unreferenced children can be reclaimed
together. Other published dependencies and the current root stay live; reusable
completed inputs remain cached while no specialization needs their space.
When a completed root has exactly the generic entry's register and scratch
facts, a literal scalar return can refine that generic summary's unknown
return. Its conservative memory effects and target evidence remain unchanged;
results from bound caller arguments do not establish this all-input fact.
A completed generic literal without a return-input expression also refines an
unknown specialized return when nested calls lose precision at their own
variant limit. Expression-backed results retain their existing instantiation
and specialization demand; flattening them can displace later caller proofs.
This reuses an all-input proof without changing the specialized memory result.
A completed older root whose inputs match the generic entry can also release
its specialization when the generic result preserves its opaque return and
every target proof remains independently published or survives in a transferred
outgoing graph. A forwarding root with no own CALLX sites or instantiated
input-expression proofs on its outgoing edges can transfer those edges to the
generic root. The generic root keeps its existing edges and conservative memory
result; descendant witnesses retain their owners and incoming references.
Return differences and finite target-set proofs still prevent this replacement.
Independent publication excludes the retiring root from both traversal seeds
and incoming edges; its
own descendants cannot serve as witnesses that they survive its removal.
When same-entry siblings do not cover the evidence, a bounded traversal of
other completed published roots can establish that the exact retained
witnesses remain reachable. This requires the same evidence objects and proof
keys, rather than equal target addresses from different input constraints.
Only required witnesses are retained in the existing charged target index.
Function-call-free generic
summaries with identical projected inputs are reused without losing input facts.
A completed specialized summary can also serve another caller when every input
carrier read before definition agrees under its proven call targets. This uses
each completed specialized callee's conditional dependencies, or its existing
global mask when the edge uses a generic summary. Dependencies propagate through
direct and finite indirect call layers; the CALLX carrier and branch operands
remain reads. The entry frame anchor also stays in the
reuse condition: symbolic return/store expressions can use an argument's
relation to that frame even when the machine body never reads r10.
Unknown, unsupported, recursive, depth,
resource and legacy-runtime edges keep conservative dependencies. Definite
definitions meet at CFG joins, and a definition-only change requeues the block
even when its register values and origins stay equal. Final replay records the
conditional reuse mask after those definitions converge.

Schema 15 introduced a bounded tag/payload relation for a shared store-tag/exit
tail. Schema 16 extends it to bounded numeric tags and call-free cleanup blocks.
A call-free cleanup block
can also preserve tags already stored by its predecessors: the converged
pointwise return selects a numeric field, and every reachable predecessor is
replayed through the complete cleanup before its conditional fields are kept.
All returns must use the same tail. Every case must supply literal tags or
nonwrapping unsigned bounds; equal tag sets meet their fields, and overlapping
sets retain every possible payload. Narrow stores preserve unsigned bounds
only when the complete range fits their width. Unknown tags, pointer fragments,
wrapping/truncated ranges and cleanup calls retain conservative joins.
The existing four-alternative bound applies to tag values and cases. A caller
substitutes output fields and capture identities against its own entry before
loading the returned tag.
Its branch can then restore only fields common to all selected cases.
A branch can also select cases by testing a full-width load from another
returned field. Each case supplies its own value for the loaded word. A case
with an unknown value stays possible. The load and comparison must use the
same memory contents. An intervening store or call ends this load proof.
A comparison excludes a bounded tag case only when its equality or unsigned
ordered outcome is the same for every numeric alternative. The comparison
uses the instruction width: 32-bit comparisons first truncate the bounds, and
a range crossing a low-word boundary admits every 32-bit value. Overlapping
ranges that admit both outcomes remain possible. Signed comparisons, bit tests
and nonnumeric coordinates retain the existing conservative behavior unless
all operands are literal values. The same known-successor rule serves ordinary
context flow and memory-path replay; no extra specialization is created. The
existing `skipped_constant_branch_successors` counter includes these constant
outcomes over numeric ranges.
On a 64-bit equality comparison's unequal edge, a known unsigned interval can
exclude an interior value by retaining both remaining intervals. These bounds
flow into returned tags, so a path that rejected a tag cannot contribute its
payload when the caller selects that tag. The existing four-alternative limit
still applies: if another split exceeds it, the incoming bounds are retained
without that refinement. Unknown ordinary scalars and 32-bit comparisons gain
no full-width exclusion from this rule.
A repeated comparison can also select a Boolean register assigned on its earlier
edges. The local state retains one comparison over unchanged register contents,
including its opcode, width and normalized operand. At a join it keeps only
Boolean correlations established on every incoming path; repeating that
comparison then restores the matching zero or one. Full-width register copies
preserve these carriers. Writes to either compared operand, carrier redefinition,
projection of an operand, calls and loop backedges discard the affected facts.
A different comparison replaces the relation. The relation stays within one
invocation and uses fixed state storage charged to the existing memory budget;
it adds no path specializations or input-validity assumptions.
An edge that excludes zero also records a local nonzero register fact. Exact
64-bit copies preserve it. A 64-bit multiplication by a positive literal keeps
it only when the current comparison excludes every operand that could overflow.
That check reuses the known-successor evaluator with a temporary interval;
ordinary unknown scalars acquire no persistent numeric range. Compared-operand
aliases require exact copies, and joins retain only facts present on every path.
Liveness projection retains a literal comparison operand while the tested
register remains live, because the local proof still reads that literal.
Register definitions, projection, invocation boundaries and loop backedges
discard the affected register facts. A returning call preserves nonzero facts
only for registers preserved by the canonical SBF call ABI. Full-width stores
can save a nonzero fact in a private typed-cell lane; complete reloads restore
it without inventing the stored numeric value. Joins meet these facts, and the
canonical store and callee memory effects invalidate overlapping or possibly
aliasing cells. Unknown memory effects and writing syscalls discard them.
Matched memory-path replay carries the caller's current cells through those
same store transfers before replacing its state with the completed return.
Unchanged cells can retain the fact across a loop even when register facts are
widened. Narrow stores or loads do not transfer a full-word nonzero fact.
Truncating copies, truncated guards and potentially wrapping products cannot
establish the full-width product proof.
If the same block stores the compared register as a full 64-bit word immediately
before the comparison, the selected edge also narrows that stored value. The
typed scratch value, its formal origin and the returned memory postcondition
share this fact, so a later reload or caller does not lose an established range
check. An alternate entry at the comparison, an intervening instruction, a
changed base, or a truncated store does not supply this witness. This adds no
alias or heap-initialization assumption and uses the existing value limit.
Exact 64-bit register copies retain the tag relation; redefinition, potentially
aliasing tag writes, calls, memory copies and loop backedges discard it. Payload
writes invalidate affected conditional fields through the existing typed-memory
owner. Unknown tag cases and other return shapes retain the ordinary
conservative join. Conditional state and comparison workspace consume the
existing retained-state budget. `output_tagged_cases` and
`instantiated_tagged_output_cases` report these partitions and their call
bindings; they do not establish whole-program closure or allocation freshness.
Full-width payloads may also carry deferred input-load expressions through a
generic wrapper. Tagged and ordinary output fields share the same caller-input
substitution and pre-call memory guards. A payload read before its source is
overwritten retains that earlier value; an unknown write before the read still
blocks the proof. Callee expression IDs never escape without rebinding to the
caller's entry.
Selecting tag cases also refines payloads loaded before the comparison, including
their exact 64-bit register copies and rebound input-load expressions. The shared
unchanged-load proof is limited
to the same basic block and stops at stores or calls. Redefined carriers,
changed load bases and narrow loads cannot acquire a full-word fact from later
memory. A refined value rebuilds its origin instead of retaining payload
alternatives from the unselected cases.
When a guarded block loads a literal stack word and forwards it to the tag
tested by its caller, its origin can retain that word at the scalar-table
limit. The proof follows register copies and forward jumps to the store.
Consecutive literals form an exact interval. Sparse alternatives keep their
individual values. An overlapping write invalidates the origin.
The matched legacy short-copy helper processes words and trailing bytes in
ascending address order. For an exact length and modeled addresses, the solver
folds the loop counters and sends each ordered load and store through normal
memory transfer. The final iteration supplies the exit registers.
Each tag case also retains its capture definition history, even when writes
have made an object's fields unknown. Selecting a tag can remove a newly
imported name from caller history only when no selected case introduced it.
Names already present before the call remain defined. Equal-tag predecessors
union this history. A caller join that disagrees on which names were newly
imported discards definition refinement and keeps the existing field partition.
Private callee objects
are not named merely to export their history. These histories and their binding
workspace consume the existing retained-state budget.
Tagged-return summaries are excluded from opaque-result and returned-object
result coalescing; those equality checks do not compare conditional fields.

Scratch inputs must agree whenever that context reads input memory or may
change caller memory. A context with no memory dependency and preserved memory
keeps the current caller's scratch at the return boundary. Its cached snapshot
does not replace the caller's memory. Conditional reuse applies to caller edges
between specialized summaries; standalone roots keep their entry assumptions,
and generic mode retains its distinct nested-call policy. The original cache
keys and static dependency masks remain intact. Schema 5 additionally records
`conditional_reuse_input_register_mask`,
`conditional_reuse_reads_input_memory` and
`equivalent_specialized_summary_reuses`. Reused edges state
`reused_proven_equivalent_specialized_inputs` without marking their inputs as
generalized unknown. Cached input fields outside the conditional mask are not
additional requirements on such an edge. The four-summary and resource budgets
remain unchanged.
The conditional register mask reports the guards on retained return/target
evidence. Before capacity, the solver can still explore stricter register keys
to seek additional proofs in a previously unproven nonreturning subtree.

Branch bounds also constrain live copies with the same singleton entry-relative
origin or immutable capture. Identical numeric ranges alone do not establish
this relation. An adjacent full-width left/right shift pair can preserve the
origin when the input bounds prove that the left shift discards no bits. The
transfer witness stays within one basic block and is discarded across any
intervening instruction. Truncated high bits, independent origins and alternate
entries do not acquire equality. Solver and evidence replay share this rule;
it adds no retained context state or additional specialization slots.

At the four-variant limit, a completed specialized summary can also cover a
narrower, nonwrapping numeric interval. Only an unknown or containing numeric
input permits this reuse; pointer identities and other input facts still agree,
and the memory-read checks still apply. An incoming memory snapshot that
preserves every known cached cell and only adds facts is also covered, including
when the read footprint is unknown. A changed or missing old cell cannot use
this extension rule. Returned memory is reconstructed from the actual caller,
may-write effects and must-write postconditions, preserving new facts only
where the callee cannot overwrite them. The cached summary must improve the
generic return or output fields, or retain a proven CALLX target in its body or
callees. Target evidence can therefore survive reuse even when the return and
memory effects remain unknown; changed target-bearing cells must still pass the
same input-read guards. Its wider result remains conservative for the new
caller. These edges use `reused_covering_specialized_inputs` and the separate
`covering_specialized_summary_reuses` counter; they are not equal-input reuses.

Generic summaries can retain a CALLX carrier as an expression of entry
parameters and full-width loads from entry memory. Copies, supported normalized
affine operations and canonical return-input expressions compose those values
across basic blocks. Unary expressions share identity when their input,
version-qualified opcode, normalized operand and memory guard agree, including loads of the
same full-width entry-memory field in different blocks or physical registers.
Joins therefore retain equivalent field chains from different branches.
Reported instruction slots are representative transfers, not an execution
trace or proof that a particular branch ran. Loaded expressions meet by that
canonical identity at joins;
complete affine parameter origins can rebuild an input union before a common
load or at CALLX. Other differing or unsupported expressions become unknown.
A deferred load after a representable write retains an entry-relative may-write
footprint. Instantiation substitutes the caller's actual arguments and frame,
then uses the canonical memory-effect invalidation before reading its scratch
facts. Overlap, an unbound write address and cross-coordinate uncertainty still
remove the affected facts. After an unbounded write, a deferred load requires
a binding to immutable, data-visible image bytes. Heap and account types alone
provide no disjointness proof. A value captured before a write remains available
in a carrier that survives the canonical ABI.

Full-width spills also retain that captured expression at a proven scratch
cell, using the shared typed-cell store and invalidation rules. A matching
full-width reload can restore it across basic blocks. Partial overwrites,
unknown destinations, differing expressions at joins and uncertain memory
effects discard it. These private expression IDs never enter the VM value or
descriptor-byte lanes. A memory-preserving syscall still clobbers expression
carrier r0 through the canonical syscall ABI; preserving memory cannot preserve
its old register result. Function summaries invalidate caller spills through
their existing write effects. Callee-created spill IDs are not copied into a
caller's differently bound expression state.

Generic summaries also record `return_value_expression` for a return carrier
derived from entry parameters and memory, including helpers that contain no
CALLX. A generic caller can substitute that return template into its own
expression. Loaded returns carry both the caller's preceding writes and the
callee's rebased preceding writes. Values already loaded by a callee survive a
later write when the ABI preserves their carrier. Frame-input substitution uses
the canonical call-frame stride. A complete substituted affine return origin is
reused directly; only an otherwise unknown return needs expression-chain
composition. This avoids charging repeated solver replays for a fact already
supplied by the canonical origin transfer. The existing input-dependency fixed
point also identifies return carriers that are overwritten before use, across
CFG successors and direct calls. Those calls keep their value/memory transfer
without composing an unused return template. A following callee's use of r0
still makes that carrier live. Block-entry joins project register values,
origins and expression carriers through the same input mask, retaining the
frame anchor. They retain scratch and stored postconditions; only a deferred
read's preceding-write bookkeeping can be dropped when no future input-memory
read is possible. Unknown loaded members and unsupported affine
substitutions remain unknown. This composition supplies target templates; it
does not specialize a generic callee's return or memory result with a target
overlay.

When an actual caller uses a completed generic summary, its pre-call parameters
and scratch can instantiate such a target expression after the frame push.
This preserves the generic return/memory transfer and four-summary limit.
Schema 5 reports `target_input_expressions`, normalized instruction slots and
each `input_expression_proof` step's input/output alternatives. The evidence
scope is `instantiated_generic_summary_inputs`; `generalized_unknown_inputs`
still describes the function-summary mode, while the target proof names its
actual input conditions. Unknown or overflowing alternatives stay unknown;
legacy dispatch keeps its existing argument and evidence invalidation.
Expression nodes, proof steps, retained values and evaluations use the existing
output, retained-state and instruction-work budgets. The instantiation counter
counts computations, including solver contexts that may later be reclaimed.
These target proofs do not create candidate-callee summary edges, establish
that every candidate was summarized, or close unknown runtime callers.

Generic callers can also supply their locally proven parameters and full-width
scratch fields. Before publishing such a target, a caller-seeded replay selects
only known CFG successors up to the first call. Unknown branch outcomes,
repeated blocks and an earlier call prevent publication for a later site;
locally known arguments cannot authorize a callee branch they make impossible.
The replay uses the canonical value and branch transfers and charges its
instructions and temporary state to the existing query budgets. It neither
allocates another specialization nor changes the generic return/memory result.

The `caller_seeded_first_call_path` scope, introduced in schema 16, records
the selected first call's address when a generic callee has lost its target
expression. The replay uses locally established registers and typed scratch
cells from a generic caller or from a concrete caller at the four-variant limit.
Replay stops at an unknown branch, a repeated block or an earlier call.
A possibly aliasing write invalidates the affected spill. The resulting
address is conditional on reaching the indicated caller and its selected
path. Instructions and temporary values consume the existing query budgets.

`CallXContextOptions::AssumeValidContiguousInput` is an explicit, optional
precondition. It requires each concrete loader-entry buffer to pass
`validateSerializedInput` under the program's resolved account ABI before the
conditional results are used. The corpus worker exposes this as
`--assume-valid-contiguous-input` for `--kind=callx-contexts` only. These queries
emit `input_precondition` (introduced in schema 17), including
`concrete_input_validated_by_query=false`; a static query has no concrete input
to validate. Default queries use arbitrary-input semantics.
The analyzer imports the checked account-count interval at the loader's
virtual predecessor. Ordinary calls to that same slot do not reseed it. A
nonzero guard on a load of that count establishes that the first ABIv1 account
exists; while the validated bytes remain intact, its marker is 255 and its
`data_len` is at most the protocol account-data limit. The analyzer tracks the
count word's first eight bytes separately, so a disjoint input write does not
erase count-register or stack-spill provenance. A possible write to that word
erases both. An unsigned guard against that count can bound its other scalar
operand on the selected edge. Count provenance and the first-account fact are
local to the current function and are not inherited by generic or cached
callee summaries. After a checked nonzero count, the analyzer can also retain
a path-local `i < count` relation across a loop backedge, direct register
copies, complete internal calls, and full-width stack spills. A selected
unsigned `i > j` edge also establishes `j < i < count`. A write that may
change the count word clears these relations. They exclude a count-equality
edge only while the operands still carry their proven identities. A 64-bit
immediate product of a checked current or earlier index retains its finite,
nonwrapping bound when the ordinary scalar join loses the exact index. These
facts alone do not establish initialized dynamically indexed record fields.
The analysis carries a must-fact that input bytes still equal their
validated entry values. Direct stores and runtime write windows clear it when
they may overlap the input region. Complete callee summaries retain it only
when they prove no net input change; CPI account writes have no ordinary write
window and clear it. The all-bytes fact is lost when the account parser writes
an original-length field in that region. A separate mutable layout fact tracks
the checked ABIv1 header cursor with `i < count`: original entries advance by
the validated `data_len` and alignment, while duplicates advance by eight
bytes. A four-byte write to the current header's original-length field can
preserve that layout fact because it cannot change the marker, `data_len`, or
any future header. Other possible input writes and unbounded call effects
clear it. This relation can bound a later original entry's `data_len`; it
does not establish allocation freshness or initialized record-array fields.
Input memory remains mutable.
Every result in a contract query remains conditional on both the input contract
and its recorded caller facts, with dynamic fallback required. Adjusted virtual
mappings, direct account-data mappings and the account-pointer trailer are
currently rejected for this contract.

`--assume-zero-heap-word` sets an independent loader-entry condition.
Before applying this evidence, use `validateZeroHeapWord` on the concrete
mapping at `kHeapStart`. It checks that the first eight bytes are present and
zero. The abstract interpreter seeds that word once. Guest writes, calls and
control-flow joins use the usual mutable-memory rules. Allocator bounds and
the contents of returned objects still require proof from guest instructions.
Heap-conditioned reports record `heap_precondition` (introduced in schema 18)
alongside
any requested `input_precondition`.
`--assume-never-returning-syscalls` is a separate host-runtime condition.
Under it, a registered syscall catalogued with return kind `Never` has no
returning continuation. The default analysis still allows a host callback to
return, even for `abort`. Apply this condition only after confirming that the
selected runtime actually terminates those calls. The query does not validate
the host callback. Reports using this condition include
`runtime_precondition` (introduced in schema 19) alongside any input and heap preconditions.
Known absolute or nonwrapping bounded heap writes preserve entry-relative
fields whose full extent is inside the current fixed stack frame. Captured
addresses use their proven range; a wrapped or unbounded range retains
conservative aliasing. This applies to direct stores, returned fields, and
callee may-write effects; formal pointer fields, out-of-frame offsets, and
manual stack frames still use conservative aliasing. The separate entry heap
condition does not by itself establish an upper bound on allocator returns.
The bounded allocator replay derives that bound only from its actual input
word, request, arithmetic and guards, under the existing query budgets.
For automatic stack frames, a callee's own and child-frame write summary is
limited by the configured call depth and frame stride. Applying that summary
invalidates only the bounded frame envelope, so a proven heap cursor survives
stack-only calls. A displacement beyond that envelope remains an ordinary
write effect and can invalidate the heap. Manual frames retain conservative
aliasing. Constant-address callee write summaries retain a bounded interval
in each VM region. A write spanning regions or outside the VM regions
collapses those intervals conservatively. This keeps a low-address write and
a heap write from inventing a stack write between them.
In the checked-heap mode, a join can retain a zero cursor and a nonwrapping
heap-address interval when every incoming heap word has one of those proven
values. An unknown word or a value outside the heap discards that fact. The
interval does not establish allocation freshness or initialized array fields.

For a nonempty array the analyzer requires the allocation size to be a
full-width product of the validated account count and 48. The parser proves
the header cursor and commits each record's two box pointers and input
pointer. A returning parser exports the paired array base and count only
after all records have been initialized.
The parser separately certifies each record's three Boolean bytes at offsets
40 through 42. An original record must store values proved to be `0` or `1`
from the validated header or from guest normalization. A duplicate may copy
the bytes only from an earlier committed record with the same proofs. Every
record must pass before the completed array carries a field bit; control-flow
joins keep only bits proved on every path. A possible write to the completed
array clears this certificate. A checked iterator or initialized-record
pointer can then bound a load of one of these bytes to `0..1`, even if its
scalar memory cell was evicted.
For that completed nonempty array, the live heap cursor is between the first
eight heap bytes and the array base. The proof survives a matched bump
allocator call because its successful return moves the cursor downward and
its failure leaves the cursor untouched. A possible write to the heap cursor
word clears the relation. A guard that selects a nonempty original count or
a coherent iterator remaining count can recover the corresponding numeric
heap-cursor bounds. An empty array alone does not constrain that cursor.

The 40-byte box reached through the record's second pointer has three
independent field proofs. A full-word store can establish a zero borrow
count at offset 16, a validated account-data pointer at 24, or a bounded
data length at 32. Duplicate records share the previously checked box.
A write drops each field it overlaps. For example, updating the borrow
count keeps the pointer and length available to a caller that loads them.
The data pointer and length carry separate bounds.
A load from several possible saved box-pointer cells recovers the box range
only when every cell still carries the same checked marker. A missing or
different marker leaves that load unproven.
A pointer advanced 16 bytes from a checked 32-byte first box retains only the
remaining 16-byte write footprint. Stores outside that footprint lose the
box disjointness proof.
An initialized-record pointer copied into a checked allocation carries a
marker for its exact word. When a later matched downward heap allocation is
made, that marked word can remain protected even if a call join forgot the
older allocation's full size: the record marker proves only the word's
position in an earlier checked allocation. A write is kept disjoint from it
only after the write is proved inside the new allocation. A separate stored
pointer witness identifies the record head across copies; loading through it
requires the same live head marker, so a surviving pointer alone cannot
recreate an overwritten record.
When a caller loads a result pointer before testing its tag, selecting the
tag can refine that register to the captured object. The original stack
load must still describe the same word. Every selected object's record
field must retain its initialization marker. Spilling the pointer to another
stack word carries its field witness and later loads recheck the field.

A copied pair of adjacent stack words can then describe an iterator. For
some index `i` between zero and the original count `n`, its cursor equals
`base + 48*i` and its remaining count equals `n-i`. Testing the remaining
count for nonzero proves that the old cursor points to an initialized record.
The full-word stores of the advanced cursor and decremented count may occur
in either order. Both must finish in the same descriptor before the analysis
can certify another step. A partial overwrite or an incompatible store
phase at a control-flow join discards the iterator. A saved old cursor can
still name the popped record after both stores. If a guard proves the new
remaining count is nonzero, the saved old cursor also has an initialized
successor at offset 48. That independent register role survives later
overwrites of the iterator descriptor and is cleared by register writes and
incompatible control-flow joins.

The array fact survives a call only when the returning state or the complete
write footprint preserves the records and their source words. A bounded
transfer replay can establish that footprint across several possible
destination offsets even when the source bytes are unknown. Unresolved
write effects clear the fact. Register roles follow the caller's ABI on
return.

To compare entry conditions, run `scripts/run_sbf_corpus.py` with
`--kinds callx-contexts` using the same worker, manifest and budgets and a
separate output directory for each run. Add either or both entry flags to a
conditional run. Each report records its conditions and counts sites with
target evidence in successful queries. A site with both singleton and finite
set evidence contributes once to `with_target`. Timeouts and older workers
without site counts reduce `measured_queries`. Use
`scripts/summarize_sbf_corpus.py --callx-contracts --before DEFAULT/report.json
--after CONDITIONAL/report.json --output comparison.md` to see the totals
and compare both modes on the samples measured in common. For a historical
run with a smaller scratch-flow budget, pass `--scratch-flow-bytes` to both
corpus runs. The runner records this limit in the report identity, and the
worker applies it to every scratch-flow pass in the request.

The comparison shows three denominators: sites measured in each run, sites
measured in both runs, and the entire inventory. The last column uses the
same numerator as the first and is available only when MedIR or a successful
context query established a site count for every sample in at least one
run. A timeout leaves the missing sites in the inventory without marking
them unreachable or borrowing target evidence from the other run.
`callx_sites_proven_unreachable_from_program_entry` counts unresolved indirect
sites outside the loader-entry closure when every reachable guest transfer has
a known destination or exits. A reachable unresolved edge leaves this count
at zero. These sites remain in the site denominator. Independent function
roots can carry separate caller evidence.

The optional corpus request `--kinds callx-entry-closure` checks the original
unresolved CALLX inventory from the ELF loader entry. Use
`--assume-never-returning-syscalls` when the selected host honors that
contract. The check accepts arbitrary serialized input and initial heap
contents in both modes. Run both queries together with
`--kinds callx-contexts callx-entry-closure` to include a separate entry
table in the contract comparison. It counts successful closed and open
queries separately. Only closed queries contribute exclusions. Do not add
these to the overlapping MedIR count. Failed requests from either query
remain in the companion `.failures.csv`.

Each reached call enters its callee, and each return
resumes only callers of that invocation. The scalar analysis joins all inputs
assigned to the same invocation, including overflow at the four-variant limit.
A callee can return exact scalar stores to older VM stack frames. At a widened
indirect call, a backward register query can also establish a finite bound
when every reaching definition supplies a literal. All candidate callees
participate in return propagation.

Between block visits the entry query stores known registers separately from
unknown ones and retains each scalar scratch cell's absolute address, width
and value. It keeps the byte view separately. Transfers and joins use the
ordinary machine state, so an overlapping byte store still invalidates a
word target. These snapshots use the same 64 MiB retained-state budget; the
instruction and invocation limits are unchanged.

A successful closed result partitions the inventory into `unreachable_slots`
and `target_upper_bounds`. Each bound applies whenever that instruction
executes. Concrete transactions can select a subset. A successful open result
lists `open_transfers`. In either result, `invocation_literal_bounds` records
the function entry required for a bound established by reaching definitions.
Failure to complete within the instruction, retained state or process budget
preserves the failed request. The context query
continues to report caller-specific bindings and its original denominator.

The optional request `--kinds callx-relocated-closure` is a third
reachability query. It takes no runtime contract but depends on two premises
about compiled Rust. First, every CALLX target is a code address that the
loaded image holds verbatim, as an LDDW immediate or as eight bytes at any
offset outside the text. Second, a vtable is a separate object, and code
reaches its entries only through an address inside it. A vtable is a run of
words that an LDDW immediate or a data word points at by its first word: drop
glue or zero, a size, a power-of-two alignment of at most 4096, then at least
one code address. A run of that shape that nothing points at by its first word
can be part of a larger static, such as an array of structs that hold function
pointers, so its code words count as loose. Loose code words and every vtable
that a data word points into are released to all CALLX sites. A reachable LDDW
or move immediate releases the code addresses it loads, unless every path from
it reaches a call that never returns, or a never-returning syscall, before any
return, CALLX or other call. A call that never returns qualifies only if it
reaches no CALLX, CPI or unresolved call. This withholds panic payloads in
programs whose panic handler never formats them. The query does not follow
the slot after a call that never returns. It fails for SBF versions that
retire LDDW. A reachable call that is neither a direct call nor a syscall
leaves the result open; a syscall that NeverD does not catalogue is assumed
to return.

A closed result lists `unreachable_slots`, and an open result lists none.
`released_slots`, `panic_sinks`, `panic_only_materializations` and
`reachable_ranges` form a certificate. The reach contains the loader entry and
every released slot, and it is closed under the transfer rules. A checker can
verify this without repeating the search. An execution trace must stay inside
`reachable_ranges`, and every observed CALLX target must be in
`released_slots`. The contract comparison reports these exclusions in a
separate table. Do not add them to the entry query's exclusions.

All generic roots remain available, but standalone specialization is skipped
when the static CFG/direct-call graph cannot reach an unresolved CALLX; actual
callers can still demand return and memory specializations. Default analysis
visits the remaining roots in ascending entry-slot order. Under the validated
input contract, the program entry runs first and the other roots follow in
ascending order. Earlier callers can occupy all four cached variants for an
entry before later callers reach it.

With a validated input and zero initial heap word, an optional replay can
refine the memory state returned by a callee. Once these replays have used half
the query's instruction visits, further requests for this refinement use the
completed callee transfer. A replay already under way may finish within the
overall budget. The report records the start threshold, visits and deferred
attempts under `checked_prefix_replay`. Cursor state is allocated when a
validated account walk starts. A copied CFG state has its own cursor and spill
facts, charged to the query's retained-state budget.
Completed cache hits remain usable after specialization work is exhausted.
`specialization_budget_exhausted` reports exhaustion of the query-wide work,
retained-state or output budget. It does not summarize the per-entry variant
limit: an edge can record `per_entry_specialization_limit` while that global
flag remains false. Inspect each edge/context's `input_generalization` when
attributing an unknown target to budget generalization or missing input facts.
Schema 6 records input projection, bounded alternatives, return expressions,
memory footprints,
`input_memory_guards` referenced by deferred loads, summary dependencies,
barriers, cache reclamation and instruction work. Prior
independent entry-prefix proofs keep a distinct `evidence_scope`.

Schema 20 applies when a deferred load follows an unbounded memory write.
Its `input_memory_guards` entry records `may_write_unknown_memory: true`.
Evaluating that load discards the entire caller memory snapshot. A caller
that supplies an address in the relocated, data-visible program image can
still establish the loaded bytes. The guard composes through returned
expressions, and each report retains its applicable runtime preconditions.

Schema 21 records a `normal_return_word` witness for an indirect call after a normal
invocation at the recorded entry. It follows a word loaded from a returned
object through full-width stores, guest exits and caller arguments. A branch
on the object can exclude a concrete return alternative. A read from a
numeric address requires a complete word in the relocated, data-visible
image. All contributing paths must yield the same target address. An
overlapping or unknown write, an unresolved alternative, or exhausted work
leaves the original evidence in place. At a control-flow join, the query can
reuse completed results for the same invocation, program point, register and
requested value or memory word. Each site retains its own normal-return
witness and uses the remaining context-query budget.

`proven_target_set` evidence records complete sets of two to four literal
in-range raw addresses separately from `proven_target`. Existing singleton
`proven_contexts`, `callx_sites_with_proven_context` and
`conditional_target_slots` keep their meaning. The additional
`proven_target_set_contexts`, `callx_sites_with_proven_target_set_context` and
`conditional_target_sets` preserve each complete address set; a summary edge's
`callx_target_address` identifies the actual refined input. Different unaligned
addresses remain different alternatives even when they floor to one raw slot.
Set evidence proves addresses under recorded inputs, not successful execution
or closure over unknown callers. Older reports may already contain those
addresses in `target_value_alternatives` without applying their callee summaries;
reclassifying those rows alone is not newly recovered address knowledge.

Full-width stored values retain pointer provenance independently of descriptor
bytes. Frame-relative coordinates and absolute VM addresses occupy separate
lanes: a potentially aliasing write forgets facts in the other lane. Partial
writes invalidate the overlapping word, and memmove snapshots before writing.
Validated automatic frames supply a bounded translation from analysis
coordinates to absolute addresses: zero through the automatic frame stride
times `MaxCallDepth - 1`. The typed-cell owner compares the entire translated
write/cell intervals before preserving opposite-coordinate facts. Manual
frames and unconfigured models have no such bound and retain conservative
invalidation. Arbitrary frame-relative arithmetic may still reach the heap;
neither the address tag nor its numeric VM region proves separation. Joins
widen translation bounds, and summary keys retain them. An unknown write
address still invalidates all potentially aliased cells.

Schema 7 retains `frame_coordinates`: stack frame bytes, maximum call depth
and `maximum_translation_bytes` (null for manual frames). Abstract frame
coordinates never authorize an immutable-image load, including when a
translation bound is available.

Schema 9 scopes tagged frame coordinates to their owning function summary.
A known singleton entry r10 can anchor the input register values and typed
memory cells at offset zero. Literal VM bits, formal-origin register numbers
and captured heap identities do not move. The callee's returned frame values
and cells are rebound before the caller consumes them; unrepresentable input
translations stay in their original coordinates, and unrepresentable returned
frame facts are forgotten. Instantiated expression witnesses use the caller's
coordinates after its frame push. Reports name these namespaces and count
`canonicalized_frame_inputs`, including cache lookups, rather than treating
each normalization as a distinct context or recovered target.
When a register holds a finite set of actual frame addresses, origin recovery
translates every alternative against the owning entry r10. It retains the set
only if all bases agree and every displacement is representable. Read and write
footprints then include every alternative; an incompatible member cannot be
silently dropped or treated as a formal register number.

Typed stores and complete copies use the same range owner for these relative
coordinates. A representable word below the numeric stack region can still
describe a valid translated frame cell. A literal address requires the ordinary
scratch range, while a bounded frame coordinate must have a possible complete
scratch window. Wrapped words and immutable-image reads through frame tags
remain refused. Normalization retains the existing alias bounds and memory
snapshot keys; it does not project away unread caller memory. A full-width
equality or inequality comparison can exclude a literal outside every possible
translation of a bound automatic-frame address. The check uses the modular
distance from the nominal coordinate to the literal and the VM's maximum depth
translation.

An exact cached specialization can also contain a recursive call cut by its
earlier caller. When that non-self callee is no longer active, an opaque
completed specialization can be reconsidered under the existing scalar-return,
memory-transfer and target-preservation checks. Active callers and root
summaries remain protected. Successful work is remembered per entry/cut callee
and counted in `unblocked_recursion_retries`; it uses the existing four variants
and resource budgets. A cluster of equal retained literal image bindings can
likewise admit a new image binding when some other variants have unknown
inputs. This selects work only; unknown inputs supply no pointer inequality or
target proof, and replacement still preserves the old caller transfer and
target evidence.

Schema 11 computes whether a decoded block can reach a matched guest return.
A direct call needs both a returning callee and a returning continuation;
a conditional branch admits either successor. The least fixed point cannot
invent a base return after a mandatory recursion cycle. This uses the canonical
MedIR calls and intraprocedural CFG. Unknown indirect calls, unsupported raw
entries and runtime dispatch remain potentially returning, including syscalls
catalogued as terminal: a host callback can still return.

When recursion or call depth prevents summarizing a callee whose CFG cannot
return, the edge records `proven_nonreturning_call` and stops that continuation.
The ordinary callee analysis still retains caller-conditioned CALLX evidence
executed before termination. Its reads guard reuse whenever the completed
subtree or an instantiated caller edge retains a concrete target, invalid
literal target or finite target alternative. A structurally nonreturning
subtree with no such evidence cannot affect the caller's return or existing
target proofs; its unknown reads do not block reuse. This does not recover or
prove the absence of an unknown target. A nonreturning callee's memory effects
cannot invalidate a different returning sibling path. The work is included in the
unchanged query budgets and reported as `return_reachability_instruction_visits`;
its temporary dependency graph is released before context recovery. This does
not prove that a particular host call terminates or that a reachable EXIT is
feasible for every input.

Caller-visible write effects can exclude a full-width store followed in the
same basic block by an exact restoration of the saved entry word. The saved
load and address must retain their input expressions with no intervening entry
write guard. A changed address, overwritten saved carrier, other store, call,
or narrow restoration rejects the proof. Ordinary transfers still process both
writes and intervening reads; a loaded return cannot be evaluated against the
old memory merely because the final bytes are restored. A completed generic
preservation proof also covers specialized entry bindings. The bounded scan
uses the existing instruction-visit budget and creates no extra specialization.

The contextual value lane retains the zero-extension bound of an unknown
8-, 16- or 32-bit load after exact memory and origin lookups fail. Unsigned
comparisons can exclude impossible paths using that bound, including in a
called summary. A full-width unknown load stays unknown; a width bound supplies
no pointer identity or alias fact.

Unsigned branch comparisons can establish bounds on values carried affinely
to a function's return. A nullable return retains the null alternative.
Nonliteral address returns receive a report-local captured identity; its bounds
and identity travel through full-width stores, loads, object fields and complete
copies. A capture is an opaque value, not a fabricated heap address or proof
of fresh allocation. Distinct captures can alias. The canonical typed-memory
owner checks their complete numeric footprints, including modular offsets,
before preserving a frame or another object field. A partial write invalidates
the overlapping field. Captures are rebound at caller boundaries and widened
to bounds at CFG backedges. A locally defined capture with full-word fields keeps
its identity across an inner loop that cannot repeat its definition. The
existing reverse-postorder index establishes this boundary: any cycle repeating
the definition crosses an edge to its rank or earlier. Other local captures
still widen, and may-alias writes still invalidate their fields. Narrow-only
buffers keep the existing widening: their byte facts are projected out at
summary entries and must not introduce extra object-input variants there.
All memory lanes consult one index of pre-widening full-word objects. This
temporary index and the definition index use the existing retained-state budget.
An acyclic jump to a smaller instruction slot also retains its capture.
Coordinate configuration is shared
across the analysis and charged at its owner.

A forward join keeps captured identities while its complete disjunction fits
the four-alternative limit. On overflow, register and stored-value joins can
replace captures with their proven unsigned bounds and retry the same limit.
For example, null, a small sentinel and three captures sharing one heap bound
retain three numeric alternatives. This preserves disjoint-write information
without equating objects or raising the limit. A capture already covered by a
numeric alternative adds no new possibility, including on later arrivals at
that join. Strictly contained numeric ranges likewise add no alternative;
equal ranges deduplicate, while partly overlapping ranges retain both members.
Containment uses the complete modular interval, including both parts of a
wrapping candidate. Unknown or wrapping capture
bounds cannot supply that widening; frame coordinates remain typed. An
overflowing literal-only disjunction retains bounds only when every member is
inside the heap region. Growing interval disjunctions still use the existing
alternative limit; there is no additional integer-range fixed point.
The canonical 64-bit AND transfer retains the endpoint enclosure when a constant
mask clears a low-bit suffix of a nonwrapping unsigned interval. Other masks and
wrapping intervals use the sound zero-to-mask enclosure, which also bounds an
unknown input without retaining pointer identity. A known unsigned interval
survives a constant 64-bit left shift when every input avoids overflow; the
scalar semantic owner supplies the effective shift count. The same owner
evaluates unsigned division and remainder when both operands are exact
constants, including operand truncation and zero-divisor handling. The
interpreter still faults on a zero divisor; analysis supplies no value for that
case. Nonconstant division/remainder remain unknown. These numeric bounds can
delimit a table-read footprint without proving any table bytes or target.
Memory-access offsets use the shared modular address transfer, both for a
local store and when collecting, binding or applying a callee's write summary.
A heap interval shifted across address zero can still exclude a caller frame.
The resulting footprint supplies no scalar value or cell identity; ordinary
register arithmetic keeps its nonwrapping range rules.

Generic byte-copy postconditions snapshot entry fields after invalidating all
preceding may-writes. They retain complete typed cells, meet at joins and disappear
when a later destination write may overlap. Only generic summaries retain a
complete entry-relative write history for deferred copies. A specialized caller
applies them to its current memory and retains the resulting typed facts; it
cannot replay them against an earlier entry snapshot. A caller can also
instantiate a memory-transfer wrapper along a completely proven scalar path
when its summary has generalized inputs or unknown writes. A specialized loop
that widens its destination uses the same path proof as a generic summary. The
generic function body identifies the wrapper even when the specialized path
uses only inline stores and does not reach its copy syscall. Schema 12 also
follows inline loads/stores and counted loops through the
canonical typed-memory transfer. A specialized leaf with widened writes can
also replay an inline loop from an immutable source to a captured destination.
The completed instruction path supplies the caller's write intervals.
The requested length remains bounded by the
existing modeled-scratch limit. Every instruction, temporary state, write
footprint and visited register snapshot consumes the existing work or retained
memory budget; this creates no cached specialization. Direct nested transfer
wrappers use the same path proof and restore callee-saved registers and frame
origins at each matched return. The existing guest call-depth limit and active
entry recursion guard also bound these temporary paths. Unknown branches,
opaque or indirect guest calls, registered legacy runtime dispatch, multiple
copy syscalls and repeated block/register states cannot establish a returning
path. Ignoring memory in the repeated-state check can
reject a memory-driven loop, but cannot prove a path that did not return.
Successful path proofs carry their complete read intervals as well as their
writes, including direct nested paths and every finite length alternative.
A matched proof uses these reads instead of importing an unknown generic read
footprint. Changed source cells still prevent conditional summary reuse, and
unknown reads remain unknown; immutable image reads require no caller memory
facts. Temporary read intervals use the same retained-memory budget.
`instantiated_memory_path_instructions` and `instantiated_memory_path_stores`
record analysis work across successful inline paths, including all proven
length alternatives; these are not runtime execution counts.
`instantiated_copy_syscall_slot` and
`instantiated_copy_bytes` still refer only to an actual `memcpy`/`memmove`
syscall. Store effects include every complete destination alternative, without
assuming that different captures are disjoint. This propagation is demanded by
a captured source field or pointer, or by a known source/destination frame
range while the caller retains typed facts and the wrapper contains guest
stores. The latter lets a short stack-copy loop preserve fields outside its
actual writes even when the copied bytes are unknown. Plain syscall wrappers
keep their existing summary path: eagerly preserving their unrelated caller
snapshots can displace useful later specializations. Unknown addresses do not
authorize the frame-range path. A bounded append through a known holder can
also demand this proof. For a finite set of lengths, every member of the
existing value domain must complete its own proof before results are joined;
source and destination alternatives remain independent. Unknown branches or
inconsistent copy-syscall witnesses reject the entire joined proof. All cases
share the original work, retained-memory and call-depth limits. An empty
nested copy must still reach a matched return, and
the wrapper's descriptor loads and stores still execute through the canonical
memory owner. A zero argument alone does not establish preservation or erase
an unknown branch or write.

When all four specializations are occupied, a caller can also replay a
scalar graph that reads and writes fixed scratch cells. Every required input
register must contain complete literal, nonwrapping unsigned range, or bounded
captured-value alternatives. A fixed read cell can also be unknown, representing
all possible scalar bits rather than an assumed initial value. The replay
partitions these inputs independently and proves every combination; a failed
case rejects the complete joined result. Literal
inputs keep the existing path with known branch successors. Range inputs use
the canonical branch refinements, join forward CFG edges, and join every
reachable return. For an unknown fixed cell, forward paths remain separate until
return so a saved condition does not lose its associated value bound at a join.
Full-width unsigned ordering comparisons also narrow both bounded operands,
using the least restrictive endpoint of every alternative on the opposite side.
For example, `index < {0, 1}` permits only index zero. The endpoints are captured
before either operand's aliases change. This introduces no range for an
otherwise unknown ordinary scalar. Equality and
inequality still require a literal opposite operand; a jump to its own
fallthrough establishes neither outcome. Signed and truncated comparisons do
not inherit these unsigned bounds. Within a checked completed-array replay, a
signed branch can still select a known successor when each operand's complete
interval stays on one side of its sign bit after the instruction's width
projection. An interval crossing that bit does not decide the branch or gain
a new bound.
Within these paths, an unsigned subtraction followed by its borrow
comparison bounds the result using the known subtrahend. The local instruction
chain must prove that neither comparison operand nor the subtrahend was
redefined; equal unknown register values are not such a proof.
An ordinary fixed-cell replay rejects a reachable reverse-postorder backedge.
A checked completed-array replay can traverse a strided cursor loop whose end
is a nonconstant bounded count times a literal stride, or a full-width
decrement-to-zero loop whose taken edge carries a complete count in `[1,255]`.
It can also traverse an increment-to-bound loop when the selected unsigned
latch edge proves the counter remains below a stable positive bound, and a
bytewise equality loop when a positive signed length guard precedes a body
that preserves both the counter and bound. Each counted edge must prove a
finite, nonwrapping counter range. An equality exit to the instruction just
after a proved latch may be explored when reverse postorder ranks it as a
backedge of an enclosing loop. The signed guard immediately after that loop's
header may likewise take its forward fallthrough while the complete counter
is strictly below every positive bound; the actual backward bytecode edge
still needs its own counted proof. A positive singleton count can define a
strided end when its bounded base and scaled offset do not wrap. When the
ordinary transfer retains the same captured base with the exact scaled offset,
the end keeps that capture and its checked allocation extent. Within a proved
counted loop, pending paths with the same exact active counters may join
conservatively; paths with an unknown counter or outside the loop stay
separate. Other reverse-postorder backedges still need their own proof. The
local visit cap
rejects a loop that does not converge,
without publishing a partial result. These cases share the existing work and
retained-state budgets and do not add cached specializations.
The replay excludes a successor only when the whole-program return-reachability
proof shows that it cannot reach a matched guest return under the selected
host-runtime contract. Its writes do not affect the memory state of a returning
path.
The completed generic summary must bound every read and write to a fixed
1/2/4/8-byte cell; unknown or frame-relative footprints do not qualify.
Nested direct calls share the same
path proof, work budget, memory budget and call-depth limits. A returning
syscall without a supported transfer, an opaque call or an unproven cycle
rejects the proof. Pending states and joined returns
consume the existing retained-state budget. This adds no cached
specialization and infers no initial heap contents or allocator contract.

For a branch on one exact captured value, this replay retains both its affine
identity and the narrower interval proved on that path. The typed-memory owner
uses these sparse local bounds for alias checks, without modifying the shared
capture enclosure. Joins keep the hull of constraints present on both incoming
paths; memory overlays do not import another path's constraints. Summary inputs
discard local bounds, so they cannot silently specialize a cached summary.
Constraints and their temporary copies consume the existing retained-state
budget. A null/non-null return can carry the successful value's displacement,
conditional stores and bound together. Testing that exact return restores those
facts only on the non-null branch. This preserves a decreasing heap cursor
across repeated allocations, while a cursor reset can still prove actual
overlap. Alignment masks that clear a low-bit suffix project a known,
nonwrapping numeric enclosure, including path-local bounds. The result is a
numeric range, not the original pointer identity.

A complete set of successful heap-derived numeric returns names the one actual
returned value with a captured identity and enclosing numeric bounds.
This also applies when complete replay paths return a mixture of a literal
address and captured addresses. The new name describes the actual returned
value, without importing fields from any individual alternative or asserting
that it differs from incoming objects. A single existing capture and a union
containing only captured identities retain their original representation. Ordinary
summaries, stored return carriers, and scalar replay share the heap lower-bound
eligibility rule. A full-width stored return carrier is named before the
canonical store in both ordinary summaries and acyclic fixed-cell replay.
Replayed definitions are rebound through every nested call site, so repeated
calls do not equate their independently computed results. The store and its
actual returned value retain one identity, including conditional stores selected
by a non-null check. Subsequent writes and register definitions invalidate these
conditions through the ordinary transfer owner. An upper endpoint outside the
heap region does not erase the
value's identity or prove that every possible value is a mapped pointer. Its
fields therefore remain conditional on that return when branches merge. A null
alternative retains the existing conditional-definition rule: choosing the null
path cannot define a new successful-return identity. This does not correlate
other memory cells merely because their numeric alternatives match the return. The identity implies neither a fresh object nor
separation from another pointer. The canonical typed-memory reader can read an
unconditional absolute cell through its exact captured alias; it cannot expose
a conditional captured field through an unrelated literal address. Width and
overlapping-write rules remain unchanged. Successful scalar paths use the
existing `instantiated_memory_path_instructions` and
`instantiated_memory_path_stores` evidence fields.
`captured_addresses`, bounded may-write
intervals and `output_memory_copies` describe these additional facts separately
from literal CALLX target proofs.

Full-width equality comparisons preserve the identity shared by two offsets of
one captured value, including modular addition. Unsigned ordering additionally
requires both displaced numeric intervals to stay within the 64-bit address
space. Different captures, signed comparisons and truncated values do not
inherit that ordering. A 64-bit AND with an all-ones immediate or register mask
also preserves the value's identity. A mask that clears a low-bit suffix uses
the known numeric enclosure described above; other masks remain conservative.
These proofs share the normal branch and register-transfer owners and introduce
no allocator freshness or initial-memory assumption.
In an uncached fixed-cell path, an aligned captured value also retains its
proven modular difference from the original value. Typed stores use these differences to preserve disjoint fields;
a missing relation, a possibly overlapping range or an incompatible join remains
conservative. Call and tagged-return bindings preserve only constraints on the
same immutable values. These relations consume the existing retained-state
budget and do not change specialization limits. Exact proven aliases can
read the same typed field in either direction. A nullable returned identity
publishes its equality and stored fields only after the non-null selection;
existing return identities and distinct captured alternatives stay intact.
Proven numeric bounds follow the same bindings, including locally defined
returned objects when the summary preserves or projects caller memory. A shared
numeric enclosure alone supplies no equality or disjointness proof.

A block with one predecessor uses that predecessor's latest complete result,
without joining superseded solver snapshots as extra paths. Function entries
and blocks with multiple incoming edges retain their ordinary joins. At a real
join, mutually exclusive locally defined object identities can be renamed to a
shared result identity when both paths prove the same live carrier. Coexisting
objects, incoming identities and incompatible offsets cannot use this rule.
Common fields survive the rename; possible writes still invalidate aliases.
Joined identities and their source sets are charged to the existing state budget,
and distinct target values still obey the existing four-value limit.

Every result remains conditional on recognized CFG/function entries and its
recorded caller facts. Unaligned targets and continuation slots use raw VM rules;
proving an address does not prove call success. Unknown indirect entries,
partial loads, runtime/account contents, recursive effects, unresolved aliasing
and unproved expressions remain open. No result rewrites global CALLX dispatch
or closes its target set; dynamic fallback is mandatory.

Schema 13 introduced 1-, 2- and 4-byte scalar cells alongside full-width
pointer/value cells. Narrow stores truncate literal bits. Schema 16 also preserves
unsigned bounds when every value fits the stored width; a partial pointer store
cannot establish a pointer fragment. A scalar load reads an exact cell. For
a 1-, 2- or 4-byte load it can also select little-endian bits from one intact
wider cell on the same address anchor when every stored alternative is a
literal. Complete copies preserve cell widths, and possibly overlapping writes
invalidate them through the same typed-memory owner. Overlap is checked on the
64-bit address ring, including the final byte of each access. For captures
with a known relative displacement, the check uses the start of the write as
the origin. A range spanning the whole address space cannot prove that a cell
survives. A zero-length write changes no cells.

Parameterized output fields carry these narrow numeric facts across calls.
The existing 128-cell limit and all analysis budgets remain unchanged; the
larger map keys consume the retained memory estimate. Full-width word
counters keep their old meaning; separate
`input_narrow_scalar_cells`, `output_narrow_scalar_cells` and
`output_narrow_parameterized_fields` report narrow facts. Applied stored-value
counts include both widths. These pointwise cells alone do not preserve
tag/payload correlations between distinct return paths.

Contextual input keys retain full-width cells. Incoming narrow cells are
projected to unknown before specialization; they cannot consume the four slots
merely because a caller left different byte values in unrelated memory.
A callee can read a packed flag from a retained full-width caller literal,
read immutable image bytes and publish locally established narrow output fields. Narrow caller facts survive a call only after canonical
may-write invalidation, then new output postconditions are applied. Unknown
writes cannot restore a saved byte from an older invocation. The separate
untyped descriptor byte buffer also remains projected out. Consuming caller
narrow fields inside another function needs read-dependent input summaries and
remains an explicit precision gap; this round does not claim that capability.

A specialized tagged return also retains absolute cells proven on each return
path. Its actual output pointer may be disjoint from such a cell even when a
formal output postcondition cannot prove that separation. Selecting a tag can
restore these facts after the ordinary alias checks. This snapshot requires an
exact memory binding: reuse with changed unread inputs applies rebound
postconditions and captured object fields, without restoring old absolute
cells. Subsequent writes invalidate the conditional facts through the same
typed-memory rules.
A completed replay can also lose an exact record pointer from a caller stack
cell when its finite scalar table fills. The caller restores that word only
when the record's initialized marker is live and the replay's complete write
effects prove the original stack cell untouched.

Within one invocation, ordinary CFG joins and equal-tag return joins retain a
captured object's fields when its capture was introduced on only one incoming
path. The pointer, its fields, and checked record markers keyed by that capture
remain conditional on that path. Saved allocation extents use the same rule.
A capture already introduced on both paths still loses a field or marker if
either path forgets it. Possible-alias writes
continue to invalidate every overlapping capture. Backedges widen local
identities when they can repeat their definition; an earlier definition with
full-word fields keeps its identity through an inner loop. Incoming captures name
fixed values for that invocation and keep fields that survived ordinary write
invalidation. The caller still widens its own captures when its loop invokes
the callee again. This is
not an allocation freshness or non-aliasing proof.
The local definition history is charged to retained state and is reset at a
summary entry; incoming captures keep the ordinary must-fact join there.
A newly captured scalar return of exactly `null` or one nonzero captured value
can discard that capture's definition on the null branch. This relation follows
exact register copies, ends at calls, backedges and incompatible joins, and
does not apply to a capture already introduced on an earlier path or iteration.
It does not assume that allocation succeeds.
A full-width store of a bounded heap value that feeds the return can introduce
one immutable identity for that value. Predecessor ranges join before the store,
so separate bounds checks and covered literals do not split its identity.
A null/non-null return join retains those stores conditionally; a forwarding
summary can carry
them to a caller that tests the returned value. The non-null branch restores
only surviving stored-identity facts. Overlapping and unknown writes invalidate
them through the typed-memory owner; calls and backedges discard the older
relation. Equal numerical ranges of separately obtained pointers never equate
their identities. Conditional stores and temporary composition use the existing
retained-state budget, with no allocation-success or non-overlap assumption.

Functions without calls process CFG joins in reverse postorder, so acyclic
predecessors merge before naming a stored return value. Concrete functions whose
completed generic summary contains CALLX sites also use reverse postorder.
Concrete contexts carrying a validated input layout or a completed account
array also use reverse postorder to join checked payloads before replaying
their callees. Other generic summaries and concrete forwarding wrappers retain FIFO scheduling,
including the order in which they request the four cached specializations.
The scalar value lattice and resource limits remain unchanged.
A concrete summary's proven target can also retain an independently instantiated
generic input-expression witness when their actual target addresses agree.
That witness does not change the concrete summary's return or memory transfer.

`CallXContextSpecializationsPerEntry` still bounds each entry to four cached
specializations. Further inputs use explicitly marked generic summaries.
`SBFAnalysisLimits.def` owns the unchanged instruction, retained-state and
output budgets; dependency work is included. Generic summaries must complete
first. Specialization exhaustion discards incomplete results and uses completed
generic summaries, recording the reason. Generic-analysis or output exhaustion
fails the complete query. These precision policies do not increase corpus
request budgets.

## Solana program recovery

Above the SBF machine model, NeverD reports what a program means as a Solana
program. Every recorded fact carries the evidence that produced it, and anything
the bytes do not decide is left unset rather than guessed.

| Recovered | Evidence |
|-----------|----------|
| Base58 addresses in read-only data | `SBFKnownAddresses.def` match, or a constant the code materializes |
| The program's own declared address | a `sol_memcmp_` of exactly `kPubkeyByteCount` bytes against a read-only constant |
| Anchor instruction dispatch | a 64-bit comparison whose constant equals a namespaced SHA-256 discriminator |
| Cross-program invocation targets | the instruction record reachable from the invoke argument |
| The operation an invocation selects | a tabulated selector in `SBFProgramInstructions.def`, or a leading Anchor discriminator |
| Program-derived address seeds | the seed descriptor array reachable from the derivation argument |
| Account field reads and writes | a load or store whose address provably lands in the serialized input |

The loader passes one argument, the serialized input buffer at the base of the
input region, so constant propagation from that entry state gives named account
fields rather than raw offsets. `SBFAccountLayout.def` holds the official
serialization; its fixed fields are checked to tile their span exactly, so an
offset cannot silently drift.

`validateSerializedInput` checks an entire contiguous pre-execution ABIv0 or
ABIv1 buffer before returning a `SerializedInputLayout`. It validates account
count, backward duplicate indices, Boolean flags, initial original-length slots,
duplicate padding, account data lengths, the ABIv1 realloc window and alignment,
instruction data and the final program id. Every variable-length advance uses
the remaining buffer size before adding; truncated, oversized and trailing data
fail explicitly. The pinned Agave limits are in `SBFProtocolLimits.def`.
The returned offsets do not retain account contents or grant immutability,
transaction authority or no-alias facts after guest/runtime mutation.

### Scratch memory and syscall windows

A program almost never hands the runtime a constant. It assembles a seed array,
a serialized instruction, and that instruction's payload in its own frame or on
its heap, and passes a pointer. Reading only the loaded image would see the
pointer and nothing it addresses, so recovery carries a byte-accurate model of
the memory only this program can write, bounded by `kMaxModeledScratchBytes`.

Scratch recovery is demand-driven: the Solana CPI/PDA scratch fixed point is
constructed only when a real scratch consumer exists; programs without such a
consumer skip the whole-CFG fixed point. `SBFAnalysisLimits.def` defines host
analysis policy, not protocol limits: `MaxModeledScratchBytes` is 1,024 bytes
per program point and `ScratchFlowRetainedByteBudget` is a 16,777,216-byte
logical retained estimate. When the retained budget is exceeded, recovery
widens explicitly to `ScratchRecoveryPrecision::BlockLocal`. It discards only
cross-block must-facts; block-local replay remains sound and can still recover
same-block stores. The printer emits the stable line `recovery scratch-precision=block-local`, and widening never returns
half-converged must-facts.

Two facts decide what survives a call. `SBFSyscalls.def` says which argument
registers carry a VM address; `SBFSyscallMemory.def` says what the runtime does
through each of them, as a read or a write with a `Fixed`, `Counted`, or
`Opaque` extent. A syscall with no write window cannot change a caller byte, so
everything proven before `sol_log_` is still proven after it. A write bounded by
a length argument invalidates exactly that window. An `Opaque` write invalidates
its base address and everything above it, because a buffer never extends below
where it starts or across a VM region boundary. The effect summary in
`SBFSyscalls.def` and the window table are validated against each other in both
directions, so neither can drift alone.

`sol_memcpy_`, `sol_memmove_`, and `sol_memset_` are followed rather than merely
invalidated: with a proven destination, length, and source, the destination
bytes become known. That is what recovers the operation an Anchor program
invokes, since its payload is copied into place rather than mapped.

Only a resolved runtime syscall may preserve scratch, and then only according
to its audited write windows. Every internal, indirect, or otherwise unresolved
call clears the modeled bytes—even when no current argument points at
scratch—because an earlier escape or global alias can still let the callee
mutate them. `sol_invoke_signed_rust` and `sol_invoke_signed_c` write account
data rather than caller memory, so two invocations assembled in one block are
both readable.

The model is a forward must-analysis over the intra-function CFG: a byte
survives into a block only when every path that reaches it wrote the same value.
Call edges are not followed, because a callee inherits nothing from its caller's
frame. Its dependency worklist has no block-count precision escape hatch; an
opt-in release gate exercises the full 10 MiB, `1,310,720`-instruction ceiling.

Anchor derives a discriminator by hashing `<namespace>:<name>` with SHA-256 and
keeping the leading eight bytes, which is one-way. NeverD confirms candidates
instead: `SBFAnchorNames.def` is a dictionary of names that recur across
deployed programs, and `--sbf-idl` supplies the program's own IDL, which takes
precedence. Both the modern IDL layout with explicit `discriminator` arrays and
the legacy layout with derived discriminators are accepted; an entry that cannot
be matched is reported rather than dropped. A 64-bit comparison is only called a
discriminator once at least one of them resolves to a name, so an ordinary
constant comparison is never presented as an instruction.

`SBFKnownAddresses.def` records protocol and canonical-program addresses. Every
entry must decode to exactly 32 bytes, which the test suite enforces, so the
table validates its own spellings. The all-zero System Program address is only
recognized where code references it, because it would otherwise match every zero
run in read-only data.

Recovery needs the syscall ABI to read this correctly. SBPFv3 maps read-only
data at virtual address zero, so a length argument and a low data address are
the same number; `SBFSyscalls.def` therefore records which argument registers
carry a VM address, and only those are followed.

The two invocation syscalls describe the same instruction with two different
structures, and `SBFCPIABI.def` keys both layouts by the syscall that selects
them. Reading one with the other's offsets does not fail; it silently reports
the first account as the invoked program. `SBFProgramInstructions.def` then
names the operation a canonical program was asked for, from the selector its own
interface publishes: a bincode variant index for the system, stake, lookup-table
and upgradeable-loader programs, and a leading byte for the token programs,
including Token-2022's extension range on top of the numbering it shares with
the original token program. An unlisted selector is reported as its number.

`SBFLints.def` catalogs whole-program observations: a missing signer or owner
check, an invocation target that is not constant, a deprecated or feature-gated
syscall, and an SBPF version that SIMD-0500 will stop accepting for deployment.
Each carries a severity and a confidence, and the signer and owner lints stay
silent unless at least one account access was resolvable, because absence of
evidence is not evidence. A lint never changes decoded semantics.

Nothing in this layer contacts the network. Live IDL and account fetching remain
outside the tool.

C and Rust share one backend-neutral structuring pass. It emits direct
`if`/`if-else` plus natural `while`/`loop` constructs when every reachable
block has a unique reducible representation. Internal calls, CALLX, and
irreducible control flow conservatively retain the exact PC dispatcher, so
readability never changes execution semantics.

The default dispatcher layout groups slots by HighIR function ownership and
splits each group into regions bounded by
`SBFSourceLimits.def::MaximumDispatcherRegionSlots`. Shared tails and unowned
slots have explicit regions; continuation slots retain their faulting entries.
All regions operate on one VM register/call-frame state, with common frame and
legacy runtime-call helpers. A layout boundary does not change guest calling
conventions, dynamic entry rules or fault ordering. These compiler-sized regions
are not yet structured, independently callable recovered functions.

The partitioned C layout retains every case label while allowing sequential
instructions to fall through only to their actual next slot. LDDW still skips
the continuation's faulting entry. Shared memory helpers retain callback
validation, exact status conversion and result extension. Rust uses private
named register fields and shared memory helpers to bound frontend work. A
memory error stops at the region's common post-step check before another
instruction or callback can execute, including before a terminal overrun.
Public host contracts and architectural register identities are unchanged.

Partitioned Rust keeps saved registers, frame pointers, return PCs and depth
in one private call-stack object. Shared call helpers record entry faults for
the post-step check, and combine legacy dispatch with frame entry to avoid
repeating error propagation in every arm. A legacy host fault stops before
frame entry; a CALLX frame-entry fault stops before target validation. Saved
state and frame limits follow the same software calling convention.

The partitioned Rust loop advances the default PC once before dispatch, with
an extra slot advance for LDDW. Branches, calls and returns replace that default;
a region handoff retains the original dispatch PC. This removes a repeated
fallthrough assignment from each ordinary arm while keeping every raw entry.
Monolithic and structured Rust use the same borrowed register view as those
partition handlers. The private bank retains each VM write, including a final
load or arithmetic result immediately before execution overrun; host effects
and faults still occur in their original order. These terminal programs remain
compilable with warnings treated as errors.

The syscall database includes logging, memory, PDA, SHA-256/Keccak/Blake3,
Poseidon, secp256k1, curve and alt-bn128 operations, big modular exponentiation,
CPI, return data, sibling instructions, compute-unit queries, and current
sysvars including epoch rewards. Each record carries exact register arity,
return kind, effects, availability, and provenance. Published feature-gated
entries remain distinct from stable entries; Agave-master-only SHA-512,
BLS12-381 decompression, and pairing metadata is not presented as cluster
stable. The audited Agave revision is stored in
`SBFUpstreamSources.def`, not embedded in backend code.

Legacy relocations `R_BPF_64_64`, `R_BPF_64_RELATIVE`, and `R_BPF_64_32` are
recognized centrally.
Text relocations are applied before decoding, including both halves of LDDW
addresses and the official Murmur3 CALL key written by the legacy VM loader.
When a legacy artifact has already applied and stripped `R_BPF_64_32`, NeverD
recomputes the official function-registry key from function symbols and target
slots to retain internal-call recovery.

## Generated LLVM runtime contract

Lifted LLVM never treats a VM address as a host pointer. Checked load, store,
and syscall declarations return an `i32` status; loads and syscalls write their
`i64` value through an output pointer. Every nonzero status branches to an
explicit SBF fault block before execution can continue. The resulting module
is passed through `llvm::verifyModule` before it leaves the backend. Runtime
declarations carry typed `nounwind`, `captures(none)`, and `writeonly`
attributes where their ABI permits it; fault callbacks are marked cold. Normal
programs retain one LLVM block per analyzed SBF basic block, while CALLX
programs add only the dynamic entry blocks required to model any valid raw
instruction address. All CALLX sites share one raw-slot dispatch table. Each
site retains target evaluation, frame setup, bounds-check ordering and its own
fault address; SSA PHIs carry the checked target and source address into the
shared table. LDDW continuation targets still reach their invalid-instruction
blocks, and v2 unaligned targets retain their slot-flooring semantics. Target
edges grow with the raw slot count rather than slot count times CALLX sites;
ordinary direct calls and the return dispatcher retain their existing paths.

## Generated C host contract

The C backend emits portable C11 and a typed environment:

```c
#include <stdint.h>

typedef enum neverd_sbf_status {
  NEVERD_SBF_OK = 0,
  NEVERD_SBF_INVALID_INSTRUCTION = 1,
  NEVERD_SBF_MEMORY_ACCESS = 2,
  NEVERD_SBF_DIVIDE_BY_ZERO = 3,
  NEVERD_SBF_DIVIDE_OVERFLOW = 4,
  NEVERD_SBF_CALL_DEPTH = 5,
  NEVERD_SBF_UNKNOWN_SYSCALL = 6,
  NEVERD_SBF_UNKNOWN_FUNCTION = 7,
  NEVERD_SBF_EXECUTION_OVERRUN = 8,
} neverd_sbf_status;
/* v2 is fixed-width: values 0..8 reuse the legacy constants above. */
typedef uint32_t neverd_sbf_status_v2;
enum {
  NEVERD_SBF_INVALID_REGISTER = 9,
  NEVERD_SBF_INVALID_BRANCH = 10,
};
typedef uint64_t neverd_sbf_runtime_feature_mask;
typedef struct neverd_sbf_runtime_features {
  neverd_sbf_runtime_feature_mask bits;
} neverd_sbf_runtime_features;

/* Generated feature constants have the form NEVERD_SBF_RUNTIME_FEATURE_<Name>. */
typedef struct neverd_sbf_syscall_invocation {
  uint32_t hash;
  uint64_t arguments[5];
  neverd_sbf_runtime_features runtime_features;
} neverd_sbf_syscall_invocation;

/* v1 is the exact legacy four-field ABI. */
/* All callback fields return int, including the v2 callback. */
typedef struct neverd_sbf_environment {
  void *context;
  int (*load)(void *, uint64_t address, uint32_t width, uint64_t *value);
  int (*store)(void *, uint64_t address, uint32_t width, uint64_t value);
  /* Legacy syscall callback: hash, five arguments, output value. */
  int (*syscall)(void *, uint32_t hash,
                 uint64_t r1, uint64_t r2, uint64_t r3,
                 uint64_t r4, uint64_t r5, uint64_t *result);
} neverd_sbf_environment;

/* The v1 entrypoint reads only the four fields above. */
neverd_sbf_status neverd_sbf_program(
    neverd_sbf_environment *env, uint64_t input,
    uint64_t instruction_data, uint64_t *result);

/* v2 is a distinct ABI: the old layout is embedded and never extended in place. */
typedef struct neverd_sbf_environment_v2 {
  neverd_sbf_environment base;
  /* NULL callback falls back to base.syscall. */
  int (*syscall_with_features)(
      void *, const neverd_sbf_syscall_invocation *, uint64_t *result);
  /* NULL selects the program snapshot; a pointer to zero is an explicit empty snapshot. */
  const neverd_sbf_runtime_features *runtime_features;
} neverd_sbf_environment_v2;

neverd_sbf_status_v2 neverd_sbf_program_v2(
    neverd_sbf_environment_v2 *env, uint64_t input,
    uint64_t instruction_data, uint64_t *result);
```

`width` is in bits. Every generated C callback returns `int`, including
`syscall_with_features`. For the v1 `neverd_sbf_program` entrypoint, zero
means success; any nonzero `load` or `store` return is normalized to
`NEVERD_SBF_MEMORY_ACCESS`, and any nonzero `syscall` return to
`NEVERD_SBF_UNKNOWN_SYSCALL`; v1 never propagates an exact callback status.
Internal `InvalidRegister` and `InvalidBranch` faults also normalize to
`NEVERD_SBF_INVALID_INSTRUCTION`.
The v2 `neverd_sbf_program_v2` entrypoint is the exact-status path: a
recognized `neverd_sbf_status_v2` callback value, including 9 or 10, is
preserved as the handled fault. The v2 entrypoint also preserves internal
`InvalidRegister` and `InvalidBranch` as 9 and 10. An unknown callback value
uses the generated operation-specific fallback. A null `syscall_with_features`
falls back to `base.syscall`; its callback still returns `int`.
The v1 struct and entrypoint remain compatible with legacy hosts. Use the
separate v2 entrypoint to receive `syscall_with_features` and the resolved
runtime-feature snapshot. Registers, return PCs, callee-saved r6-r9, frame
pointers, VM addresses, division faults, wide PQR operations, and wrapping
shifts are represented in the generated source. Only helpers actually used by
the program are emitted, so `clang -Wall -Wextra -Werror` accepts minimal
output.

## Generated Rust host contract

Rust output is stable, safe Rust and uses a trait rather than raw pointers:

```rust
// The v1 source contract remains Result-based.
pub enum SbfError {
    InvalidInstruction, MemoryAccess, DivideByZero, DivideOverflow,
    CallDepth, UnknownSyscall, UnknownFunction, ExecutionOverrun,
}

#[repr(u32)]
#[non_exhaustive]
pub enum SbfErrorV2 {
    InvalidInstruction = 0, MemoryAccess = 1, DivideByZero = 2,
    DivideOverflow = 3, CallDepth = 4, UnknownSyscall = 5,
    UnknownFunction = 6, ExecutionOverrun = 7, InvalidRegister = 8,
    InvalidBranch = 9,
}

pub struct SbfRuntimeFeatures { bits: u64 }
impl SbfRuntimeFeatures {
    pub const fn from_bits(bits: u64) -> Self { Self { bits } }
    pub const fn bits(self) -> u64 { self.bits }
    pub const fn contains(self, feature: Self) -> bool {
        (self.bits & feature.bits) != 0
    }
}

pub struct SbfSyscallInvocation {
    pub hash: u32,
    pub args: [u64; 5],
    pub runtime_features: SbfRuntimeFeatures,
}

pub enum SbfSyscallOutcomeV2 {
    Unregistered,
    Returned(u64),
    Fault(SbfErrorV2),
}

pub trait SbfEnvironment {
    fn load(&mut self, address: u64, width: u8) -> Result<u64, SbfError>;
    fn store(&mut self, address: u64, width: u8, value: u64)
        -> Result<(), SbfError>;
    fn syscall(&mut self, hash: u32, args: [u64; 5])
        -> Result<u64, SbfError>;
}

pub trait SbfEnvironmentV2 {
    fn load(&mut self, address: u64, width: u8) -> Result<u64, SbfErrorV2>;
    fn store(&mut self, address: u64, width: u8, value: u64)
        -> Result<(), SbfErrorV2>;
    fn syscall(&mut self, hash: u32, args: [u64; 5])
        -> Result<u64, SbfErrorV2> {
        let _ = (hash, args);
        Err(SbfErrorV2::UnknownSyscall)
    }
    fn syscall_outcome(&mut self, hash: u32, args: [u64; 5])
        -> SbfSyscallOutcomeV2 {
        match self.syscall(hash, args) {
            Ok(value) => SbfSyscallOutcomeV2::Returned(value),
            Err(SbfErrorV2::UnknownSyscall) => SbfSyscallOutcomeV2::Unregistered,
            Err(error) => SbfSyscallOutcomeV2::Fault(error),
        }
    }
    // Some(SbfRuntimeFeatures::from_bits(0)) is an explicit empty snapshot.
    fn runtime_features(&self) -> Option<SbfRuntimeFeatures> { None }
    fn syscall_with_features(
        &mut self, invocation: SbfSyscallInvocation
    ) -> SbfSyscallOutcomeV2 {
        self.syscall_outcome(invocation.hash, invocation.args)
    }
}

pub fn neverd_sbf_program<E: SbfEnvironment>(
    env: &mut E, input: u64, instruction_data: u64,
) -> Result<u64, SbfError> {
    let _ = (env, input, instruction_data);
    unimplemented!("generated program body")
}
pub fn neverd_sbf_program_v2<E: SbfEnvironmentV2>(
    env: &mut E, input: u64, instruction_data: u64,
) -> Result<u64, SbfErrorV2> {
    let _ = (env, input, instruction_data);
    unimplemented!("generated v2 program body")
}
```

The original entrypoint and `SbfEnvironment` remain the v1 Result-based
contract. The separate `_v2` entrypoint uses `SbfEnvironmentV2`: its
`runtime_features` method returns an optional explicit snapshot (`Some` with
zero bits means an explicitly empty snapshot), and `syscall_with_features`
receives that snapshot with the hash and five arguments. `syscall_outcome` is
the compatibility bridge for Result-valued syscall hosts. `SbfErrorV2` is
`#[non_exhaustive]`; callers should use a wildcard match for future variants.
The generated entry points use fixed-size safe arrays for registers and call
frames. Representative output is compiled with `rustc --edition=2021
-D warnings` in the test suite.

## C API

Existing session operations work unchanged after loading SBF: synchronized
recovered-function lists, disassembly, Low/Med/High/LLVM dumps, CFG/call graph
JSON, sections, symbols, relocations, strings, and headers. Select Rust
explicitly with the appended output-language enum value; existing enum values
remain ABI-stable.

```c
neverd_session_t session = neverd_session_create();
neverd_sbf_set_strict(session, 1);
neverd_sbf_set_version(session, "auto");
/* Which runtime the answer is about. Defaults describe mainnet-beta as it
   stands, under loader-v3, for a program that is already deployed. */
neverd_sbf_set_cluster(session, "devnet");
neverd_sbf_set_slot(session, 474768000);
neverd_sbf_set_loader(session, "loader-v3");
neverd_sbf_set_purpose(session, "deployment");
/* Optional: name Anchor handlers from the program's own IDL. */
neverd_sbf_set_idl(session, idl_json);

const char *rust = neverd_decompile_all_ex(
    session, "program.so", NEVERD_OUTPUT_RUST, 0, 0);
/* consume rust, then: */
neverd_free_string(rust);
neverd_session_destroy(session);
```

## Verification and limitations

The reproducible evidence snapshot was audited on 2026-08-24 and is pinned by
`SBFUpstreamSources.def` to Anza `sbpf`
`2510663bb8d894e8e3094be351e4bb4b604f1f84`, Agave
`ef210d67f2fabeee1730498188fa78854260c679`, and the Solana SDK
`122f32e571ce39face4beffaccea733e37c207fd`; the external loader corpus is
Firedancer test-vectors
`68bb4af40235562e8852fa23d5727e49c2a0b862`.

| Evidence | Enforced contract |
|----------|-------------------|
| Official ELF manifest | All 23 pinned `sbpf/tests/elfs` artifacts have explicit load/execution outcomes and pass 23/23, covering legacy and strict layouts, relocations, calls, function pointers, data, and reject cases |
| Validator-compatible loader corpus | `NeverDSBFAgaveConformanceTests` authenticates the pinned Git tree and matches all 1,955 `sol_compat_elf_loader_v1` fixtures: 1,399 accepts and 556 rejects, plus `entry_pc`, `text_off`, `text_cnt`, `rodata_hash`, and `calldests_hash` for every accepted ELF |
| Independent official-process oracle | `NeverDSBFExternalOracleTests` drives the separately built pinned Anza verifier through the typed `SBFOfficialOracleProtocol.def` boundary and matches 1,411 opcode/verification-boundary probes across v0-v4 |
| Strict ELF differential | The separate `41-case strict ELF differential` sends deterministic strict-v3 header, range, overlap, entrypoint, and compatibility fixtures through one official `verify-elf-batch` process; these cases are not part of the 1,411 opcode/verifier total |
| Official execution differential | `SBFOfficialExecutionConstants.def` pins 508 active `(Version,Opcode)` cases plus 58 boundary cases: 566 exact official-process comparisons of outcome, canonical fault, result, instruction count, target hits, final input bytes, and syscall trace; these cases are separate from the 1,411 verifier probes and 41 strict-ELF cases |
| Hostile input corpus | `SBFOfficialELFMutations.def` and the malformed corpus cover overflow, overlap, truncation, inconsistent headers, optional-debug corruption, bad relocations, invalid registers, LDDW continuations, branches, and immediates; the table is the contract, so this document deliberately does not freeze a changing aggregate count |
| Typed verifier/fault model | `SBFOfficialVerifierCases.def` supplies upstream boundary cases, while `SBFValidationRules.def` and the raw-byte interpreter keep verifier, fault, and lowering decisions independently observable |
| Differential backends | LLVM ORC, generated C11, and safe stable Rust compare return/fault, writable memory, and syscall traces with the raw oracle; LLVM modules also pass `llvm::verifyModule` |
| CFG and scale invariants | `SBFEdgeKinds.def` distinguishes call and intraprocedural edges; per-function ownership, shared tails, multi-latch loops, gap-aware mapping, and dependency worklists have focused regressions including the 10,000-scale fixtures |
| Source ABI and Solana recovery | `SBFSourceStatuses.def` and `SBFArgumentRegisters.def` type the generated-source contract; Base58, Anchor, account layout, CPI, syscall windows, and recovered-fact silence are independently checked |
| Chain activation | `SBF_RUNTIME_VERSION` and runtime feature rows carry version, cluster, activation account, and slot. An `RPC activation audit` can compare those rows with a live node without making ordinary analysis network-dependent |

Linux Release CI reads the exact revisions and Rust toolchain with
`--print-pinned-revision`, `--print-test-vectors-revision`, and
`--print-toolchain`; it builds the detached official process and authenticates
a sparse corpus checkout before exporting `NEVERD_SBPF_ORACLE` and
`NEVERD_AGAVE_CONFORMANCE_ROOT`. Both external gates are therefore mandatory
there rather than silently skipped. A normal local build still discovers those
tests but may skip them when the explicit oracle/corpus environment variables
are absent. The loader gate intentionally does not run the instruction
verifier: Agave's loader corpus contains accepted ELFs that a later verifier
rejects, and conflating those stages would manufacture false loader mismatches.

The backend execution contract exposes `r0` as the return value, plus fault
status, VM memory effects, and syscall calls/results. Other final registers are
an internal implementation detail and are not claimed as an external ABI.

To refresh the evidence, update the full revisions in
`SBFUpstreamManifest.def`, `SBFUpstreamOpcodes.def`, and
`SBFUpstreamSources.def`; review upstream loader/verifier/config and Agave
syscall registration changes; then run:

```bash
NEVERD_SBPF_ROOT=/path/to/sbpf \
NEVERD_AGAVE_CONFORMANCE_ROOT=/path/to/firedancer-test-vectors \
NEVERD_AGAVE_CONFORMANCE_REVISION=68bb4af40235562e8852fa23d5727e49c2a0b862 \
  cmake --build build --target check-neverd-sbf
```

### Comparison-tool audit

The comparison tools are useful for presentation, execution, proof, and
recovery ideas, but are not interchangeable semantic oracles. The 2026-08-24
audit found:

- Blueshift `sbpf` at `704e40f7aa82446555b19d9ffbc0a6e18a35480f`
  is an active assembly scaffold, disassembler, and debugger;
  it is a useful UX/ISA cross-check, not a general source decompiler with this
  official-process and multi-backend differential evidence surface.
- `ezBPF` at `88829078a6d7682a2baed0d696d500401c263750` identifies itself as
  deprecated and points users to Blueshift. Its single byte-to-enum opcode map
  makes it a useful archived predecessor, not a version-aware decoder for
  moved-memory encodings, JMP32, and the rest of the current v0-v4 matrix.
- `qedsvm` at `99bd5ede85374adc7fc5c835c2432ecf4e123fd1`
  ties selected `.so` bytecode paths to machine-checked Lean theorems,
  a stronger path-proof capability than NeverD claims. Its current ELF loader
  explicitly accepts only V0 and its verification scope is selected paths, so
  it complements rather than replaces whole-program v0-v4 decompilation.
- `leanprover-solanalib` at
  `6c115ef1ef6a0cde8dbd6fd875b7dc87d60939ec` provides valuable formal
  decoder/interpreter/verifier
  material using its own two-version semantic model; it is a proof reference,
  not the current Agave/sbpf ELF and runtime-activation oracle.

- `sol-azy` at `362327a798e5dad6e12aa9abf3ed9ed52c17ef6a` has no
  committed `Cargo.lock`. After pinning its broken transitive dependency only
  in an isolated temporary copy, it decoded the official legacy
  `relative_call_sbpfv0.so`; its `sbpf` v0.14.2 loader panicked on the current
  strict `relative_call.so`, and the generated legacy CFG retained an undefined
  node. NeverD keeps this tool as an advisory display baseline.
- `solana-data-reverser` at
  `bf90923adec984a61ca0437e9d341360ac1b11ee` analyzes account-data bytes and
  RPC metadata, not executable SBF semantics.
- The Ghidra-oriented `SolDragon` integration at
  `002b98677a5e595a773af6607b77210f5ea71db7` describes its stack-frame,
  VM-memory-map, syscall-name/signature, and analysis work as WIP.
- `bn-ebpf-solana` at `c3fe0de45d37eb68dcb08f2498c6e1f986056572`
  provides Binary Ninja UI/LLIL integration and SDK types, but requires Binary
  Ninja 5 plus plugin dependencies and was therefore not a headless oracle.
- `r2ghidra-solana` at
  `eca0b8e2d307e00991e289b8f9b0f45743819f1b` provides strong Ghidra C-like
  UX, `C-like-pdg`, and account/Anchor/string/syscall views. Its pinned CI
  passed, but its Solana-specific testsuite is commented out and the smoke test
  decompiles `/bin/ls`. In a direct reproduction it emitted reasonable C for
  official V0 `relative_call_sbpfv0.so`, while current official V3
  `relative_call.so` failed in `pdg`.
- `radare2-solana` at
  `292d845681be377cadc9959a74c2cadeb6e7f412` applies V2-only SIMD-0173/0174
  semantics to `>= V2`; pinned official `program.rs` restricts them to V2.
  It also has no V4 CPU profile.
- `SBPF-3-1` at `0e602c93007faa96bccb8e1e12040954ff108b6f`
  has two simple Cargo tests and no CI. Version detection still returns
  `None`/V0, its decoder matches the opcode high nibble, and its jump recovery
  uses `imm` instead of `off`; official V0 and V3 relative-call ELFs therefore
  produced the same incorrect pseudocode in the direct reproduction.

`SBFComparisonTools.def` is the single authority for comparison display names
and full revisions. The final bounded public sweep additionally found:

- `blastrock/Solana-eBPF-for-Ghidra` at
  `c3ad719004726fe924dbed901eca2744ad82c85d` offers real Ghidra P-code UX, but
  one unversioned SLEIGH model fixes CALLX to `dst`, mixes legacy/current
  opcodes, has no real tests or CI, and its default source lacks a referenced
  relocation-constant class.
- `SolEmu-Ghidra` at `6520af2ff104d5adbec24632ba3afa3bef0da529`
  inherits that byte-identical decoder and adds useful emulator UI around
  explicitly simulated or placeholder CPI, cryptographic, and ZK behavior;
  it likewise has no real tests or CI. `Ghidra_sBPF` at
  `907bd4476432ca83bb2352686ad1ccafdb38504c` offers manually selected v1-v3
  languages, but cumulatively includes V2-only encodings in V3, has no V0/V4
  auto-selection, and has no tests or CI.
- `solana-ebpf-ida-processor` at
  `aacd215907266190ed9c6c1b408ca9309f92ecdd` is a useful IDA disassembler and
  relocation UI, not a source lifter; its mixed opcode map always reads CALLX
  from `imm` and has no tests or CI. `solana-bpf-reverse` at
  `39479a3bddb8cb866ee499266a76a1b54069b222` emits heuristic reports and Rust
  TODO scaffolding from hard-coded layout guesses; its run had 9 passing, 2
  failing, and 1 skipped test, with no CI.
- `solens` at `22defa1c8f4118dacd42f5c291f1ac31609fc0e5` is a V2-only
  terminal disassembler with zero tests and no CI. `sbpf-decompiler` at
  `37b8bc0edc7ce347abee466f5f974e900c1948df` currently has a three-line
  `Hello, world!` implementation, zero tests, and no CI.
- `sbpf-eye` at `5277a52aeb58e50b6ff8f9020414334765369b49` is an explicitly
  lightweight WIP instruction/CFG TUI: 3 tests pass, but it has no semantic IR,
  source emitter, or CI. `svm_bytecode_analyzer` at
  `12aa236db8964e6be661e38131c2dc81588cf19c` is a disassembler/CFG analyzer,
  not a lifter; its register/offset byte decoding is incorrect and its test run
  had 17 passes and 1 failure, with no CI.
- `giraffexiu/Solana-eBPF-for-Ghidra` at
  `81c1e3c2b9ba35091e4a2d8bb6eb23fd59339f07` is a one-commit snapshot of the
  same Ghidra lineage, with no added version semantics, tests, or CI. `CertSBF`
  at `bb93a97cf0c64d119d08ec851e8e820315beb59e` is valuable Isabelle/HOL
  formalization of older rBPF semantics, not a current whole-program V0-V4
  source decompiler.

Official `sbpf` and Agave behavior remains the semantic authority.

On this bounded, reproducible 2026-08-24 audit, NeverD has the strongest
evidence we found among audited public general-purpose SBF decompilers. That is
a comparative engineering claim, not an absolute or permanent “world first”
claim; a newer tool or upstream revision can change it.

The final 2026-08-24 live `RPC activation audit` matched all 38 feature
accounts and 89 activation rows: finalized mainnet slot 441305159, testnet slot
433055669, and devnet slot 487238699. A system-owned empty pending account,
`VirtualAddressSpaceAdjustments` on mainnet, is correctly not treated as
activated. Ordinary analysis remains deterministic and offline, and the
documentation does not hard-code RPC URLs.

Intentional limits:

- SBF binary rewriting and object-code roundtrip are rejected explicitly.
- Anchor IDL/type recovery and live Solana RPC/account fetching are not part of
  the loader. They can be layered on the recovered addresses and call metadata.
- Generated source exposes syscalls and VM memory through a host contract; it
  is not a standalone Solana runtime.
- Relaxed mode is for inspection. Invalid instructions remain explicit and are
  never silently assigned guessed semantics.
