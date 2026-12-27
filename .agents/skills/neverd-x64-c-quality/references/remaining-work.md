# Remaining x64 C-quality work

## Windows register evidence (2026-12-13)

In the 384-image Windows sweep against `7e76f8645e`, 444 x64 LLVM C
flag seeds were overwritten before every read. Check a full typed store,
its position after the seed and dominance over every load. A partial
store, an alias escape or an earlier load still requires the input.
The replacement passed all 256 input bytes at each site. Among the 472
remaining x64 diagnostics, 156 are direct register jumps whose targets
are incoming RAX. Preserve the unknown target without call-site evidence.
The Windows SEH state file records the other architectures and totals.

## Other source inputs

HighC now retains an available low byte or word across a scalar copy when the
upper register bits are missing. Reads of wider slices still require the
corresponding bytes. An indirect call with an unresolved target and prototype
can therefore show the known low assignment and still require the full call
operand. Its argument count and types need independent target or type evidence.

Paged return-stack entries report each original instruction’s input domain.
Aligned SSE, MXCSR, task priority, controls, descriptors and serialized locked
RAM share the paged executor. Clock/MSR results and a hidden-RTM XBEGIN need
the matching original observation when register and RAM state is insufficient.
See [instruction-time inputs and effects](../../../../docs/x64-continuation-source.md#instruction-time-inputs-and-effects).

The APIC owner now distinguishes CR8 reads, real writes and paired-state
import. Same-value writes clear TPR subpriority; reads/imports retain it.
Reserved-bit writes and mismatched CPU/APIC imports reject without effects.
Compile-only proofs cover all initial TPR bytes, legal classes, every reserved
source bit and post-write arbitration. The PPR equal-class subpriority choice
is explicitly the QEMU/KVM profile, not a universal hardware claim. The
V6 scheduler now offers explicit `notify_cr8_writes` completion
notifications, shared by both C routes and scheduled function/call views.
The driver notifies before the next poll after every committed write, including
same-value writes and the last budgeted instruction. The embedding supplies
the bridge and coherent initial CPU/APIC banks. In paged and paged-debug
exports, the opt-in admits audited CR8 transfers for all sixteen GPRs with
the documented ignored width prefixes. A privilege or reserved-bit fault
raises #GP(0) before the transfer publishes any effects. The scheduler reads
one progress receipt to charge the attempt and distinguish an execution
breakpoint from a post-commit trap. TPR aliases, device routing, source
arbitration and complete environment import remain open. The registry inputs
have the ordinary scalar binding below.

For physical entries whose return stack can change, the V6 paged
`return_stack_events` interface supplies named C entry points on both routes.
The producer supplies the current offline state and paged memory once per
invocation. Each instruction obtains its operands at its original PC. CALL,
RET, audited unproved jumps and privilege returns expose their distinct exits.
See [the invocation and resumption contract](../../../../docs/x64-continuation-source.md#paged-entries-with-a-changing-return-stack).

The single-function ordinary C view can take an original V6 pre-CALL state
directly, including a bounded stack window for offline analysis. Its checked
64-bit load consumes one observation at the actual operand. The unbound
ordinary ABI still requires an original input when this value is observed.
Immediate-abort V6 steps admit the native pair when RTM or RTM_ALWAYS_ABORT
is enumerated on the original CPU. Captured RTM_DISABLE, an active
IA32_TSX_FORCE_ABORT bit 0, or the combination of the RTM_ALWAYS_ABORT and
RTM_FORCE_ABORT CPUID bits fixes RAX at zero and selects the
original fallback during export. With hidden RTM and insufficient evidence,
the step retains the original native boundary.
An isolated QEMU/KVM vector 6 stop at the selected XBEGIN can supply the
missing evidence. The [GDB capture command](../../../../scripts/gdb_xbegin_capture.py)
collects the two register banks, original bytes, exception gates and hardware
frame for the existing V6 export validator. An observed fallback EAX belongs
to that attempt. Ordinary exports perform no debugger queries.
The [manifest probe](../../../../scripts/qemu_xbegin_probe.py) stages the
unresolved instruction in a fresh diskless KVM guest and produces the complete
request from its first stop. It uses the same debugger capture and V6 validator.
Use `--x64-xbegin-observation` to reuse either capture file with a new selection
that includes the observed instruction. The target request owns its dispatch.
An entry selection can keep automatic RTM checks at other sites. The observed
site contributes the vector 6 step and has no RTM abort successor of its own.

The ordinary HighC and LLVMC interfaces now expose an unresolved fixed
Win64 outgoing word at its authenticated direct CALL. Bind
`NEVERD_WIN64_CALL_STACK_U64(pc, offset)` to the original occurrence's
64 bits to pass the fifth argument in both registry calls. The sixth argument
retains its recovered value. The default source imports the original word
and preserves the registry call through optimization. The physical word
can differ across invocations with identical ordinary entry parameters.
Single-entry HighC exports also keep mapped direct callees distinct from
MinGW header declarations when only the PDB names the omitted routine.
Ordinary and original-state HighC exports use open declarations for direct
Win64 calls with unknown parameter types when every use passes only integer
or pointer slots. Both GNU C11 and C23 retain the argument promotions and
original linker symbols. For a plain external C name, the assembler label
uses the compilation target's C symbol prefix. An explicit binary label
keeps its exact spelling. The macOS source execution tests cover both a
separately defined helper and a visible zero-argument prototype in Clang C11.
A focused PE export resolves the two code operands
of a verified native dispatch frame from exact PDB publics. The same
instruction check lets the register analysis use a reached service's
documented parameters when its public was omitted at load. A direct Win64
call can retain its physical RCX result across the x87 context transport,
with both the call target and the two x87 state transfers preserved.
The V6 `native_rtm_abort_steps` binding handles an authenticated immediate
abort pair under declared RTM support as one translated step. It preserves
early-abort EAX and the original fallback. The earlier environment-budget
interface remains available when capability needs to be checked at the step.

Ordinary Win64 calls can again retain the previous call's physical RCX on
large dependency graphs. The unread-register proof propagates only incoming
families that can reach each call, within the same work limit. On the five
original ordinary roots this reduced missing arguments from four to two per C
route. The instruction and observer checks could not establish a complete
fifth outgoing word for either registry call. The paged V6 function-call
interface retains that slot in the original machine state. Ordinary C takes
the full word from the binding at the corresponding CALL.

The independent `X86LocalApicFixed` component now owns enabled fixed-message
reception/coalescing, priority, nonconsuming selection, exact acknowledgment
and ordinary EOI bank transitions. Arrivals preserve in-service requests;
coalesced messages still update TMR, while level deassertions preserve every
bank. Compile-only assertions cover every fixed vector and priority class,
the arrival truth table, two-slot lifetimes and external EOI obligations.
`scripts/qemu_save_lapic.py` transports captured banks through that same C++
validator, with an explicit delivery-profile binding and all other event
evidence retained. It adds no default decompiler or instruction-loop work.
This closes the local fixed-bank model, arrival transitions and transport;
arrival routing/timing, source arbitration, TPR/CR8/device wiring, complete
environment import and both ordinary registry inputs remain open.

Offline event-boundary interpretation now distinguishes QEMU post-load
exception reinjection from pending payloads and stale error codes. The
separate `scripts/qemu_save_events.py` retains NMI phases/masking, injected
software interrupts, halted/MP/crash/triple-fault state and APIC bit banks.
Unsaved instruction shadows stay unknown unless explicitly bound; no event is
selected, acknowledged or delivered. Shared CPU/APIC/subsection checks keep
existing V6/control exports consistent, with no ordinary-decompiler or
instruction-loop work. This closes event evidence interpretation only:
arbitration, delivery composition, complete environment import and both
ordinary registry inputs remain open.

Offline paging/debug bank projection now emits the existing C++ state types
through `scripts/qemu_save_controls.py`. It shares CPU/version/PC validation
with the V6 bank adapter, retains saved controls and requires separate bindings
for unsaved DEBUGCTL, pending data causes and absent cached PDPTEs. PKRU/PKRS
omissions alone prove zero. The conversion reads no RAM and emits constant
initializers; runtime feature/admission rules keep their existing owner.
QEMU's selected KVM event-copy path does not preserve interrupt.shadow, so a
clear saved hflags bit does not recover STI/MOV-SS state. Scheduler/event
bindings, complete environment import and both ordinary inputs remain open.

An optional Q35 main-RAM consistency check now validates the complete supplied
map against selected captured MCH state and explicit unsaved machine-property
bindings. It rejects wrong original block offsets, split/gap errors, active
TSEG and PCI configuration windows, unknown reserved PCIEXBAR history and the
unsupported first MiB. Extended TSEG uses the bound machine property, not the
guest-writable query field. Checking reads one device and no RAM, with no new
per-read/decompiler work. This closes a chipset-consistency boundary only:
other overlays, binding provenance, SMM/legacy mappings, CPU permissions and
complete environment import remain open, as do both ordinary registry inputs.
See `scripts/qemu_save_q35.py` and `docs/qemu-save-snapshot.md`.

A static PDB-bound list walk of one matching capture inspected 136 processes
and 1,981 linked threads under explicit RAM bindings. The 48,050,176 bytes of
present stack pages contained no aligned target-range or query-return words.
Fourteen transition pages also had no candidates after checking the original
kernel's decoder, saved mask and PFN/PTE ownership. Another 148 pages were not
available through these observations. This does not certify stack unwinding,
unlinked threads or absence of an invocation; neither missing input is recovered.

Offline device evidence now uses exact migration name/instance selection in
`scripts/qemu_save_devices.py`. The save reader retains validated layouts and
offsets, decoding auxiliary fields only on request without rebuilding the RAM
index. PCI configuration bytes, chipset and interrupt-controller state remain
observations, not constructed device models. This also corrects `int32 le`:
QEMU means a less-than-or-equal restore check, with big-endian wire encoding,
not little-endian data. Independent fixtures cover the previous wrong value,
lazy reads, instance identity and unselected-section validation. This closes
device-state transport, not physical-topology interpretation, complete
environment import or the two uncaptured ordinary registry inputs. The tool
is separate from ordinary decompilation and generated instruction loops.

Offline physical observations now accept an explicit producer-supplied map in
`scripts/qemu_save_memory.py`. A sorted interval index reuses the original RAM
page index, preserving aliases and cross-region reads without copying guest
RAM. Holes, absent pages, overlapping mappings and malformed bindings fail.
Machine/block-size checks do not authenticate physical topology: the producer
must flatten chipset/device overlays for the captured address space. A Q35
low/high RAM split alone is not a complete map. This closes mapped read
transport, not topology recovery, CPU paging/permissions or mutable environment
import. Both ordinary registry inputs and target invocation capture remain
open. The adapter adds no ordinary-decompilation or instruction-loop work.

The offline save adapter now projects captured QEMU/KVM x64 register banks
into the existing V6 source declaration. Producer-bound CPU/APIC association,
exact captured PC, all GPR/vector bits, descriptor caches and independent NMI
masking are retained. Explicit arbitrary-effect choices remain separate from
captured data; missing mandatory fields fail. Raw pending/halted/control state
is retained in the environment evidence and is not automatically consumed.
This closes register-bank conversion only. No inspected CPU is paused at
either registry entry; the two ordinary inputs, physical RAM mappings, complete
environment import and invocation capture remain open. The adapter is a
separate file and adds no ordinary-decompilation or instruction-loop work.

Existing raw libvirt/QEMU saves can now be inspected offline through
`scripts/qemu_save_snapshot.py`. CPU/APIC fields and original RAM-block bytes
are available without restoring a guest; one bounded page index supports
subsequent reads. Repeated page records preserve the latest bytes, missing pages
fail, and an expected entry PC must match the capture. The inspected matching
kernel save is paused elsewhere, so it does not recover either ordinary
registry input. Physical mappings, complete V6 environment import, invocation capture
and external environment effects remain separate obligations. The independent
tool adds no work to source emission. See `docs/qemu-save-snapshot.md`.

The explicit-state route now has an original-instruction stack-observer
regression: a partial DWORD store preserves arbitrary upper bits, and an
observer reloads the slot pointer from a saved RDI cell. Both source routes
retain changes to either that pointer or its pointee across a bounded pause,
then cache the result only after the original RET. Static predicates cover
plain, paged and paged-debug call views with and without scheduling; the paged
operand/transfer model supplies no page-walk or debug-delivery proof. This is
validation of the explicit native input contract, with no product code or
runtime overhead added. It does not recover the two ordinary registry inputs
or establish initial capture and arbitrary external environment effects.

Pending original CALLs now have a separate selected-handler resume interface in
both V6 memory modes, with and without scheduling, when call-site pauses are
enabled. Those pauses prevent a near RET/fallthrough from executing CALL before
a privilege return is observed. A producer explicitly binds
the delivered handler context. Existing region instructions retain its original
RAM/register effects, and only an actual successful privilege return to the
pending CALL PC/SP permits retry; paged returns need attempted progress too.
The separate controller remembers a completed return across budgets/backing
stops, and a new CALL fault switches back to the new handler state. Existing
CALL/activation owners prevent double pushes and cache completion. Both routes
have static predicates over original nonpaged MOV/IRET/CALL/RET bodies and
independent paged boundary outcomes; no generated program or guest is executed.
Existing drivers and site-free/ordinary exports are unchanged. This closes the
selected-handler/pending-CALL composition gap, not the two ordinary registry
inputs, initial capture, return-cell/address-space lifetime or complete external
environment and arbitrary handler effects.

Durable relative jump-table replay now shares the initial exact finite-domain
proof when a conditional selector cannot be expressed as a mask transform.
The existing `x64cly_statemachine` execution regression recovers its complete
loop through native LLVM, HighC and LLVM C. The prior storage certificate only
sets a query ceiling; the closed current graph must prove every feasible value
again. Unknown reentry, unbounded states and incomplete evidence remain
rejections. This closes a withdrawn-control-flow defect, not automatic entry
state recovery or general Windows driver execution. The same-base request
controls establish unchanged output, not a speedup over IDA.

Checked entry and original-CALL views now compose with scheduled events in
both V6 memory modes. The same scheduler emits bounded CALL-site steps;
accepted events and faults retain a pending site, and only attempted successful
CALL begins the callee. Active resumes never push another return cell.
Scheduled pre-CALL handoffs precede instruction validation and polling after
scheduler entry checks. Existing argument/result owners retain context-only
slots and cached completion. Both C routes compile the full source and have
static value/controller predicates over original instruction bodies, declared
nonpaged fixture RAM and independent paged outcomes. No generated program or
guest is executed. Unscheduled and call-view-free drivers remain unchanged.
Nonpaged LLVM C event delivery now retains its producer-declared event object
pointer, closing the blocked-NMI value-proof gap. Only wholly contained constant
field accesses gain that fact; guest and undeclared argument addresses do not.
This closes scheduled call-view composition; it does not recover the two
ordinary registry inputs, capture initial state, prove return-cell lifetime
or implement complete external environment and handler effects.

Explicit function contexts now compose with IRQ/NMI scheduling in both the
nonpaged and paged V6 drivers. The shared near-RET owner charges completion
and emits the scheduler's shadow-expiry rule before returning; event delivery,
faults and backing stops retain the activation. Paged instruction-attempt and
event-acceptance progress stay distinct. Compile-time predicates retain the
actual generated instruction/controller bodies and separately model paged
boundary outcomes. No generated program, instruction executor or guest is run.
Disabled source is unchanged and additional generated checks are confined to
selected near returns. Scheduled scalar/call-site composition is described
above. Handler resumption, return-cell
lifetime, state capture, the two ordinary registry inputs and complete external
effects remain open; this closes the scheduled activation admission/composition
gap only.

Paged original-CALL bridges now reuse the faultable instruction owner and
start a callee only after an attempted successful CALL. Faults and backing
stops retain the pending site and the runtime's effects; the producer must
handle the boundary and restore the original CALL PC/SP before retry. Active
resumes cannot push a second return cell. Paged pre-CALL pauses use static
selected labels without additional per-instruction checks, and all stack
slots remain context-only. Both C routes have compile-time value/controller
proofs over the actual generated instructions. This closes the paged bridge
and handoff admission gap, not handler execution, initial state capture,
the two ordinary registry inputs or complete external environment effects.

Paged function-call views now admit register checks with every stack slot
retained in the original state. Both C routes reuse the existing activation,
result-cache and paged instruction owners, with no entry guest-memory read or
per-instruction check. Static value/composition proofs preserve arbitrary
incoming upper-DWORD bits through real generated MOV/XOR/RET bodies and model
fault/backing/resume outcomes separately. This removes the blanket paged-view
refusal; it does not recover the two ordinary registry inputs, capture native
state or qualify complete environment effects. Scalar stack checks still need
a separate observation contract.

Explicit function activations now compose with paged memory through
`neverd_x64_run_paged_function_v6`. The shared return-cell owner stops only after
an attempted successful original near RET; fault/backing/changed-code stops
retain the activation and the paged runtime's original budget/effect rules.
The producer must retain the same execution context and declared guest return
cell/address-space lifetime. This removes the host-addressable-RAM restriction
for that activation boundary, but supplies no initial snapshot or mapping
ownership proof. Paged scalar stack checks remain rejected because validation
reads would introduce extra page-table observations. The two ordinary registry-query
inputs, automatic state capture and complete environment effects remain open.
The inspected six-root registry selection now contains 3,526 modeled instructions
in either paged route, with no native refusals or unknown-value traps. The 41
legacy XORPS/MOVUPS/MOVDQU boundaries are owned by a separate SSE preflight and
the existing whole-instruction paged transaction. Both routes pass static
value/access proofs; complete generated exports compile at O0/O2. Runtime
cross-page and availability cases are compiled but must not be reported as
executed under the user's static-only restriction. This closes the selected
vector admission gap, not the two ordinary-C registry inputs, automatic state
capture or complete environment effects. Unaligned SSE #AC behavior requires
an explicit target profile when CPL3/AM/AC is active. Non-paged coverage remains
a different execution domain.

Explicit callers can now request `pause_call_sites` to stop before their bound
original CALLs and hand the existing state directly to the checked bridge.
Both drivers emit static stops only at selected sites; nested bridges and the
parent activation retain independent return cells. This closes the manual
pre-CALL positioning gap for state-driven callers. It does not reconstruct
entry state from ordinary C, infer environment effects or recover the two
registry-query scalar inputs. Those obligations remain open.

Explicit continuation LLVM C now retains bounded host-state object pointers.
The producer owns the complete state extent, and only wholly contained constant
loads/stores gain that object proof. LLVM C preserves existing constant inbounds
GEPs rooted at pointer parameters; guest addresses and named image/frame views
keep their numeric owner. Both C routes now pass compile-time proofs over the
actual original CALL/RET steps and switch-dispatch bridge, including return
cells, cleanup and arbitrary
register/result bits. The direct dispatcher retains separate controller/object
checks. This closes the LLVM C pointer/proof gap without recovering missing
ordinary inputs: the two registry-query stack-argument gaps, automatic state
capture and complete native environment effects still remain.

Optional original CALL-site bridges now connect an explicitly supplied
pre-CALL state to the checked native-context interfaces. Known scalars use
caller-side stack coordinates, context-only slots retain their original bytes,
and the actual CALL creates the return cell. Pending and active pauses resume
without replaying CALL or reconstructing a frame. This closes the manual
pre-CALL/entry-state handoff, not the two ordinary-C registry-query proofs:
full caller state and external effects remain required, and arbitrary ordinary
source does not automatically acquire that state. No new ordinary-query work
or per-instruction dispatch check is introduced.

Checked native-context call views can now keep individual register or stack
slots only in original state by declaring a null argument width. This permits
known scalar arguments after a missing ordinary argument without reading,
initializing or renumbering the retained slot. Both C routes share the same
wrappers and unchanged instruction drivers. It closes an explicit-interface
gap, not the two ordinary-C registry-query proofs: native state and environment
effects are still required, and ordinary/state composition is not automatic.

Identity-matched PDB section contributions now bound mixed read-only data
inside large executable segments. Native LLVM queries can retain scalar bytes,
relocated pointer fields and interior aliases without mirroring the entire
segment or guessing an individual object's size. This removes the mixed-data
mirror refusal encountered by the two registry roots; it does not recover their
ordinary-C stack inputs. OMAP/original-section translation, layout conflicts,
partial pointer storage and unresolved code targets still refuse this proof.
The interval index is built once with the existing PDB contributions; source
emission does not run a new analysis or scan the contribution list per query.

Direct native IR and CFG queries now use the existing function-preparation
boundary. Fresh queries no longer analyze the whole image before returning one
function, and restricted queries can switch entries without a prior decompile.
Prepared output and completed whole-image analysis remain authoritative. This
removes a research/navigation cost, not either registry-query input gap.

Optional `function_calls` now connect producer-declared Win64 scalar C views
to the explicit native context. Entry checks compare the requested parameters
with their original register/stack bytes; padding and private stack storage
are never initialized. Separate resume entries retain the activation and cache
the result only after its declared return cell completes. This is a checked
context interface, not recovery of the two ordinary registry-query inputs or
an inferred Windows API effect contract. Native environment coverage and
automatic ordinary/state composition remain separate obligations.

The opt-in V6 `function_context` interface now retains a caller-declared entry
return cell across continuation pauses and stops when a selected successful
near RET consumes it. Both C routes and dispatchers share the check; the
original stack supplies incoming bytes instead of guessed arguments. This
adds an explicit invocation boundary to state exports, not automatic ordinary
ABI recovery. The producer must own the return cell's lifetime and external
environment effects; arbitrary frame reuse or provider-executed completion
cannot be inferred from post-SP/PC. The two ordinary-C registry-query gaps
below remain open.

Exact private-word pointer transport now works in single-block, call-free Win64
source callees when the caller locates the borrow above the callee's private
frame and all non-stack accesses use that exact borrow. Reloads retain their
actual read/capture uses; aliased slots, partial overlaps, dead replacements,
frame escape and released storage stay conservative. The index is lazy and
shares the existing source-borrow budget. This removes the
leaf-spill false rejection, but the two registry-query stack-input gaps remain:
their native allocation chain includes cold verifier, tracing and indirect-call
paths. Neither a source spill annotation nor an inferred argument count proves
those paths unable to observe saved pointers or incoming stack bytes.

Selected native unwind steps now distinguish restoring a saved pointer from
reading its pointee. The inspected allocator-to-root chains use SP-based
unwind records and do not read the status slot's high DWORD. This conditional
fact starts with an already restored allocator context; it does not certify
context capture, the complete walker, verifier, or runtime callbacks. A
constructed symbolic observer can recover the status pointer from the actual
saved-register cell and distinguish two otherwise identical stacks by reading
that high DWORD. This is a counterexample to unconditional observer independence,
not evidence that such a callback is installed in either inspected VM.

The four inspected heap-interceptor sites also need a narrower description:
their index guards admit only the immutable zero table entry in the linked
image. They lead to CFG failure, not an arbitrary registered interceptor.
Retain the failure and crash effects; an invalid target does not authorize
deleting its branch. Dynamic trace targets and verifier effects remain separate
obligations. Offline absence of an extension, a prototype, or the selected
unwind footprint cannot supply their complete memory-effect contract.

The two ordinary-C stack-input gaps still remain in both routes. Automatic
parameter removal still requires a complete observer proof. Exposing native
state or choosing an explicit API effect contract changes the interface or
semantic domain; neither recovers those bytes from ordinary arguments.
Existing explicit-state exports are a separate capability, not evidence that
the ordinary parameters were recovered. Do not
replace the unknown bytes with zero or remove their initializer on the strength
of these partial unwind certificates. Keep these private symbolic receipts and
native listings outside the repository; these research checks add no work to
source emission.

Offline boot images, API-set schemas and recovered registry logs can narrow
import-binding candidates, but do not authenticate live verifier or tracing
state. Absence of a dynamic-trace extension does not exclude independent ETW
stack walking. Keep these conditional facts out of ordinary incoming-byte
elision until the remaining callback and unwind observations are proved.
Pre-load PDB name hints now share the full loader's RSDS age and trailing
resource-section rules, removing a static symbol-location obstacle without
changing either registry-query argument proof.

The public PE32 `xcpt4-msvc-x86-native-no-gs-o0.exe` filter regression now
checks the current display contract: signed local and constant filter values
remain visible even when native registration closure is deferred. An explicit
strict run of entry `0x401580` still exhausts the registration-state proof
budget and then refuses an unproved CALL return-slot observation. This is an
open native-reconstruction/performance gap, not a passing native C result.
Its callee-stack closure now fits the unchanged work bound: local queries reuse
the parent block index and completed results, and reject an irretrievably lost
entry-stack coordinate before recursive callee discovery. The later state
propagation and local-unwind obligations remain unresolved.

Bound plain-callee result queries now keep the current argument initialization
and scalar inputs through their return-cleanup proof, avoiding a second,
context-free traversal that could reject the same invocation. Only reached,
authenticated near returns with restored frames contribute. This closes the
input-dependent return-proof inconsistency, including the xcpt4 raise wrapper's
local frame query. It does not establish the enclosing helper's live runtime
bindings, callback effects or complete native reconstruction.
The enclosing private SEH state transfer now consumes that invocation's cleanup
and EAX together, and clears initialization for popped arguments. Authored
helpers with input-dependent zero/four-byte cleanup now pass without a
target-wide ABI. Private SEH proofs stop after an irreversible refusal; ordinary
analysis keeps its partial facts. A checked single-raise dispatch receipt now
closes the enclosing helper/counter cases; three pinned xcpt4 main closure
failures remain. Its earliest unproved ordinary call is the printf wrapper,
whose writable format and runtime effects need a separate contract.

Explicit local unwinds now use the current call's parent storage boundary,
excluding the suspended runtime arguments and return PC. This fixes an
original MSVC EH3 finally-only parent that never saved ESP and prevents stale
SavedESP from widening the callback's access. It does not prove the complete
xcpt4 main, asynchronous restoration or arbitrary runtime memory effects.

The incoming-stack summary now preserves address dependence through partial
register writes, whole-word transforms and SELECT alternatives. HighC also
retains the source storage and initializer when an indirect access reconstructs
or conditionally selects that address. Public original-instruction comparisons
cover both C routes, default/NoOpt and O0/O2 with UBSan. This fixes observed
argument elision and uninitialized C reads; it does not recover unknown VM
entry registers or authenticate a dynamic return owner.

Borrowed-frame read proofs now retain exact full-width incoming-pointer null
tests and AND/OR-self transport. The shared flag owner marks its generated
comparison zeroes as scalar, so actual x64 TEST/JZ guards work through both C
routes. Narrow, adjusted, captured or genuinely read pointers remain checked.
This closes the guarded private-store regression, not native allocator effects:
the selected ordinary-source qualification still has two outer stack-argument
gaps. Partial home writes and pointers preserved in native spills still need
their own complete observation proof.

Win64's shared call-input summary now recognizes unread narrow home spills,
so 1/2/4-byte saves no longer create unused positional parameters. Segmented
and ordered writes retain their inputs, and a returned incoming-area pointer
remains an observer. Variadic save areas still require complete words.
The summary also preserves one step per LowIR operation until compaction, so
ignored scalar/vector operations cannot redirect a spill edit to another read.
Both C routes execute the public no-argument caller/callee fixture at O0/O2, with an
original x64 oracle on Linux. This closes that input-summary gap; hidden VM
register state and arbitrary return-address ownership remain separate proofs.

Address-only imported runtime symbols now retain their import origin separately
from relocated data. LLVM C uses the existing format-specific runtime prototype
for their aliases, including headers and weak linkage. This closes the MinGW
whole-module Clang object-generation crash when a global initializer names
`__C_specific_handler` before an SEH function. Data objects with the same name
and unknown imports retain opaque aliases. O0/O2 object checks cover the reduced
case and the existing MinGW whole-module fixture; these checks do not establish
native regenerated exception execution or remove dynamic-stack proof failures.

The default shared MedIR path now cancels same-width arithmetic negation
pairs as well as complement pairs. Mixed operations, narrowing and new SSA
definitions remain barriers; exact code-address origins and observed flag
calculations survive. Public C execution checks compare signed-minimum and
narrowing cases with original x64 instructions. Portable value checks run on
every host, with Linux-only native flag execution identified separately in CI.
This is a local value simplification, not recovery of missing entry state or
proof of an arbitrary dynamic transfer's owner.

Use public fixtures and emitter tests as the durable contract. Private binary
analysis and comparison output belong outside the repository.

Unused scalar call formals now admit bounded nested source bodies. The shared
LLVM proof prepares up to four complete supports from leaves to callers;
HighC projects the same helper dependencies before removing outer formals.
Shared callees, original outgoing-slot aliases and cached queries retain their
results and memory effects. Observed missing inputs, recursive dependencies and
exhausted bounds retain the original view. The selected private queries remain
byte-identical; this does not recover their missing entry state, authenticate
arbitrary nested pointer observers or execute Windows services.
HighC also isolates these helpers from native debug declarations and frames at
their zero address marker. A conflicting 32-bit native declaration previously
truncated a 64-bit helper result. Real native address-zero declarations remain
usable, and entryless PE DLLs no longer acquire an implicit DLL-entry prototype.

An earlier ordinary source qualification reduced the former 56 missing
argument occurrences to **7 in each C route**, across four of the five roots.
Actual-body specialization removed 47 unused stack-formal occurrences in one
caller and two in another, without declaring their physical slots unobservable.
The second caller then had no missing ordinary argument. HighC keeps structured
callers and emits separate source helpers; LLVM C inlines the same admitted
bodies. The remaining occurrences at that stage were two registry-query stack
inputs, four device-property-query register inputs and one hibernation-adjustment
register input. Observed or escaping home storage, nested observers, complete Windows
execution and automatic ordinary/state composition remain open. Later source
repairs leave the two registry-query gaps recorded above. The seven- and
56-occurrence counts here describe earlier qualifications.

HighC integer call results now keep their lifted carrier in both expressions
and local declarations. Direct and indirect MedIR calls use the same result
type authority, including provisional expressions. A signed 32-bit API result
cannot acquire sign-filled upper bytes merely because C widens it; explicit
truncations and extensions
also survive conditions and returns. `NeverDSourceCallIntegerViewTests` compares
both C routes with independent bit oracles and original Linux x64 callers.
ARM64 machine fixtures and all four native architecture source models retain
separate coverage from native Windows ARM64 driver execution. This repairs
result transport, not unresolved VM inputs or ordinary entry interfaces.

The official SDK catalog now selects Direct3D 11/12, DXGI and D3DCompiler C
exports with their checked type closures on x86, x64 and ARM64. Both source
routes compile import-only callers, including twelve- and fourteen-argument
graphics calls, against the original SDK contracts. This extends API coverage;
COM vtable dispatch, Windows API execution and general VM entry-state recovery
remain separate obligations.

The ARM64 fourteen-argument SDK caller exposed an additional value-flow gap:
an LDR Q forwarding two eight-byte scalar stack slots was left as an
uninitialized frame read despite recovering the correct argument count.
The shared ABI owner now composes aligned wide loads from all covered slots
and seeds every overlapping mutable home. Both C routes have a value oracle
independent of the existing compiler-type checks. Native Windows ARM64
caller-context, cross-page memory and exclusive-instruction oracles have also
passed in the public comparison repository; native recovered-C API/driver-call
qualification is separate from those original-code observations and from
loading a kernel driver.

Win64 positional stack-input proofs now track original byte overwrites on every
path. Reusing a fully replaced slot after an opaque access no longer invents
an incoming argument dependency. Partial writes, earlier reads and unmatched
paths retain their dependencies; native argument positions remain unchanged.
Both C routes execute the public overwritten-slot fixture, including omitted
callees. HighC also preserves wide small immediates at unprototyped calls, where
default int promotion cannot initialize a complete stack word. This closes
that proof gap, not alias-dependent parameter holes or native kernel entry ABIs.

Incoming-stack summaries now reuse complete finite scalar covers for indexed
offsets. A bounded private load no longer turns an otherwise unused Win64
home spill into an argument read. Joins, clobbers, independent roots, budget
exhaustion and signed address overflow retain conservative results.
LLVM C also keeps fixed and indexed frame accesses in one object, including
analyst-named slots: separate scalar stores and indexed byte-array reads
previously produced different results from the original instructions.
Both routes pass independent native read/write comparisons across pipeline
optimization, names and O0/O2. At that stage the five ordinary roots had
56 unproved argument occurrences per route; this does not establish their
alias exclusions, residual call outputs or complete Windows execution.

ELF relocation immutability also requires a dynamic-loader contract and full
protected pages. An interpreterless static entry and a partial final RELRO page
retain runtime storage; the target's maximum base page governs the proof.
Independent native Linux x64 write/read fixtures reproduce both former constant
folds. x86/x64/ARM/ARM64 model checks cover page-crossing reads; native ARM page
configurations remain separate coverage.

For a shared C frame, compare the emitted offsets relative to entry SP,
not just the spelling of a leading gap. HighC and LLVM C can omit unused
call homes and independently verified saves, without changing physical
LLVM storage. Raw byte references, interior pointers and indexed accesses
must still designate the same bytes. See `Win64CallContract.FrameStorage*`
and `CDisplayFrameRecord.FrameStorage*`; a gap used by a raw address is
not evidence of wasted space.

## Open

Go code keeps Go's call register contract (`callRegisterContractOf`,
2026-11-19). A call from code the Go `pclntab` lists keeps only the stack and
frame pointers. A call to a runtime write barrier keeps the general-purpose
registers Go documents for it. On the 25 Go binaries of the corpus the change
removed 56,364 "no recovered semantics" placeholders, 33,418 "incoming
register" placeholders and 22 refused functions. The 528 other outputs stayed
byte-identical. Most of the gain is bogus System V argument registers and
parameters, which disappear once a Go callee's summary sees what its own calls
really clobber.

Still open, in order of yield:

1. Go's register arguments and multiple results. On x86-64 Go 1.18+, Go code
   now takes its integer arguments in Go's registers, in Go's order. A
   function's stack-growth path proves which ones it takes, and direct calls
   pass them so (2026-11-19). On the 14 such binaries of the corpus,
   placeholders fell 27-58% (611,966 -> 439,796 across all 25 Go binaries), and
   calls print `printstring(&str, 0x15)` and
   `mheap.alloc(&mheap_, npages, spanclass)`. Growth paths padded with `nop`
   and the runtime's argument-free growth routines then took them to 397,701.
   Leaving the stack-growth path out of MedIR (`elideGoStackGrowth`) took them
   to 384,412 and shrank Go outputs 4-9%. Keeping System V's vector-count
   rule off Go summaries, whose one-byte RAX read is a `bool` argument, took
   them to 378,526. Assembly whose summary reads a run of Go's argument
   registers (`goAssemblyTakesRegisterArguments`) took them to 374,902, and
   the corpus's 623 `runtime_memmove(0, 0, 0, n)` calls now pass
   `(to, from, n)`. Still open, in order of yield:
   - Go's stack ABI is modelled for images the loader proves use it
     (`GoModuleInfo::StackArguments`, Go 1.17 told apart by its R14
     prologues). Stack-only functions take stack parameters from the slot
     past the return address, and calls to them pass their arguments on the
     stack (`MedFunc::StackArgumentsOnly`). The seven old binaries fell
     9-82%, and the corpus fell 23%. Still open:
     - Growth elision for stack-ABI functions now runs where the growth
       block's only predecessor is the entry's check: the no-return list
       ended the false edges from `gopanic` and `throw` calls before it, and
       `runtime_makeslice(et, len, cap)` reads its parameters. A register
       whose incoming value no needed operation reads, as Go's nil check
       `testb al, (reg)` reads AL, no longer makes a function take register
       parameters (`runtime_mallocgc(size, typ, needzero)`).
     - A call's outgoing slot stored in an earlier block, as the compiler
       leaves `memequal`'s second argument from a previous call, is not
       found: the argument prints a placeholder.
     - A call to Go assembly whose record gives no size (`$0`) takes the
       words the callee reads (`futex`, `clone`, `onosstack`, Windows'
       `externalthreadhandler`); a block split off a function's interior has
       no record and keeps the platform's reading.
     - On Windows, a block inside a Go function is sometimes split off as a
       function of its own (`ensureSwept`'s 0x420515), and its call passes
       Win64 positions, which widens the enclosing function.
     - A run of some functions alone recovers stack-ABI calls as the whole
       image does; on a 40-function Go 1.16 sample, 16 of 23 bodies match the
       image's, up from 8. Still apart: parameter types the image's callers
       give, omitted callees whose recovery stops early (`gentraceback` 14
       words beside 10). In register-ABI images a run alone now summarizes
       the listed routines (`runtime_throw` 2 arguments, as in the image,
       beside 7); on a 40-function Go 1.18 sample 20 of 29 bodies match, up
       from 18. Still apart there: `spillArgs` (12 arguments beside 1),
       and ABI0 assembly callees (`madvise` 5 beside 9, `Syscall6` 7 beside
       13).
     - Results, which the callee stores past its arguments and the caller
       loads after the call.
     - arm64 frames of 4 KB and more (Go's `runtime.call4096` and up, which
       set the frame through X27) take one position-less parameter, or
       fifteen from `call65536` up, with the stack reading or without:
       `reflectcall`'s dispatch passes them a placeholder.
     - A WRAPPER frame's panic check (`reflectcall`'s `callNNN`) stores
       through a register with no definition in Go 1.15-1.26 alike.
     - Floating register-ABI results (amd64 X0-X14, arm64 F0-F15) are not
       modelled; integer results are on both targets (`modelGoCallResults`,
       `materializeGoCallResults`).
     - A narrow result a function hands back from a call it makes. Direct
       calls return each result as wide as their callers read it
       (`GoCallShape`), but the call a forwarding function returns from
       takes words, so its callee still returns the upper bytes a `setcc`
       leaves undefined. The width would follow the forwarder's own
       callers.
     - arm64 growth paths, which still wait on the register-ABI gate.
       The no-return list is open to the stack ABI.
     Bounds stubs are done. LowIR recognizes a stub once
     (`goRegisterStubArguments`), callers bind its registers before SSA, and
     `panicIndex` calls pass `(x, y)` on every platform. Go assembly with a
     register contract of its own (`memeqbody`, `aeshashbody`,
     `indexbytebody`) still takes the platform's positions.
   - Results. RAX, RBX, RCX and the rest after a call need
     `modelCallStructReturn` candidates, checked against the callee body.
   - Calls through function values and interfaces.
   - arm64 calls. A Go function's parameters now come from its spills
     (R0-R15), and exact parameters (`MedFunc::ExactRegisterParameters`) stop
     forwarded registers from widening them. Together these took arm64 Go 1.26
     down 55-60% and amd64 down 2-6%. A Go 1.21+ write barrier now takes no
     register parameter either (arm64 down another 11-15%), and arm64 byte
     spills (`strb`) name arguments too (another 22-29%). Still wide: callees
     without a recognized growth path, such as frameless leaves, frames over
     4 KiB, and functions that take a floating argument, whose spills are
     vector registers.
   - DWARF-typed signatures. Go's DWARF lists results among the parameters
     (`DW_AT_variable_parameter`), which made every Go function `void`. The
     loader now reads a register-ABI unit's results (`goReturnValue`): none
     is `void`, and one of one register is the return value. The C writer no
     longer prints a Go function a parameter for every register up to the
     last one read. On the Go 1.26 linux-amd64 binaries with DWARF,
     placeholders fell from 11,880 to 4,131, below the stripped build's
     4,301. Still open: results of several words, several results,
     parameter names and types (which need Go's register assignment by type),
     and assembly routines, whose DWARF lists no signature.
   - The patch route's native calling convention for Go functions.
   - Floating arguments X8-X14, which call summaries do not track.
2. Go's fixed registers. On register-ABI amd64 code, X15 reads as zero
   (`CallRegisterContract::GoInternal`). Still open:
   - R14 (and arm64's R28) needs a name for the current goroutine. Ordinary
     calls must not reuse the incoming value without evidence: runtime paths
     can install a different g.
   - A closure's context register (RDX, arm64 R26) should become a
     parameter. Its reads are "incoming register" placeholders once the
     growth path is gone, about 5% of what remains. A closure call
     (`callsThroughContext`) no longer counts it as a positional argument.
     Go code's stores of an incoming RBX or X19-X28 are no prologue saves.
     Together these took Go 1.18-1.22 amd64 down 15-21%.
3. Go 1.26 bounds failures call one `runtime.panicBounds`. The call site's
   `PCDATA_PanicBounds` entry names the registers or constants holding the
   index and the length (`internal/abi/bounds.go`), and the loader now reads
   it (`goBoundsFailureAt`). Calls pass that index and length on x86-64, and
   on arm64 through copies into X0 and X1. The error code (index or slice) is
   not printed.
   The earlier stub families (`panicIndex` with x in AX and y in CX, and
   others) pass their registers in the stub's order
   (`goRegisterStubArguments`).
4. A frame larger than 4 KiB reaches its growth path from two branches and
   keeps it. arm64 growth paths are left out only where the register ABI is
   modelled. Go's no-return runtime routines (`goRuntimeNeverReturns`) are
   listed under both ABIs. On the 25 Go binaries, the two together took "no
   recovered semantics" from 357,956 to about 305,600 and the refused
   functions from 28 to 24, with arm64 Go 1.26 down 8-40%. Opening the list
   to the stack ABI took the seven old binaries from 14,999 to 12,642.
5. A 1.21+ write barrier's buffer pointer in R11 or X25 reaches HighIR, but the
   C writer drops it because the stub's own signature is `void`.
6. `duffzero` and `duffcopy` need their own contracts (Go 1.18-1.25, up to 39
   calls per binary).
   Windows' callback table is done. `runtime.callbackasm1` returns past its
   caller, so each entry tail-calls it (`goCallReturnsPastCaller`), which
   took the stripped Windows binaries down about 70%. `indexbytebody` and
   `cmpbody` take their own register contracts and still read as System V
   (220 and 63 placeholders each).
7. Go code on targets other than x86-64 and AArch64 still keeps the platform
   contract.
8. Restricted PE loads skip the Go metadata.

Explicit continuation exports now include a separately bounded environment
driver. A caller-provided callback receives the complete boundary state and
can return another physical PC/stack for resumption. Invalid state and
instruction exhaustion remain final; declined and nonprogressing callbacks
consume their independent invocation budget. Both dispatch strategies and C
routes execute public complete-state/memory controls at O0/O2. This closes the
manual handoff-loop interface gap, not the implementation of Windows services,
ordinary parameter inference, or automatic ordinary/state conversion.

Guarded scalar index ranges now preserve the comparison/selected-value
relationship through machine-width wrapping, low-byte transport and
complementary masks. The stack proof and LLVM pointer projection share the
mask shape owner. Public regressions cover all native architectures/formats
and conservative refusals. A private Windows snapshot comparison executes one
complete calculation function and its original security-cookie callee through
both C routes at O0/O2 over nine input cases. This establishes that bounded
function comparison, not complete execution of the five remaining roots.
Their 56 ordinary argument occurrences and automatic ordinary/state composition
remain open; range facts alone do not exclude GS/callee or alias observers.

Explicit machine-region C now accepts authenticated entry-object exclusions through a shared entry guard. Both C routes check whole-range nonwrapping and frame separation before guest/state/tape effects; object aliases and equal roots with disjoint ranges remain valid. Owned execution tests cover all four state layouts, optional alignment, full-width endpoints and exact wrapper budgets. This closes the source-contract gap; ordinary ABI inference, accessibility and other caller memory premises remain separate.

LLVMC's late conditional fold now requires its body to follow the current
block in LLVM layout. An earlier body may already have inlined an exit;
duplicating only its branch could emit a goto without that exit's label.
Owned execution regressions cover both layouts, reversed arms, shared and
separate returns, both type projection modes and O0/O2 with UBSan. This closes
that control-flow ownership gap; it does not establish an ordinary ABI for
arbitrary recovered machine-state regions.

HighC's Win64 saved-parameter aliases now stop at every new SSA definition,
including register COPYs, PHIs and conditional call clobbers. A version-zero
local or PHI definition is not an entry argument. Native/source execution tests
cover 32/64-bit call-result replacements through a branch join, selected and omitted
callees, both C routes, source optimization on/off, and O0/O2 with UBSan.
This preserves returned status values; it does not prove unused stack arguments
or a physical kernel continuation's ordinary ABI.

The runtime RDMSR recovery bridge now requires the strict lifter's Complete
undefined-output audit, consistently with the other canonical runtime reads.
The obsolete Missing-only check rejected valid supervisor reads. Every sample
remains an independent environment input under the declared kernel/nonfaulting
profile; forged coverage grades and unknown address origins stay rejected.

The x64 kernel call table now includes the 107 additional bundled DDK native
service declarations whose parameter widths agree with the bundled native
headers. Reverse inventory tests require exact arity and width coverage.
`ZwFlushInstructionCache` remains excluded because the DDK declares its length
as `ULONG` while the native headers declare `SIZE_T`. Ordinary wrappers use
these fixed service contracts to bound incidental dispatcher register reads.
Caller execution checks cover narrow register inputs, stack arguments and empty
signatures through both C routes at O0/O2. A generic exported routine's actual
body reads beyond a user prototype remain observable.

Explicit state C and its exact byte/state manifest are now available through `neverd decompile --x64-continuation` and `neverd_x64_continuation_source_v1`. The bounded driver stops for environment-owned calls and exits; this does not establish an ordinary kernel function ABI. See [the invocation contract](../../../../docs/x64-continuation-source.md).

The explicit `follow_internal_calls` option composes selected CALL/RET targets
through the actual physical PC and stack bytes. Changed returns, replacement
stacks and indirect recursion retain their effects without a host call stack.
External transfers and all context transitions remain stopping boundaries.
This closes the dispatch-composition gap; proving alias-dependent ordinary
parameters and running complete kernel entries in their live environment remain
separate obligations.

Special state regions now optionally discover direct callees with bounded
`callee_depth`, deduplicating bodies and original instructions. `dispatch:
"direct"` links adjacent selected steps only after checking the actual PC;
callbacks, changed stacks, arbitrary argument bytes and native/context exits
retain their effects. The implementation is isolated in `X64SpecialRegions`.
Public tests compare both drivers and execute original native caller/callee
bytes with an untouched argument slot and an observing mutation. This extends
the usable explicit-state path; conditional ordinary-call effects and automatic
mixing of ordinary C with state regions remain open.

Manifest schema 2 names entry-region selection facts `lowir_*` and records
`ordinary_source_validation: "not-run"`. Selection defers MedIR; an accepted
LowIR region may still fail ordinary call/return or ABI validation. Do not use
its disposition to claim that ordinary source recovery succeeded.

The explicit state route now admits audited legacy XMM XOR, register MOVD/MOVQ,
byte-lane shifts, 16/32/64-bit register products, MOVHLPS/MOVLHPS, scalar
exchanges and locked updates. Complete
state/memory execution checks cover both C routes, arbitrary arithmetic flags,
preserved upper vector lanes and negative bit-string indices. LOCK BTS/BTR/BTC
retain one ordered transaction and its old-bit result instead of an unlocked
load/store pair. Unknown encodings and environments retain explicit boundaries.
LLVM C absolute guest stores use an integer address carrier so host object-size
inference does not invent a zero-sized object at a high-half machine address.
The seven remaining arithmetic/vector sites in the bounded five-root callee
selection now have complete audits. Both routes model all 9,900 selected
instructions across 86 regions; the seven original sites also match CPL0 KVM
execution at O0/O2. Zero native requests in this selection does not prove that
external calls, incomplete CFGs or complete Windows entries execute correctly.
The five ordinary callers contained 56 unproved argument occurrences at that stage.

Opt-in direct-JMP discovery now extends that bounded selection to 10,317
instructions in 88 regions, retaining all previous instruction bytes and zero
native requests in both routes. Its 20 alignment preconditions now refuse
before state, RAM or budget effects instead of trapping the source caller.
Those 20 original sites match 5,120 native CPL0 executions through both routes
at O0/O2, plus 10,240 unchanged-state refusals for unaligned and inaccessible
addresses. Both complete translations compile at O0/O2 within the existing
five-minute per-translation bound.
Public regressions cover physical jump/call depth, cycles, sparse conditional
stack observers and segmented alignment. Two additional private selected-call
experiments compare 31,840 original instruction executions over 115 distinct
PCs and 640 paths with both C routes at O0/O2. External services use explicit
controlled native test callbacks; these results do not implement the Windows
services or prove complete live kernel execution. That experiment retained the
56 ordinary occurrences. Automatic ordinary/state interface composition stays open.

Explicit x64 kernel continuation source carries GPRs, flags, vector bytes,
segment bases, the physical stack and native-boundary requests. Its V4 layout
adds CR2 with all other banks preserved. Explicit opt-ins bind segment-base
MSRs to the same live FS/GS cells and retain native speculation-control MSR
writes and descriptor queries; public CPL0 KVM fixtures execute both C routes.
A native CR3 binding preserves real mapping changes and repeated-write TLB
invalidation. V5 records SYSRETQ's complete return RIP, flags, STAR-derived
selectors and hidden CS/SS caches; it exits before user execution. Native
instruction comparisons cover 585 return inputs through both C routes at O0/O2.
V6 adds successful 64-bit IRETQ and CPL0 INT3 transitions with live descriptor tables, IST selection, segment invalidation and NMI state. Both C routes match native instructions, including descriptor/frame aliases and read-only accessed descriptors. Fault delivery, compatibility returns and ordinary kernel entry ABI recovery remain open.
V5/V6 RDMSR/WRMSR now share SYSRET's live STAR cell. Writes preserve the
portable zero-reserved-low-half domain; unbound selectors and invalid writes
refuse before effects. Public CPL0 read/write and return comparisons cover
both C routes, including mixed segment and native speculation bindings.
This closes state transport through that MSR, not ordinary service-wrapper
ABI recovery or full kernel execution.
Native x64 LOCK AND/OR/XOR now retain one ordered memory transaction and its defined flags in both C routes. This restores callee summaries previously lost at these instructions; it does not supply an ordinary ABI for physical kernel continuations.
Native timestamp and PREFETCHW bindings are also explicit opt-ins. Its V3 SMAP profile adds a live AC bit and audited STAC/CLAC transitions under an explicit
nonfaulting supervisor domain. Earlier profiles retain their AC restriction.
Source execution checks compare the complete state, including refusal paths;
refinement checks require final AC equality even without a return-value
observer. This interface still requires a native environment for unsupported
system effects. Ordinary source recovery still needs a proof connecting a
service selector and its physical transfer frame to a source call contract;
the shared dispatcher's union of machine-register reads cannot provide it.

LLVM function-name disambiguation also reserves generated address suffixes.
A real symbol using that suffix cannot absorb another function's body or
redirect its callers. Chained collisions and reversed input order preserve
each body's return value and call target across all four native architectures,
all three native formats, and serial or sharded emission.

Neutral immediate locked logic now keeps one ordered read-modify-write and
its defined logical flags across both C routes. HighC retains explicit atomic
result types when rendering signed comparisons. Public execution regressions
cover all scalar widths, formats, offsets and optimization levels; this does
not supply missing entry-frame state or a general model for MMIO or concurrency. Other x64 locked logical operands
use the separately audited native intrinsic contract.

LLVM C compare-exchange now retains the old value, success flag and memory
effect at the original instruction position. Native 8/16/32/64-bit integers
and ordinary pointers retain weak/strong, volatile and memory-order semantics,
as does a 128-bit pair (AArch64 CASP, x86-64 LOCK CMPXCHG16B) where C has a
native 128-bit integer; other unrepresentable width, alignment, address-space,
synchronization-scope and ordering contracts fail explicitly. The intrinsic
semantic suite executes both outcomes, unused results and observers that
overwrite the cell at O0/O2, with a separate translation unit for the scalar
oracle, and both outcomes of every CASP ordering with either half deciding the
comparison. Frame-address operands and pointer snapshots have dedicated
controls.

x87 context propagation retains a definite nested use across unresolved or
recursive sibling calls. Complete-function cache admission uses the same
requirement, and both call orders have public cross-format regressions.
This repairs context transport; it does not resolve a VM's incoming register
bank, dynamic dispatch target or return-address ownership.
Signature-only Win64 wrappers now avoid proving unused descendant x87 context
transport. Local observers, other ABIs and actual definitions keep their normal
state contracts. LLVM C's narrow-bit projection also follows 80/128-bit
producers, retaining demanded unknowns while removing unobserved enclosing
register fragments; FILD and sign-state NoOpt regressions cover that boundary.

Shared MedIR flag folding preserves both subtraction operands even when they
are equal. Treating `A-A` as `A-0` changes branch results and invents incoming
register dependencies. `NeverDSelfCompareFlagTests` compares original machine
code against lifted code, HighC and LLVMC on x86, x64, ARM32 and AArch64;
logical tests and shifted operands remain input-dependent controls. This does
not resolve genuine hidden machine-state inputs at VM continuation boundaries.
The same SSA identity rule now serves compound-condition rewriting and direct
boolean flag propagation. Unknown operands disappear only when the result is
independent of their bits; unspecified occurrences stay distinct.

MedIR constant and copy propagation retain computed indirect-call targets as
SSA values: a legacy literal target denotes pointer storage, so substituting
its bits would invent a load from code. Both propagation sites share the operand
rule. Cross-format x86/ARM conversion and x64/ARM64 source regressions cover
value calls, with literal slots and ordinary arguments retained as controls.
This does not supply missing caller state or prove a dynamic target constant.

Runtime immutability belongs to the shared loader protection query. Section
names alone cannot fold writable data or grant a function-pointer fact;
relocation classification and LLVM materialization use the same mapping proof.
Public read/write functions exercise both C routes across x64/ARM64 and the
three native containers, while real ELF relro/norelro links retain the contrast.
This does not infer a runtime initializer or missing VM memory state.

Affine register-call targets share the reaching-value proof before entry-read
summaries and SSA. This preserves untouched forwarding inputs through selected
function and whole-module source projection. A bounded, unique direct-
predecessor chain extends this to cross-block targets; alternate entries,
merges, cycles, exception paths and malformed boundaries stop inheritance.
This still cannot manufacture hidden caller state.

LLVM C definitions and calls now share their pointer-type projection, including
object pointers, callbacks and typedefs. Materialized member loads use the same
carrier conversion as inlined reads. CRT header reuse keeps layout assertions,
so different MSVCRT/UCRT definitions cannot silently substitute one another.
Public source execution and the complete MinGW toy own qualification; native
Windows kernel and ARM64 execution remain separate evidence requirements.

Inferred x64/AArch64 wrapper parameters now retain pointer roles from admitted
fixed scalar import declarations in both C routes, including explicit call
operands on independent register-bank ABIs. The shared COPY/PHI proof excludes
scalar conflicts, truncated inputs and call-clobbered version-zero values;
independent narrow register writes do not invalidate earlier full-width inputs.
Explicit entry declarations still win. Compatible admitted object-pointee
declarations now survive the same use graph, including named records, scalar
pointees and pointer indirection. Conflicting nominal tags, typedef identities,
scalar uses and unsupported pointee graphs retain their generic pointer or
integer carrier. Both C routes and native source-hint inference consume that
one result; this is a source candidate, not an original-prototype or storage
extent proof. Portable declaration qualifiers, function-pointer signatures,
omitted-callee and recursive wrapper propagation, missing runtime state and
native Windows execution remain separate work. Already selected local bodies
now propagate compatible pointees through acyclic call chains using the same
whole-value proof. Register-ordered calls require an exact parameter-order
match; conflicting and unsupported uses remain conservative. Each relevant
body is analyzed once, in weighted parallel waves, without additional lifting.
Forward-only ARM64 parameters keep their distinct incoming slots even without
SSA ids; LLVMC refreshes newly recovered parameter carriers through the type
owner without resetting its settled return contract.

Local MedIR address inference and direct-caller pointer propagation now share
the actual entry-value check. First definitions and call clobbers can have SSA
version zero; they must not retype an unrelated incoming register or propagate
that false pointer to outer callers. Cross-architecture controls retain entry
self-copies and independent narrow writes. This fixes type contamination,
without resolving a VM's incoming register bank. Local and forwarded pointer
carriers also retain four-byte x86/ARM32 widths instead of the type factory's
default eight bytes.

Incoming x86/x64 stack-argument recovery now consults the shared physical CALL
write proof before replacing loads with parameters. Instruction-owned FP memory
reads participate in that proof too. Known local return-PC stores remain
materialized, while a CALL that overwrites an incoming argument retains the
ordinary-source refusal instead of returning its stale entry value. This closes
an ABI-recovery ordering bug; it does not authorize arbitrary incoming-frame
writes or supply missing kernel continuation state.

Captured HFA callees retain their checked source record signature, matching
argument reassembly and result unpacking. The saved function pointer remains
the call target, including when the current import slot can no longer name it.

Whole-image audits must reconcile the detector's final catalog with the input
inventory and retain every failure record. A loader boundary guess refuted by
completed discovery is different from a real function rejected by lifting;
stated symbols and user identities cannot be removed by that reconciliation.
COFF instruction-content flags and page execute permissions are separate.
Full source emission is not proof of executable kernel reconstruction.
Discovery and CFG recovery now share no-return evidence for loaded targets.
A loader import binding or a unique immutable relocated code pointer can
transfer its target's fact; writable, conflicting and user-overridden pointers
do not acquire it. Public fixtures cover both C routes and their continuations.

Mapped LLVM C pages now leave EH tokens without a storage extent instead of
querying DataLayout for an unsized type. The same public exception fixture
checks mapped/unmapped source identity and executes both continuations. SEH
units include their platform declarations, name filter callees and retain
implicit exception-code assignments without colliding with header macros.

Debug-named callback storage remains a loaded target unless loader import
evidence binds its identity. Switching the slot at runtime is covered on
COFF and ELF. HighC call results use only an admitted declaration, including
header-owned record argument adapters; a rejected debug prototype cannot
silently change an integer carrier into a pointer result.
Function-address expressions now resolve their final allocated identifier.
Reconstructed data steps aside from an external function's linker label, and
LLVM C declarations retain the same recovered symbol used for name allocation.
Direct calls, mutable callback slots and address-taking execute against one
external provider even when their source spellings collide.
Deferred unknown copies also preserve a declared void call as an effect and
clear the destination availability. Both source routes execute the call once;
an overwritten result becomes known, while reading an unavailable result
retains the explicit guard.

LLVM C prefetch rendering now checks the full owned assembly contract and
retains computed memory operands and FS/GS overrides. All six hint forms
assemble at O0/O2; baseline read hints execute, while write hints and segment
forms do not assume host features or segment bases. Altered constraints,
dialect, effects, stack alignment and address width remain refused.

CLAC/STAC, XEND and CLZERO now share the validated system-instruction contract in
HighC, native LLVM and LLVMC. Their ordered effects survive unused results and
source optimization; scalar emulation cannot silently claim completion.
Instruction IDs remain unchanged, and native RTM code generation enables its
required feature. The architectural returns — far, interrupt and syscall
returns — now have the terminal state-transfer source boundary described below.
XBEGIN rel32 lifts as a two-exit instruction: the `_xbegin()` status, EAX
written only on abort, and a branch to the encoded fallback, which keeps the
original abort continuation and checkpoint in both C routes. The 16-bit form
truncates its fallback and RSM stay refused.
CLZERO's implicit address no longer depends on Capstone exposing a register
operand. Address width, FS/GS offsets, unchanged flags and native cache-line
effects remain explicit; generated code does not replace the instruction with
an eager fixed-size clear. Native cache-line writes on CLZERO-capable hardware
remain a separate qualification from fault and register-transport checks.

x86 COFF LLVM C now reconstructs proved EH3/EH4 cleanup and filter scopes.
Filter expressions use source-only helpers with explicit captured storage and
the signed 32-bit disposition, independently of the parent's return ABI.
Shared filter writes and exception-pointer setup survive outlining; disjoint
protected ranges keep intervening code outside `__try`. Normal cleanup calls
and local unwinds retain their cleanup order. The 84 public x86 corpus images
export 480 structured SEH functions. Uniform shared tails have one CFG copy
per proven incoming scope, including cycles, quiet bridges and scope resets.
EH3/EH4 negative sentinels share one no-scope state, including quiet cleanup
entries. The remaining 242 retain explicit refusal notes for
unproved scope state, ambiguous ownership, unowned cleanup calls
or non-closed cleanup paths. Source helper execution and Windows object
compilation do not qualify native Windows exception dispatch or resumption.
Some newly complete modules can now enter LLVM optimization. If its candidate
violates the strict exception contract, the source route promotes the retained
input and preserves the rejection diagnostic without relaxing native validation.

Both C routes now adapt recovered machine arguments to the header's target
`va_list` ABI. A shared C-backend owner handles pointer, AAPCS32 one-pointer
record and AAPCS64 indirect-record transport in both directions. Actual
`va_start` forwarders and runtime-table carrier declarations keep their own
contracts. Cross-compilation covers fourteen target/format combinations;
host execution checks integer, floating, string and overflow-stack arguments.
This also closes the MinGW whole-module LLVM C `vfprintf` compile failure.

Large LLVM source functions no longer retain redundant entry stores on private
SSA temporaries whose single later definition dominates every read. The proof
runs after exception edges are installed; bypasses, loop-first reads, ordering
and escapes keep their unknown seeds. Public raw-IR regression checks protect
this promotion cost without changing a function's timeout or skipping output.

The source routes now preserve original-image byte-storage identity, finite
bit projections, native byte shuffles and SHA-256 vector operations. Split SEH
scopes no longer depend on LLVM block order. Unsupported scope arrangements
return an emission error instead of aborting the process. Independent SEH
entries can retain an explicitly unknown runtime stack in source LLVM, as
HighC already did; this does not recover that stack or authorize native output.
Bounded callee register summaries repair stack-probe frame proofs. Replaced-PC
tail calls and closed recursive internal-call groups have separate checked
return-slot proofs. Arbitrary changed-stack returns remain outside them.
Own-interior call proofs keep the x64 stack pointer across ordinary calls, end a
path at a direct tail call into a callee proved never to return, and treat a
call inside another function's unwind record, reached through a jump into that
body, as interior to that record. No-return screens skip returns that only a
terminator or a known no-return call precedes and no branch targets; far and
interrupt returns no longer count as returns to the caller. Entry-stack offset
proofs follow long copy/displacement chains without a depth limit, and CALL
return-slot observations accept an upper bound below a dynamic allocation in a
loop. A live-frame jump through a dispatch thunk and a computed jump into an
unrolled copy remain refused.

x86 architectural returns now lift to a terminal, non-returning state-transfer
intrinsic that names every cell the transfer reads. Far and interrupt returns
(RETF/RETFQ, IRET/IRETD/IRETQ) name the stack frame — CS:IP, plus FLAGS and, for
64-bit IRET, SS:RSP; the syscall returns SYSRET/SYSRETQ and SYSEXIT/SYSEXITQ
name their transfer registers — RCX:R11 and RDX:RCX. Both C routes print
`neverd_far_return`/`neverd_interrupt_return`/`neverd_syscall_return`/
`neverd_sysenter_return` and the shared no-return termination contract ends the
block; the intrinsic grants no source ABI or memory contract and reconstructs
no privilege, segment or flag change. An ordinary C return, a bare `iret`
assembly statement, or an opaque call with only a stack-pointer operand still
loses that observable machine state and stays rejected. RSM (whole-processor
restore from SMRAM) has no such named target and keeps the explicit refusal in
permissive decoding and both source routes; old RSM IR cannot bypass it through
direct emission. Native
reconstruction of the architectural returns remains a
separate contract this source boundary does not grant.
Known fixed argument positions now
survive an interior stack-setup gap, including selected LLVMC recovery; missing
values remain explicit rather than becoming zero.

Complete original Win64 CFGs now prove unused positional stack slots through
branches and stable loops, with matching original edges, joined stack offsets
and conservative flag taint. Both C routes and SDK replay reuse the proof.
Partial temporary-address reads retain taint, and partial writes cannot preserve
an old exact pointer. Physical GPR aliases now carry exact affine frame offsets
across agreeing joins and stable loops. Byte taint survives partial definitions
and lost coordinates, and every alias needs explicit destruction before return.
Bound native unread receipts admit an alias across a call; possible clobbers
lose its coordinate without proving destruction. Stores, arbitrary pointers,
nested opaque effects and stack-pointer escapes still prevent a complete
unused-slot proof. The public Win64 fixture executes direct and GPR-addressed
straight-line, branching and looping bodies against their original machine code.
Exact image-data reads now cross this proof through instruction-local full-width
copies and checked scalar offsets. Both spill overwrite and stack-input proofs
share complete mapped-object ownership checks. Mutable image reads remain live
in both C routes and match their original instructions; equal scalars, loaded
pointers, stale/partial addresses, stores and ordered/segment accesses cannot
supply this evidence. General pointer borrows and opaque nested-call effects
remain open.

Unknown incoming stack-pointer
escapes still prevent a complete stack-argument bound: do not cap calls
by a private routine's name or treat a sparse outgoing slot as proof that
later arguments are absent.

Untyped wide integer call arguments retain their complete carrier, including
small nonnegative constants. HighC keeps image strings and pointer-width
address expressions in their pointer representation. Call-argument regressions
must parse nested casts rather than stopping at the first closing parenthesis.

Windows provider declarations now include NDIS, filter manager, NETIO,
storage, USB and HID APIs, with explicit x86/x64 layout and SDK HighC/LLVMC
coverage. User libraries include more networking, security and device APIs.
Independent official providers now also cover NMR/WSK, Kernel Streaming,
storage class, TDI, VideoPort, ATA, battery, HID port, SmartCard, ETW, PathCch,
WinRT strings, RPC proxy, credentials, device queries, application model,
property variants, performance data and biometrics. The compiler ABI probe
checks representative functions across x86/x64/ARM64; the source-call probe
checks ETW callbacks, paths and strings through both C routes. Callback
conversion now shares the declaration's portable spelling and preserves
borrowed record identities without reconstructing recursive layouts.
Nested x86 callbacks with explicit `__cdecl`/`__stdcall` retain their source
qualifiers through the same admitted declaration and call conversion.
LLVMC definition and call bridges also retain source pointer aliases when
parameter recovery already produced LLVM pointers. The module's default
address-space width must match the declaration; a narrower source pointer
cannot supply that alias.
Name-only Windows `swprintf`/`vswprintf` forwarding remains unavailable because
legacy/kernel and ISO declarations differ; selected prototypes retain their
own signatures.
An export inventory is only a coverage audit; undocumented and ordinal-only
exports still require authenticated declarations. The retained Microsoft
SDK/WDK input supplies x86/x64/ARM64 declarations; the older MinGW DDK input
alone has no ARM64 kernel headers. Input availability is not full ABI coverage.
Runtime Windows kernel type joins now associate official opaque executive
pointer aliases with complete program PDB records when their kernel prefix
matches at offset zero. Both C routes recover the executive members through
the same local types. Existing aliases and incomplete or mismatched records
remain unchanged. WDK/kernel version conflicts stay visible as opaque records;
they do not authorize importing an incompatible layout.

The shared call-read summary excludes register copies proved overwritten before
observation, including CPUID scratch exchanges. Calls, exits, partial writes
and exceptional edges keep their incoming evidence. A VM entry that stores
registers into an escaping machine-state frame can still have genuine inputs
unknown after earlier calls; never erase those inputs or replace them with zero.
Scalar call-exit constants also survive unique predecessor blocks, conditional
arms and contiguous fallthroughs. The bounded pass evaluates each block once,
resets inherited facts at joins and the ordinary entry, and requires agreement
at every return. Public x64 COFF/ELF/Mach-O cases compare both C routes with the
original machine instructions. This does not recover conditional image
addresses, dynamic callee registers or an escaping VM's entry state.
Source stack preparation now also discards post-entry scalar spills proved
overwritten before observation. Explicit x86 flags transfers remain emitted;
their frame loads/stores are already separate operations. Unread scratch
restores require a register overwrite before a later call, a checked absence of
callee input observations, or a normal exit;
ABI-preserved/result registers, PHIs and implicit clobber readers keep their
values. This bounded shared proof removes avoidable HighC/LLVMC traps but does
not recover escaping VM state or authorize a dynamic code-address fallback.
The proof now revisits secondary integer restores after source return recovery.
The shared exit-register query preserves provisional results in the early pass
and explicit scalar/register-pair results in the settled pass. Both C routes
are checked against original x64 instructions after an opaque frame-pointer
borrow and complete later slot overwrite; returning the restored value still
requires its real definition. This closes an unnecessary source trap, not
general entry-state reconstruction or native Windows driver execution.
Win64 now reuses the settled call-input worker batch for this late proof.
Other 64-bit source ABIs retain their weighted batch. This avoids a separate
SDK coordinator without changing the physical overwrite receipts.
Single-reader temporary COPY chains now share that same budget and proof.
Their terminal register still needs the existing implicit-observation checks;
a temporary copy cannot hide an earlier physical register definition. Both C
routes execute the complete later frame write after discarding this transport.
The separate call-input proof does not mistake an inferred argument list or a
nested may-write for absence of an observation. It fixes a HighC scratch-save
trap that LLVMC's later cleanup already removed; both routes execute the public
preserving-callee case. Opaque calls and unmodeled entry observers retain state.
Pure POPCOUNT steps used to compute x86 parity no longer prevent an otherwise
complete explicit scratch overwrite proof; trapping operations still do.
Physical CALL return-slot writes are materialized only when their exact
entry-relative slots lie in the bounded reconstructed frame. The original
instruction supplies its complete return word; partial later writes retain
its other bytes. Existing private scalar spills may also request that write
when their released slots overlap it, even without a later load of the new PC.
This removes a false unavailable scratch read in both source routes; an earlier
read, escaping VM state or an unproved callee observation still retains its
input. Indirect call operands keep their existing storage/value identities.
Planning is transactional, and validation rechecks the current
bytes, stack coordinate and immediately preceding store. This supplies no
relocated code identity or callee-preservation proof. Unrepresented writes
retain the shared deferred observation check after call and return recovery;
unknown stack positions, unresolved aliases and observed stale bytes remain
refused. Physical stack switches still require the explicit continuation ABI.
The shared stack-address owner also recognizes canonical zero-extended
32-bit memory-address containers. This closes the i386 observation gap without
treating truncated 64-bit pointers or wider incoming registers as frame roots.
Fresh x64 COFF conversion now consumes the uninterrupted normal-return bound
of a completely byte-authenticated descending page probe. The fact belongs to
the subsequent same-block RAX allocation and is invalidated by register writes
and competing control flow. The MinGW `__pformat_xint.isra.0` omission is covered
by this proof; names alone and altered probe bodies still provide no bound.
Its dynamic source storage also retains the Win64 outgoing home area, with
checked size addition shared through the ABI layout. Native exception recovery
and aliases with independently represented fixed objects need separate proof.
Both spill proofs share a checked private-frame extent predicate: extreme
positive offsets cannot wrap into frame storage or Windows home slots.
Post-recovery Win64 scalar borrows now have a shared complete-use proof over
bounded direct call chains.
The read intervals also retain their operation positions, so a partial overwrite
before every borrow or local read can remove an older spill without erasing its
unwritten neighbors. Dead or omitted stores do not kill bytes. Omitted callee
body requests include positive incoming-home addresses through the same checked
private extent owner. Direct scalar-register chains compose complete byte-read
intervals, including in omitted memo bodies with bound native operands. Every
level checks its own call home area and implicit GPR inputs; recursive and stale
bindings refuse the proof. Physical machine-state captures still need separate
evidence; the public bounded-chain tests do not close those original gaps.
The proof now lives in `lib/ir/med/pass/MedFrameBorrowReads.h`. Calls with
additional scalar stack arguments retain their complete outgoing read extent.
Omitted bodies recover those operands with the existing ABI reaching-store
owner under the shared borrow budget; recovered `Param` values still count as
reads of their original incoming slots. Missing stores, wider physical reads,
stack-passed pointers and hidden-register readers remain refusal boundaries.
`SourceFrameBorrows.ScalarStackArgumentsKeepTheirPhysicalReadExtent` and
`Win64CallContract.ScalarStackCallKeepsBorrowedReadExtent` cover this extension,
including both C routes, selected/omitted bodies and original x64 execution.
The five private ordinary roots retained four unknown argument occurrences per
route after validated source-body specialization removed 49 unused formal
operands and a complete fill-loop return proof recovered three RCX values.
`X86/X64FillReturn.cpp` authenticates the entire scalar/SSE body and retains the
original call, memory writes and fault behavior. Its occurrence-bound result
expression is shared by both source routes and SDK replay; it does not infer
scratch results from an ABI or a function name. Public static controls mutate
every instruction byte; isolated instruction stepping covers 12,624 synthetic
cases without executing a sample or RET. Two partial-stack initializers and
two general post-call register values were still unresolved at that stage.
The unread-register repair recorded above recovered the post-call values.
The source-only helpers do not erase physical aliases or establish complete
Windows execution.
Their admission now belongs to the existing optimized source-module cache:
HighC and LLVM C share the proof, helper HighIR is lazy, and temporary helper
preparation is released after projection. Native and unoptimized queries keep
their separate contracts.
Only unread private bytes can lose their stores; negative offsets, implicit
register inputs and source call home areas retain observations. SSA version
zero alone is not an incoming register. Recursive or indirect callees, incoming
pointer stack parameters and opaque external effects remain unsupported by this
proof. GS/EH observers retain the physical frame; ordinary unwind metadata
without such an observer is admitted. The ntos `StDmpSinglePageAdd` gap
therefore still requires broader authenticated
pointer effects and per-slot incoming argument reads; a leaf fixture is not
evidence that this original function is fixed.
Complete mapped data-object reads no longer block a proved full overwrite of
private spill bytes. The read itself remains; fragments, conflicting owners,
ordered accesses and arbitrary external pointers retain the barrier. Scalar
absorbing masks share their Low/Med identity and never freeze relocated address
constants. Post-recovery source preparation can also replace an unobserved
Win64 register argument with zero while retaining every parameter position.
Its full-use and physical-register walks reject partial writes, exceptional
observers, another register's implicit input and stale unread-call evidence.
SDK single-function LLVM queries repeat the shared proof after rebuilding
CallInfos, using borrowed LowIR coverage instead of copying the image's bodies.
Source observation now composes through current direct calls: a caller may
retain only the low prefix of an incoming register when every higher-byte use
is a proved discarded spill, identity transport or another proved unread
source input. Dependency waves begin without optimistic recursive assumptions,
share bounded work and leave cached bodies immutable. A source-only request
mode extends the existing bounded omitted-body reader for partial-register
candidates; it is part of that reader's cache identity. Both emitters and SDK
replay consume the same post-recovery CallInfos. Exact scalar prefix slices
through COPY/CONCAT/SUBBYTES/ZEXT can choose zero for unobserved high bytes;
unknown retained bytes, address constants and producer effects stay intact.
Full-register forwarding wrappers now enter that same bounded proof even when
they have no local spill or narrow register view. One shared admission predicate
serves omitted-body discovery, original CFG retention and proof scheduling.
Multi-level forwarding still requires each descendant's actual destruction
proof before a later opaque call; admission alone supplies no unused-input fact.
A source-dead input can now end at a separately checked overwrite on every
original CFG path. The bounded signature memo retains operations and edges for
spill and partial-register candidates, without duplicating instruction boundaries;
a full reset with no prior byte read is stronger than a discarded source restore.
Exact branch/fallthrough targets and reciprocal edges must agree. Copies into
registers/temporaries, partial writes, stale occurrences, exceptional edges and
cycles or returns before destruction remain conservative. A callee's may-write
mask alone proves nothing about
input destruction. Both C routes and SDK replay share this fact, and restoring
an older SSA value after an overwrite reopens its implicit observations.
Promoted stack loads require exact original entry coordinates outside spill/home
storage and inside a current parameter; calls and branches end that address
prefix. A separately tracked numeric register can supply an absorbing mask,
but provenance, overlapping writes and opaque effects invalidate it.
Win64 call assembly also preserves a later recovered stack parameter when the
earlier summary lists only its used register prefix. Unused positional gaps
stay padding; required missing values retain their unknown state.
Complete original Win64 CFGs have a separate proof for unused positional stack
slots. Original byte reads, exact nonescaping frame offsets and fixed nested-call
home/argument ranges must all exclude the slot. Selected, omitted and SDK queries
share the result; exceptional observers, escaped frame addresses and unbounded
calls still require independent proofs.
These source facts do not rewrite the native ABI or compact its argument slots.
Late debug symbols now refresh cached unknown Windows personalities. Language
decode provenance permits replacing stale classification diagnostics while
retaining unwind/directory faults and malformed payloads. A resolved standalone
GS handler still observes its cookie; naming it grants no unused-input proof.
A complete unaligned x64 GS record without a frame register now admits the
stronger original-code destruction proof when the cookie lies beyond a nested
call's home/private area. That proof rejects every original copy or spill of
the input before destruction, even a store already removed from MedIR. It
preserves the cookie and ordinary call effects. Wrapped handlers, overlapping
cookie storage, aligned or frame-register cookies, incomplete metadata and
unproved descendant effects remain barriers. This is source input
noninterference, not native Windows exception execution qualification.
LLVMC import naming also retains nonzero GEP offsets within IAT
objects; stripping those offsets could select a different imported routine.
HighIR now keeps the shared direct-call argument boundary: its secondary setup
scan cannot append neighboring stack locals after a complete recovered list or
replace an unavailable interior operand with a stale local. This removes a
route-specific source of extra arguments; it does not prove those interior
operands unread.
Integer call recovery now retains the complete SSA operand prefix published by
callee-read summaries on x64 COFF, ELF and Mach-O. Authenticated fixed scalar
stack declarations now bind their exact-width operands before SSA, using shared
source parameter placement. Predecessor stores survive ordinary calls,
recovered branches and tail jumps through both C routes on x64 COFF/ELF/Mach-O
and ordinary ARM64 COFF/ELF calls. Checked local stack declarations use the same
LLVMC adapter, and changing a parameter width invalidates cached output even
when its argument count stays the same. Apple ARM64 packed stack placement,
x86/ARM32 adapters, nonordinary conventions and general incoming machine-state
projection remain separate gaps. Explicit x64/ARM64 source stack declarations
now initialize their exact entry bytes in the shared MedIR frame, including
floating bit transport. Bounded complete PE/ELF leaves can derive aligned
1/2/4/8-byte integer stack inputs automatically, including restored RBP or x29/x30 frames
and explicit local stack allocation. The shared byte proof checks original
restoration against the current format's preserved bank; saved state, frame
escape, external memory and unaligned carriers cannot become such inputs.
The memo retains each input width, signed/unsigned loads preserve their bits,
and narrow declarations do not initialize adjacent bytes. Mixed prefix and
complete reads share one scalar carrier only when the original LowIR contains
a complete read of that same slot; narrow-only evidence cannot widen it. Every
selected caller must completely write the same outgoing bytes. Selected-only
LLVM exports retain fixed declarations rather than falling back to varargs.
These rules do not supply an arbitrary VM dispatcher with a missing bytecode
cursor or hidden register state. A bounded source-only
proof marks a complete declared stack operand unavailable when any required
private-frame byte is never written on any incoming path. Possible aliasing
writers, prior calls, incomplete graphs and query backedges prevent that proof;
path-dependent initialization and generic partial loads remain outside it.
This does not give native reconstruction an initialized frame. ARM/ARM64 count-only contracts
still require actual setup values. This repairs operand loss; it does not
recover an opaque callee's observable exit-register state. Native reconstruction
still models unproved call clobbers with `freeze undef`.
C source paths retain wholly unknown clobbers and MedIR `Unspecified` values
through a shared opaque marker, so source optimization cannot choose zero.
Mixed integer PHIs carry availability separately in HighC and LLVMC. Copying
an unknown incoming value, including across a loop edge or integer-width view,
does not trap until it is read. `CallExitRegisters` executes guarded reads,
parallel PHI swaps and native BSF/BSR loops with known and clobbered destinations.
Pure local copy cycles now require a rendered observable reader to remain
live. Unused void-call result copies disappear while the calls and their
memory effects remain; returns, call arguments and indirect targets retain
their input chains. A declared void call whose result is genuinely observed
still needs a checked source/result contract.
HighC store/assignment printing no longer overrides unknown expressions with
zero. This exposes missing state; recovering its actual dynamic contract and
partially preserved vector suffixes remains open. Generic FP/vector summary
operands need the same audit, including register-bank and scalar-width
preservation.
Scalar-only summaries now preserve explicit zero vector demand through
deferred ABI recovery. Residual XMM writes and unknown vector PHIs cannot add
an argument when the complete read summary excludes that bank. Unknown demand,
real floating inputs and overlapping register-bank reads stay distinct; this
does not recover genuinely observed clobbers or partially preserved lanes.
Speculative floating arguments now share the integer call-leftover proof:
a PHI containing only whole call clobbers supplies no argument setup. Known
FP demand, mixed joins, partial preservation and possible return fields stay
visible, including before a result-producing block is visited. Both C routes
remove the phantom callback parameter in ntos `vDbgPrintExWithPrefixInternal`.
The original `StDmpSinglePageAdd` still needs the separate byte-observation
proof above. `KiDispatchException` also retains independent LLVMC unknown
machine-state operations; count both unknown-value and unknown-machine-state
markers when reporting residuals.
Bounded call-free x64 callees now publish scalar constants agreed at every
return, before SSA, through the shared register-effect summary. Ordinary ABI
result registers, addresses, exceptional roots and unknown paths remain outside
that proof. Exact register facts now survive acyclic joins only after every
predecessor agrees; pending backedges retain the conservative local boundary.
Each block is evaluated once, with the existing operation budget unchanged.
Public caller stores execute through both C routes and real PE/ELF
consumers, including cached query order. Complete register-only CPUID leaves
now have a bounded source expansion: the shared converter retains their extra
exit words, proves the written ABI-preserved GPRs unchanged, and emits every
query once with all outputs sharing that query. The original CALL-slot guard
runs first; both C routes use the same projected SSA. Cached order, repeated
calls, high-byte reads and independent native-query oracles cover x64 inputs
across COFF/ELF/Mach-O. Query inputs now bind to the actual scalar argument bytes
published at each call. Byte/high-byte selectors and different arguments at
repeated calls retain their own values; narrow, absent or vector arguments do
not supply missing integer bytes. Other runtime entry dependencies, memory/stack
operations, other hardware effects and general VM state still require a call-state
contract. Native lifting keeps its original calls. An explicit unsupported
expression does not certify those dynamic values or executable reconstruction.
The same bounded source proof now admits pure scalar arithmetic/select leaves
without CPUID. Independent native/source comparisons cover wrapping values,
conditional results and different actual arguments on repeated calls across
x64 COFF/ELF/Mach-O. Return-only and constant-result scalar bodies keep their
smaller existing summaries. Memory/faulting operations, conditional control
flow, unknown entry state and typed address results remain outside this proof;
this does not recover the remaining physical VM entry or memory-loop outputs.
Ordinary calls now also invalidate explicitly read condition flags in SSA.
Earlier code could incorrectly reuse a pre-call carry; independent native
controls expose the different result. Both C routes now retain an unavailable
flag observation unless a later instruction supplies it, and GPR-only expansion
refuses an observed flag result. The existing x86 DF rule remains separate.
This fixes stale flag transport, not recovery of a callee's dynamic flag results.
Complete header and explicit local FP/HFA declarations share the same checked
carrier adapter. ARM64 cached imports retain the original loaded callable
through bounded private-frame proofs. Selected LLVMC output includes the
checked import declaration and its by-value record definitions even when the
callee is reached only through an image pointer mirror. The public record
matrix checks both declaration origins, both C routes, selected-source target
compilation, and independent host/AArch64 execution; it does not establish
integer/void HFA result contracts or native Windows execution.
Scalar stores and speculative integer call arguments now reuse the LLVM
constant address policy before treating low mapped bytes as rebuilt pointers.
Explicit address and loader relocation evidence still permit genuine low data
addresses. Cross-architecture/format boundary checks cover scalar, unknown,
address and data-address occurrences, direct/indirect calls and copies; ARM64
PE/ELF consumers independently execute both C outputs at O0/O2.
Register-only local scalar import declarations now reuse the checked shared
carrier layout in LLVMC. Both C routes retain authenticated portable pointer
qualifiers, including nested const and volatile pointers. Counts, carrier
widths, calling conventions and observed results must agree before using the
source declaration; incompatible calls remain unprojected regardless of query
order. Public PE/ELF workers and independent C providers cover x64 and ARM64,
including void, pointer and narrow integer returns. These source contracts do
not recover missing machine state or certify unsupported calling conventions.
The local type bridge also gives scalar call conversions the prototype's
integer spelling: equal-width `long`, `long long` and fixed-width aliases must
not produce incompatible pointer arguments on a different host data model.
Readonly scalar loads among instruction bytes reuse the immutable code reader's
mapping and relocation checks. Default source cleanup also folds exact integer
idempotence and absorption without symbolic search. Runtime-indexed memory and
unresolved relocatable code identities remain separate recovery requirements.
Same-width signed/unsigned views no longer hide word absorption. Consecutive
scalar offsets combine modulo their declared width; negative-literal spelling
retains scalar provenance and leaves explicit high kernel addresses intact.
This source cleanup does not resolve a VM target that depends on runtime data.
Default MedIR propagation now folds same-width word absorption using SSA
identity before either source route expands expression trees. Changed SSA
versions and narrowing conversions remain distinct; named producers retain
their effects under the existing DCE rules. Public x86/x64/ARM/ARM64 MedIR
contracts cover all three formats, with independent host execution of x64 and
ARM64 PE/ELF C outputs. This reduces repeated dispatcher arithmetic but does
not recover its runtime inputs or prove a unique callable target.

Mapped LLVM C now keeps array and record allocations out of scalar variable
typing, including frames larger than the supported integer width. HighC and
LLVM C annotate image blocks with the shared string scanner's text and encoding
without changing memory accesses. `NeverDCSourcePresentationTests` covers these
contracts, including UTF-16/UTF-32 byte orders. Bounded, call-free stack-byte
observations now show reconstructed terminated text in both C function bodies,
including separate vector writes. Exact alignment guards remain in the code.
Unknown calls, cycles, frame-derived stored values (including some security-cookie
prologues), and arbitrary runtime decoding still need separate proofs.

LLVM C also places recognized text beside ordinary and volatile image reads
inside the function body, which remains visible when the GUI folds image
declarations. Dynamic pointers and disabled comments stay unannotated.
Checked pointer call arguments now use that same bounded reader even when
LLVM carries their address as an integer. The original address and mutable
storage remain intact; scalar collisions and rejected source declarations
cannot acquire pointer text. Public tests cover x86/x64/ARM64 and all three
native formats.
Return contracts now reuse the call ABI owner's bounded import-slot proof.
Copies of an import address or loaded callable no longer hide a declared void
result; ARM64 tail wrappers therefore retain the real source declaration in
both C routes without an invented integer result or unknown-return guard.
Numeric callable values, dynamic addresses, cycles and segment-relative loads
remain separate from import slots across all four native architectures.
Exact scalar branches now reconnect discontiguous and backward code while
preserving independently known tail calls. Their numeric and symbolic proofs
carry values across unique decoded direct predecessors and share authenticated
immutable image reads. A joined target also requires unanimous proofs from its
direct incoming paths. Conflicting joins, independent entries, writable memory
and missing caller/VM state still need their own proofs. Worker navigation uses complete
recovered instruction ownership to select the original function when a user
lands on a fragment; it does not invent a new callable entry or its live-ins.
Saved code items retain this bounded owner lookup on literal GUI navigation.
Manual independent function definitions still take precedence; correcting one
does not erase its saved instruction boundaries or invent missing VM state.
The public constant-branch and worker chunk regressions cover these boundaries.

| Gap | Next check |
|---|---|
| Some LLVMC Windows EH regions remain unlowered | Proved x86 filters and cleanup scopes now print structured SEH. Conflicting scope states, ambiguous ownership and non-closed cleanup paths still need independent proof; preserve both normal and unwind edges when closing them. |
| LLVMC output may retain avoidable frame references or control flow | Reproduce each issue with a public synthetic LLVM fixture. Keep a negative test for any value or edge that must remain printed. |
| Source types and member calls remain partially recovered | Use authenticated PDB/TPI type and method metadata; do not infer a virtual method name from a vtable offset alone. |
| Release performance varies by function and debug input | Time paired fresh `--func` calls and separate load from decompile cost. Profile before changing shared analysis. Preserve byte-identical C and EH semantics. |
| UCRT declarations do not yet imply complete source-call coverage | Use `scripts/check_windows_ucrt_calls.py` with retained official inputs. Pointer qualifiers, variadic prefixes, pointer-only record/union tags, mixed scalar banks and x86 float/double stack arguments now have public contracts. Declared x87 scalar results retain TOP and exact source precision; real extended arithmetic still requires an 80-bit C type. Dense ARM64 HFAs retain their complete source groups in registers and ordinary COFF/ELF stack slots, and all one-to-four float/double result fields. The HFA adapter still requires an FP/HFA result; integer/void-result variants, padded or over-aligned records, Apple stack packing and nonordinary conventions remain outside it. Checked HFA results now retain their register-record shape in HighIR, avoiding artificial 192/256-bit C integers. Both C routes have Windows ARM64 target compilation, host sanitizer execution and freestanding Linux AArch64 execution matrices for import thunks/slots and single/chained calls; native Windows runtime execution remains separate. A wrapper without a source return type or observing caller still cannot infer a source aggregate result merely from residual FP registers. The strict SDK check independently compares anonymous enum values/layout and compiles the unmodified standalone output too; compiler success alone does not certify execution. |
| Toolset coverage varies by hosted runner | Verify each compiler's actual version and path before publishing corpus artifacts. Treat unavailable versions as explicit skips. |
| Official Windows API coverage is provider-scoped | SD Port, Stream Class, PortCls/DRM, display miniport, D3DKMT, CLFS and TPM declarations use target-specific layout and compiler-ABI checks. RDBSS now compares its C enum identities and all imported routine types with the original official C++ header before import and after publishing; its three no-argument declarations retain complete prototypes. Seven original callers check both C routes on x86, x64 and ARM64. Their native Windows ARM64/x64 comparisons also check arguments, results and output buffers against independently specified API models. Private exports and other SDK versions remain unauthenticated; export names alone cannot establish parameters. These user-process models do not execute the Windows RDBSS implementation or load a kernel driver. |
| Interior code-address bits have no portable C or general LLVM blockaddress contract | Preserve precise CLI refusal and existing-file protection at full/selected optimized/unoptimized emission. Other atomic functions must still emit. LLVM verification does not prove bit observation; close opaque transport versus inspected bits at the shared LLVM owner. |
| Explicitly lifting an interior fragment still lacks its caller's machine state | Navigate through authenticated recovered ownership when available. A forced standalone fragment must not invent missing register or stack inputs; executable-section data addresses alone do not establish a relocatable function identity. |
| MinGW x86 call arguments can remain unknown after function boundaries are repaired | Inspect the recovered callee ABI and each caller's actual register/stack evidence. Do not treat residual unknown arguments as evidence that an internal label is still a function. |
| The public x64 `xcpt4` source projection retains unresolved runtime stack values | The analysis matrix now retains the body and explicit unknown entry values. Native reconstruction still needs authenticated effects across opaque imports and cross-funclet runtime activation identities. ABI declarations alone do not preserve saved memory. |
| Native reconstruction of PE32 `xcpt4` nonlocal invocations remains incomplete | Source registration-state closure and local filter recovery are fixed by #920 / #859. CFG, SSA and native emitters still need to consume the source capture/resumption and invocation-exit evidence. A source receipt does not certify a replacement runtime activation. |

The original MSVC nonlocal-finally fixture now includes a second exception
immediately after parent resumption and a guarded caller-owned counter helper.
Its schema 2 oracle checks the x86 chain at each return and at the resume label.
The new reentry oracle permits a nonlocal jump only during ordinary execution;
exception unwinding completes its finally before raising the second exception.
Jumping out of an abnormal finally is MSVC C4532 undefined behavior. The legacy
compiler observations do not certify guard retirement inside the resumed parent.
`check_windows_native_seh_resume.py` is a separate x64 LLVM/CRT protocol
experiment with a physical-stack capture and a parent continuation address.
Its explicit escaped resume token selects the ordinary suffix at the call
continuation. An address-taken join alone allowed O2 to sink suffix effects and
require a predecessor-only PHI at hidden entry. Local Wine O0/O2 observations
are supporting evidence only; native Windows and compiler-visible resumption
still require their own validation. A second ordinary finally call in the same
parent activation checks token reinitialization. Arbitrary live SSA values,
nested activations and EHCONT/CET compatibility are not authenticated. The independent
`check_windows_native_seh_bridge.py` tests a fixed assembly-owned frame and two
native continuation labels, entering optimized LLVM bodies through ordinary ABI
calls. Local Wine O0/O2 covers eight paths and 512 positive calls, plus six
corrupt compiled controls. Raw abnormal bytes, event counts, actual codes and a
persistent unexpected-event flag remain independently observable. Native Windows
is pending; no source-memory, arbitrary nesting, concurrency, EHCONT/CET or
production reconstruction authority follows. LLVMC refuses block addresses and other
unrepresented constants instead of silently substituting zero.
Compiler or native-runtime success alone grants no reconstruction receipt;
conditional memory, invocation lifetime and both C routes remain open.

## CRT and catch-continuation repairs

- Both C routes annotate PE formats in executable sections at the exact
  fixed parameter shared by a variadic routine and its `va_list` form.
  `_snwprintf` has a counted wide prototype; the source keeps its original
  format address and open prototype. Win64 printf call sites use the full
  immutable format to type promoted integer and pointer arguments. Only a
  surplus stack suffix of literal integer zeros is omitted in C. Never trim
  from the shortened comment, count '%' characters or discard frame stores.
  Floating, positional and count-writing conversions keep the machine tail.
  At a same-width raw integer read, use the format's signedness. A saved
  load with one consumer can use it in its C declaration too. Do not change
  the width of the memory access or retype a shared arithmetic input.
  The preview does not authorize a native relocation or select a Windows
  `swprintf` signature by name.
- For system calls, a declared enum supplies its own names, including the
  first valid spelling of same-value aliases. Do not infer a mask just
  because constants are powers of two. Match name, arity and parameter
  roles in `CallArgumentConstants.cpp` on both C routes. Keep `POOL_TYPE`
  separate from 64-bit `POOL_FLAGS`; check unknown bits and macro scope.
  Check assignments and mask operations through copies and joins, including
  a conflicting raw use. Test both orders of equality, an inverted branch,
  low-byte AND tests and switch cases (including aliases and unknown values).
  Do not replace a mask's zero test with a zero-valued enum. Bind the meaning
  to the owner, not an interned constant. Settle LLVM-C domains before
  inlining can cache operand text.
  Exercise wrappers with the caller alone and with the definition present,
  including reordered parameters, a second layer and an arithmetic negative
  control. Compare cold, reused and prepared Win64 summaries. A transfer is
  evidence for a display domain, never a new arity or register read.
  For integer tags check literal order and spaces against the numeric
  value; leave pointer tags and raw WDF dispatches with hidden globals alone.
- The i386 `_setjmp3` runtime prototype now owns its two fixed stack words
  and open DWORD tail before SSA. Both C routes preserve the buffer pointer,
  count and every recovered tail argument through direct, loaded-IAT and
  veneer calls, with the returns-twice declaration retained. `_longjmpex`
  shares the header-compatible integer jump-buffer pointer. Original i386
  instructions and recompiled source check argument transport at O0/O2.
  LLVM C also converts frame-member and interior-byte addresses to the
  runtime's declared pointee without changing the backing storage.
  Full nonlocal unwinding and jump-buffer lifetime remain separate work.
- LLVM C keeps recovered frame addresses in the integer carriers used by
  image byte stores, including unaligned ordinary and volatile stores. Public
  execution checks preserve the address and adjacent bytes on both 32-bit and
  64-bit C targets; this does not recover unknown entry-frame state.
- Image initializer dependencies now include external storage and interior
  aliases reached through constant aggregates and GEPs. Their declarations
  precede the initializers in whole, selected and data-only units. Actual C
  execution checks address identity; header functions retain their own owner.
- `__C_specific_handler` uses the runtime header's disposition and nominal
  context types. LLVM C also keeps header tags distinct from same-name typedefs
  when a debug signature forwards a context pointer. HighC includes a runtime
  prototype's header when only the routine's address is taken. Independent
  enum/int header providers check arguments and results, not native exception
  dispatch.

- Return contracts require the shared no-return proof before interpreting an
  absent ordinary RETURN as void. An external catch/continuation keeps the
  parent result unknown until attachment, so nested rethrows retain the
  catch object's returned value. Signed 32-bit SEH filter casts preserve the
  continue-execution sentinel when the frame carrier is unsigned.

- Source-written Win64 frame formats now retain exact reaching scalar bytes.
  Every predecessor and inspected callee return must agree, and the complete
  format through NUL must remain live outside runtime home/scratch areas and
  return PCs. Image and frame formats share one Windows grammar. Initial
  mutable-image bytes and language handler entries still supply no memory
  authority. #858 source analysis is covered by #969; native reconstruction
  still needs those memory contracts.
- Windows SEH runtime-memory proofs use their own bounded scalar printf
  grammar instead of Darwin/Objective-C argument typing. Positional and
  foreign dialects, dynamic widths, decimal overflow and multibyte formats
  retain refusal. Native reconstruction still needs writable-format and
  exception-activation memory contracts beyond the #858 source projection.
- Object borrows, local-finally writes and catch-object construction share the
  source solver’s administration-boundary check. SEH SavedESP and exception
  pointers, discontiguous EH4 cookies and realigned saved-entry anchors cannot
  become scalar objects, even when no later reload exposes the overwrite.
  Whole and partial overlaps reject; adjacent initialized objects stay valid.
  These boundaries do not close the remaining conditional incoming-object or
  nonlocal-invocation proof.
- COFF parsing and LowIR share EH3/EH4 scope-index and frame-sentinel rules.
  Registration analysis rechecks normalized initial levels, backward enclosing
  links, handler/filter roles and PE32 code-address width before publishing
  facts, even when parser status is complete. Twenty-four malformed-record
  mutations reject without frame facts; initial-active and empty-table controls
  retain valid sentinels. Byte, executable-ownership and frame-installation
  proofs remain separate.
- Single-function source LLVM emission uses the same verified promotion fallback
  as the SDK and sharded source route. Incomplete native EH contracts remain
  explicit and still prevent binary rewriting. Cross-format and architecture
  tests retain the call and contract through both optimization modes.
- PE32 source LLVM retains handler identities authenticated by immutable
  SafeSEH membership, even when a GS wrapper has additional behavior that
  prevents a forwarding-personality proof. Declaration order and sharding do
  not change that identity. Native reconstruction still requires its separate
  language, frame and callback contracts; the MSVC finally fixture matrix
  checks source LLVM independently of original-runtime observations.
- Direct PE32 EH4 publication follows bounded stack allocation, saved registers
  and cookie initialization instead of requiring fixed byte positions. Both
  pushed cookies and explicit disp8/disp32 stores retain their exact header
  offsets. Unallocated, overlapping, saved-register and runtime-administration
  bytes remain rejected; shared LowIR still proves values and lifetime.
- `scripts/check_windows_nonlocal_finally.py` supplies independently authored
  MSVC x86/x64 source/runtime baselines for conditional finally exits and
  returns during normal flow and unwinding. O0/O2 and GS variants retain their
  linker maps and exact images. Altered cleanup traces are negative controls.
  These compact inputs reproduce mixed physical returns and parent-stack
  restoration; successful original execution is not a reconstruction receipt.
- Same-frame x64 local-unwind arguments use one all-predecessor LowIR proof,
  including stable loops, partial writes, released storage and independent
  roots. Both module ownership and SSA consumers retain exact call identities;
  a whole-function dependency digest rejects stale earlier-block evidence.
  Complete decoded callee chains can preserve saved cells when every returning
  path bounds actual writes and retains every active physical return PC.
  Recursion, depth exhaustion and overlapping CALL pushes refuse the proof;
  repeated invocations use their current arguments. Transitive callee digests
  are rechecked by shared SSA. Frame-dataflow work has a separate cumulative
  budget from address-use receipts; exhaustion does not erase that inventory.
  Certified runtime-only continuation roots receive their established SP even
  without an ordinary incoming edge. This does not preserve saved pointers
  through opaque callees or prove cross-funclet frame borrowing.
- Win64 `_controlfp_s` now bounds its real four-byte output for authenticated
  UCRT queries and exception-mask changes. Partial saved-pointer overlaps,
  active return PCs, home storage, escaped frames and unsupported masks still
  refuse. PE32 and x64 share checked WAIT, MXCSR and FP arithmetic effects with
  separate x64 GPR/APX negative controls. This closes two frame-transfer gaps;
  the x64 xcpt4 case still lacks writable-format and runtime-activation proofs.
- SEH filters and finally handlers retain separate entry/search-mode states
  when decoded callback tails are shared. Each must restore its own private
  stack and parent EBP. Source-value projections intersect all activations,
  including scalar and unknown observations, under one cumulative budget.
  Parent/callback bridges still require an explicit invocation-exit contract.
  Exact registration-frame accesses visit overlapping cells only; ambiguous
  addresses retain full-frame accounting and partial pointer writes keep taint.
- The Windows EH analysis matrix requests the structured source view. Explicit
  C has a separate native-callback contract. The matrix reports every case even
  if one input fails; x86 EH4 classification now reaches its actual registration
  frame check instead of rejecting the architecture categorically.
- COFF discovery excludes debug bytes from pointer scans and records validated
  DWARF frame extents before heuristic discovery. Named, unsized functions keep
  their FDE-owned interiors; relocation labels do not create spurious functions.
- Shared MedIR evaluates bounded immutable sentinel scans and LLVM retains all
  independent roots while pruning proven dead control flow. Empty TLS tables
  and static constructor counts no longer force unsupported indirect calls.
  Mutable or incomplete tables still require an explicit supported contract.
- LLVM audits nested pointer recurrences as complete graphs and bounds repeated
  DAG analysis. Role-neutral data addresses cannot masquerade as scalar offsets;
  flat SELECT arms can belong to separately materialized data runs.
- FH3 catch continuations carry exact parent/return evidence into shared SSA.
  Matching unwind and decoded stack effects establish the continuation frame;
  synchronous x64 edges identify the throwing call and sample its register
  state. The public MSVC nested catch retains one genuine parameter and its
  resume jumps. Clang IP markers inside instructions use return-PC state lookup.
- LLVMC accepts proved integer freeze projections, supported indirect vector
  calls and relocatable constant add/subtract expressions. Global `ptrtoint`
  preserves the address; emitted Windows analysis bodies receive their needed
  FP helpers. These changes do not certify native regenerated C++ EH execution.

## Closed in the public SEH corpus

- x86 EH3/EH4 handler roots now recover the proven registration EBP in shared
  MedIR, using CFGBuilder's exceptional predecessors. Modified frame pointers
  and other unproven registers remain unspecified; HighC no longer guesses
  that an incoming EBP equals entry ESP minus four. The public x86 SEH probe
  keeps normal, handler and continuation accesses on the same frame.
- Fixed x64 SEH handlers recover their established SP in shared MedIR from
  matching unwind, decoded prologue and converted SP effects. Normal, handler
  and continuation accesses share the same local bytes on both C routes.
  Unsupported frames return an explicit pipeline error; HighC no longer
  applies a second frame-size adjustment to the entry SP.
- LLVMC preserves exact integer widths for unsigned division, remainder and
  shifts, and sign extension through typed fields and scalar homes. Generated C
  is compiled and executed at both `-O0` and `-O2`; narrowing an address cannot
  authorize forwarding from the original frame slot.
- Canonical x86 REP STOS retains element width, direction and zero-count
  behavior. Unknown assembly contracts fail explicitly. `llvm.localaddress`
  remains an intrinsic binding so target lowering chooses the correct frame
  address; it is never guessed from a C builtin.
- Literal integer guards use LLVM's width semantics. Eliminating a constant
  select preserves unconditional calls and volatile or atomic producers,
  including load ordering and pointer-slot qualifiers.
- Import veneers with authenticated IAT bindings recover the runtime callee
  name on the LLVM route as well as HighC. A null C++ throw object prints a bare
  rethrow, and neither route emits a success return after the throw.
- LLVMC now projects canonical Windows EH SEH scopes, C++ unwind/try/catch/IP
  records, and GS cookie facts as bounded comments. Unsupported or malformed
  metadata is diagnosed explicitly; the executable C remains goto form.
- HighC now keeps fixed slots and indexed accesses to the same frame in one
  byte backing store, including C++ catch funclets and SEH handlers. Public
  buffered C++/SEH cases and a fixed-write/indexed-read regression cover the
  shared bytes; a real second argument remains a parameter.
- LLVMC's fallback projection now lets the final normal try block fall into a
  `seh.try.end` marker when intervening handler blocks are printed later in
  `__except` and the edge needs no PHI copy. The public `seh_probe` regression
  keeps its conditional skip and handler rejoin jumps.
- LLVMC drops that try-end marker's now-unused C label only after the final
  function text confirms no other reference. The same public regression keeps
  the conditional skip and handler join labels that still have printed jumps.
- LLVMC moves a shared SEH continuation after the full `__except` only when
  each protected invoke's normal edge remains explicit or falls through to
  the next printed block. A two-invoke regression keeps both nonadjacent
  normal edges as labeled jumps; the final text requires each new target label
  exactly once without a name collision. Public `seh_probe` passes Windows C syntax.
- A handler-to-continuation PHI copy no longer prevents that continuation from
  moving after `__except`; the copy is emitted on the handler edge and its
  cached constant cannot replace the joined PHI in the continuation. When the
  continuation still cannot move, LLVMC projects only invoke normal edges to
  printed targets in the same fallback `__try`, checks each required C label,
  and rejects a handler jump back into that protected scope. A proven shared
  return epilogue can be inlined in `__except` without such a jump. Public
  synthetic SEH fixtures cover the PHI join, fallback jumps and inlined
  handler return, and unsafe cross-scope case.
- Public SEH sink checks follow the captured result through the exact four-byte
  volatile store into shared image storage. Both normal and handler values must
  reach that common sink after `__except`, including optimized PHI copies; a
  separate scalar global at the interior image address is no longer expected.
- A structured `__finally` omits the cleanup terminator's implicit unwind to
  caller instead of printing a return that suppresses it. The continuation
  fixture uses explicit SEH range markers and verifier-valid unwind edges.

## Closed control-flow regressions

- HighC and LLVMC share original indirect-jump annotations for tentative
  dispatch exits. The private LLVM source route retains physical candidate
  addresses, an unknown-target marker and the original exit site through
  optimization. Source caching does not authorize native LLVM or patch output;
  missing instruction bytes keep an explicit generic unresolved-jump note.

- ARM/Thumb HLT now uses the same resumable ownership checks as BKPT/UDF.
  HighC retains its instruction and code instead of substituting a fatal C
  trap. Sized/unsized boundaries, resumed return values, all narrow HLT codes
  and ARMv8 source recompilation cover both C routes; AArch64 fatal HLT remains
  a separate contract.
- Thumb `__brkdiv0` now shares UDF's classification, immediate and void effect
  instead of becoming BKPT with a synthetic R0 result. Lifting, reachable mode
  discovery and COFF GS-wrapper recognition consume shared alias predicates.
  Boundary/source matrices and exhaustive narrow Thumb and wide ARM/Thumb UDF
  code checks cover compiler aliases as well as ordinary encodings. Wide UDF
  codes use `.w`; O0/O2 cross-compilation checks the actual ARM/Thumb object
  bytes so a source-only spelling check cannot miss an assembler rejection.
  GS-wrapper recovery follows ARM UDF #254 and AArch64 BRK #0xF000
  continuations; conflicting resumed paths prevent personality inference.
- INT1/ICEBP now retains #DB through LLVM and both C routes instead of becoming
  INT3's #BP. GNU/LLVM byte assembly and the MSVC `_emit` spelling also avoid
  unsupported assembler aliases. Native Linux x64 tests compare exception
  vectors, signal codes, event order and live returns at O0/O2; the source
  matrix covers x86/x64 and COFF/ELF/Mach-O. Other hosts skip native execution.
  ARM/Thumb BKPT retains its actual immediate in assembly through both C
  routes, instead of replacing it with the compiler's default debugtrap code.
- Owned NOP suffixes no longer manufacture a tail call after a debugger trap,
  including long runs and decoded x86 prefix/MPX-disabled NOP forms. Real
  continuations, register-changing lookalikes and independently reached suffixes
  remain live; disposable proof peeks consume the existing decode allowance.
  ARM NOP predicates retain this identity without accepting other hints or the
  separate unconditional encoding space.
- Instruction extents, trap peeks and call termination share the exact range-end
  policy. Partial instructions retain decode failures across primary/fragment
  ownership; contiguous owned extents still work. Coarse unwind spans neither
  split instructions nor erase independent symbol/code-range size evidence.
  LLVM source queries now retain the same pipeline rejection reason as HighIR,
  including the failing instruction address.
- Cross-architecture trap padding uses mode-aware ARM/Thumb/AArch64 NOP
  recognition. Malformed or missing owned continuation bytes retain explicit
  failure accounting, and cold-fragment ends bound calls/traps even without a
  separate unwind record. Adjacent owned fragments and real continuations remain
  controls across the shared metadata paths.
- Boolean-result normalization consumes the current void BRK shape and the
  shared code-sensitive termination rule. Actual lifted fatal BRKs qualify;
  debugger BRKs, missing codes, stale outputs and mismatched immutable bytes
  do not. This closes the stale consumer left by the earlier return-register fix.
- Consecutive debugger breaks preserve owned continuations. Bounded lookahead
  distinguishes unsized continuations from trap/NOP padding before independent
  entries. Padding guesses alone do not stop fallthrough, and full/selected
  pipelines absorb guesses at actually decoded instruction boundaries.
- Long and prefixed x86 `int 3` use the short encoding's void, zero-argument
  contract. ARM/Thumb `bkpt` and AArch64 `brk` define no return-register value.
  Tests keep live values across breaks through both C routes at both pipeline
  optimization settings, while service interrupt result contracts remain.
- AArch64 compiler `brk #0xF000` shares one resumable policy across decoding,
  termination analysis and source emission. Fatal BRK codes still propagate
  no-return to callers. LLVM-to-C retains raw ARM UDF/HLT assembly instead of
  silently giving it the stronger non-returning `__builtin_trap` contract.
- Resumable x86 breakpoints at known function boundaries no longer create
  synthetic tail calls to adjacent functions. CFGBuilder shares the existing
  instruction-range ownership check with calls; interior debugger continuations
  and adjacent owned fragments remain intact. Synthetic x86/x64 metadata cases
  and both PE C routes cover the boundary without changing trap semantics.
  The sibling audit also closes missing classification for long `int 3`,
  `int1`, `ud0`/`ud1`, ARM/Thumb `bkpt`/`udf`, and AArch64 `udf`; fast AArch64
  classification shares the same accepted terminator set.
- LLVMC forwards exact private scalar homes through bounded CFG reaching
  definitions. Joins require agreement from every incoming edge; cycles,
  missing definitions and excessive expansion keep explicit snapshots. Shared
  one-call cleanup tails use each edge's actual object. Generated C execution
  covers mutable homes, repeated diamonds and both cleanup paths.
- Repeated field tests remain explicit across calls that may write memory,
  including calls between a load and its first test. Read-only predicates can
  still use the existing simplification. Debug records narrower than a machine
  access keep the original frame backing bytes; a 16-byte copy through an
  8-byte debug view is checked by executing the generated C at O0 and O2.
- Ordinary scalar globals use their declared C objects for exact accesses.
  Different-width copies use the object's address, including the optional
  unaligned-pointer spelling. O0/O2 execution checks full and partial accesses;
  the SEH corpus keeps handler writes inside their recovered exception arms.
- LLVMC now invokes bounded scalar loop recovery in its source clone when no
  image/debug projection applies. Search and cleanup repeat under shared
  budgets, and the exact final body is reproved against the original. Function
  identity, attributes, callers and intrinsic bindings survive publication;
  metadata, external block addresses, collisions and exhausted work retain the
  complete original function. Native ABI and memory projection stay separate.

- Neutral select arms in admitted scalar regions now use conditional updates
  after PHI snapshot scheduling. Changed bases require conditions and terms
  independent of the old destination; unchanged bases need no self-assignment.
  Materialized conditions stay snapshots and narrow truth tests keep their
  normalization. A dominating direct entry edge may combine a returned
  carrier declaration with an immutable leaf seed; branch-dependent seeds
  retain shared scope. Independent O0/O2 checks preserve caller LLVM.

- Admitted scalar loops now name the complete returned PHI group by role.
  Counters move into `for` declarations only after all coalesced members and
  transitive inline uses pass a bounded confinement check; materialized values
  retain their own lifetimes. LoopInfo stays alive through output, and role names reserve called C
  function identifiers. Compound
  add/subtract/bitwise updates and increments follow snapshot scheduling, with
  narrow multiplication, boolean masks and reversed subtraction left explicit.
  O0/O2 regressions cover wrapping counters, escaping values and old-value reads.

- HighC compares each complete operand of logical XOR with zero. A compile-time
  truth table covers independent high-bit masks on both operands. Mixed logical
  conditions group conjunctions in HighC values and branches. LLVM-to-C uses
  the same grouping when consecutive branches share a target.

- HighC folds paired integer comparisons after checking the SSA values and
  widths each test reads. A mask, reversed subtraction or narrower equality
  keeps its own test. Signed ordering and repeated ordered reads or calls
  survive two-arm branch rendering. Compile-time regressions cover the
  comparison results and branch direction.

- HighC truth tests retain the low bytes read from a wider parameter and
  distinguish floating negative zero from its integer bit pattern. Double
  negation yields 0 or 1 in value expressions. Compile-time regressions
  include narrowing a 128-bit input to 64 bits and testing a bitwise flag mask.

- Conditional expressions and logical values test the recovered operand width,
  including floating constant choices and SEH filter actions. HighC tracks the
  promoted C type of narrow integer choices so signed overflow builtins consume
  the original byte or halfword. A register choice stored to a narrower integer
  makes the destination conversion explicit.

- Typed scalar expressions now distinguish LLVM width from the promoted C
  type and operator precedence. Redundant unsigned casts are omitted, while
  narrow wrapping, signed interpretation and widened arithmetic/shift carriers
  remain explicit. Bounded fallback and existing materialization preserve deep
  expressions. Independent LLVM comparisons at O0/O2 run with undefined-behavior
  traps. Debug/image/composed projections and broader source naming still need
  their own evidence and cleanup.

- The legacy LLVMC cursor-loop printer now keeps the full block when a
  header contains printed effects or materialized producers. Accepted loops
  register their header labels and preserve the actual exit edge, including
  reordered block layouts. An owned execution matrix covers both projection
  modes at O0/O2 with undefined-behavior checks. More complex cursor-region
  recognition still relies on the existing control-flow fallback.

- LLVMC plans complete bounded integer CFGs before printing nested header
  loops and conditionals. Edge PHIs retain simultaneous semantics; liveness
  coalesces only noninterfering carriers, and safe constant-seeded counters
  print as `for` loops. Header effects, shared steps, swaps and live outer
  values remain explicit. Memory, EH, irreducible and multi-exit shapes retain
  the existing fallback. This closes scalar loop rendering, not general
  devirtualization, ABI recovery or source-parameter inference.

- LLVMC keeps the true-arm exit when the false body moves ahead of a shared
  join. The LLVM fixture executes PHI and memory effects at O0/O2; a native
  four-case recovery fixture exercises the same structure through both C routes.

- Source frame admission shares bounded dynamic stack ranges across both C
  routes. Proven disjoint CALL writes no longer block fixed-frame observations;
  unknown displacements and unseeded PHI components still require an explicit
  machine-state contract. Byte histories reuse memory-event prefixes without
  raising the work limit.

- Source-only SEH handlers with a stable frame register may carry several
  protected SP positions without choosing one exceptional-entry value. The
  CALL return-slot check retains every protected and ordinary alternative.
  Live entry-register declarations survive DCE after copy propagation so both
  C routes can still prove unobserved callee-save stores. Guarded unsigned
  counter recurrences bound repeated stack adjustments; unbounded loops and
  unknown interprocedural frame observations still require further proof.

- Fixed scalar import contracts now split wide outgoing stores on i386 in
  shared ABI recovery, including later overwrites of either word. Both C
  routes execute against an independent 32-bit provider. Captured ARM64
  Windows imports retain scalar function-pointer types without rereading a
  changed import slot; native ARM64 execution remains separate coverage.

## Established rules

- Inverse HighIR scalar bit views use representation equality rather than
  source-call ABI admission. Binary16/binary80 adapters can cancel without
  expanding the supported source signatures. Declared i386 scalar call
  returns consequently avoid redundant 80-bit storage; both C routes retain
  native 32-bit result-bit and call-count checks across FP edge values.
  Real numeric precision reductions and reserved Boolean/vector roles remain.
  Actual x87 precision conversions retain constrained LLVM operations and
  shared native C helpers. Raw memory-output oracles cover signaling-NaN
  quieting and all four rounding modes; a floating return alone cannot prove
  these bits because the return transport may quiet the NaN itself.
  Computed stack values reloaded into EAX/RAX no longer inherit the
  POP-shaped restore heuristic merely because an FP temporary remains.
  Partial identity restores now account for each byte independently across
  predecessors and loops. Validated F16C memory stores supply computed bytes;
  floating memory reads preserve earlier reaching stores. The shared call
  setup effect rule also separates register arguments from memory overwritten
  by F16C and ARM64 scalar/vector/pair/structure stores.
  Native integer-return oracles cover both C routes across COFF/ELF/Mach-O;
  unknown reaching writes and arbitrary ABI inference remain separate work.

- HighC frame-address projection now checks the known root and signed offset
  in one bounded walk. Zero alignment masks and overflowing offset/rebase
  arithmetic cannot manufacture frame members or crash rendering. Both C
  routes execute the zero-mask control at O0/O2; this does not recover unknown
  incoming registers or broaden ordinary/state interface composition.

- Integer record calls in LLVMC bind physical ABI pieces through the shared
  LLVM call-contract metadata. Compacted register banks and reordered stack
  operands retain their byte locations; incomplete or ambiguous carriers
  fail. This does not extend unsupported mixed floating record conventions.

- HighC owns structured `__try` / `__except` / `__finally` and source-like
  statements. LLVMC preserves a goto projection when structure is uncertain.
- Win64 call arguments use Microsoft register and stack rules. Debug types can
  improve names and display, but cannot authorize an unobserved argument.
  Fixed direct scalar calls retain differing outgoing values with SSA PHIs
  through nested joins when every predecessor supplies the same byte width.
  A bounded plan allocates identities only for required arguments and their
  dependencies. Missing stores, aliases, call barriers, cycles, conflicting
  widths and exhausted work retain unknown arguments; loop-carried memory
  needs further evidence. Original-byte/C execution covers nested joins,
  pointers and byte/full-word values.
- Assigned locals have declarations. HighC can print calls with unused results
  as statements; LLVMC retains their result assignments. PHI and register-home
  copies are printed only when their values are used.
- Imports and recognized runtime calls use their actual names and arities.
  Unknown semantics stay explicit; an unsupported operation is never a NOP.
- Integer width, address-taken storage, exception edges, and noreturn behavior
  remain semantic facts through C rendering.
- Public regressions are in `HighCPointerAddresses.*`,
  `LLVMCPointerAddresses.*`, `COFFExceptionIR.*`, and the Windows EH corpus.
  Use `docs/testing.md` to select affected lift, patch, and store-forward checks.

FS/GS scalar reads now share target-aware C rendering. Windows intrinsics
are used only when their segment, target and 32-bit offset agree; other
representable reads retain the complete address register through native
assembly. Zero remains a segment offset, and LLVM integer-to-pointer offsets
keep their unsigned source width in both loads and stores. Pointer results
convert through `uintptr_t`; HighC floating loads retain typed memory helpers.
Unsupported LLVMC segmented types, atomic reads and non-x86 targets fail
explicitly instead of becoming ordinary memory accesses. Native Linux GS
execution at O0/O2 and Windows x86/x64 target compilation cover this boundary;
these checks do not qualify Windows runtime behavior or add general LLVMC
segmented floating/aggregate or x86 assembly qword support.

## Workflow

1. Capture the smallest public reproduction and the before/after C output.
2. Change the owning semantic or rendering layer once, then verify both emitters
   when the behavior is shared.
3. Run focused regression filters, affected EH and patch filters, and the
   corpus producer verification when corpus code changes.
4. Keep private binaries, PDBs, decompiler comparisons, addresses, names, and
   timing logs in local scratch storage, outside Git.

- Bounded natural-width REP MOVS/STOS now contribute their complete forward or
  backward image ranges to HighC's shared object backing. The x64 COFF, ELF and
  Mach-O execution matrix compares both C routes at O0/O2 and rejects ranges
  beyond mapped storage, including extra file padding. Dynamic counts,
  segmented operands and address-size overrides retain their previous limits.

## Physical dispatch wrappers

Named paged entries recognize a verified dispatch frame automatically. The
bulk `dispatch_frames` option selects every verified
wrapper's encoded dispatcher once. Both C routes use the same guest-state
instructions and completed-transfer receipt. At a paged jump stop, a complete
enclosing PE machine-frame unwind record identifies the saved PC's owner.
See [offline Windows service dispatch](../../../../docs/x64-continuation-source.md#offline-windows-service-dispatch).

Canonical PE x64 dispatch wrappers now have an explicit native source bridge
in both C routes. The wrapper's original register/stack transfer and selector
stay in a naked Win64 body; a known service keeps its complete documented
parameter list. These wrappers no longer need guessed dispatcher arguments.
The independent CPL0 fixture checks original bytes against recompiled C,
including whole-unit typed callers and stack arguments. Native linkage and
service dispatch remain environment bindings; this is not portable ordinary
C or an implementation of the service. General incoming-slot/borrow proofs
and physical interrupt/system entry return ownership remain separate work.

- C header macros no longer hide lexical errors or use failed integer
  conversions when expanded. The declaration lexer retains the diagnostic and
  reports the actual invocation before types are published, including through
  another macro. Unused/redefined/removed replacements retain prior behavior.
  This corrects accepted malformed declarations; it does not supply missing
  Windows prototypes or infer unknown entry state.
