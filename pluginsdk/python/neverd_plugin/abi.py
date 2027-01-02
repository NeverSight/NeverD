"""Exact ``ctypes`` declarations for NeverD's public C/plugin ABI.

This module intentionally contains no host policy.  It is an auditable table of
native layouts, function signatures, and ownership classifications consumed by
``neverd_plugin.ffi``.
"""

from __future__ import annotations

import ctypes
from dataclasses import dataclass
from enum import Enum, IntEnum, IntFlag


SessionHandle = ctypes.c_void_p
ComparisonHandle = ctypes.c_void_p
LineageHandle = ctypes.c_void_p
ModuleSetHandle = ctypes.c_uint64
ExecutionHandle = ctypes.c_uint64
VirtualAddress = ctypes.c_ulonglong
CancelProbeCallback = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p)
ComparisonProgressCallback = ctypes.CFUNCTYPE(
    None, ctypes.c_void_p, ctypes.c_char_p, VirtualAddress, VirtualAddress,
)
LineageProgressCallback = ctypes.CFUNCTYPE(
    None, ctypes.c_void_p, ctypes.c_char_p, VirtualAddress, VirtualAddress,
)
LoadProgressCallback = ctypes.CFUNCTYPE(
    None, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_ulonglong,
    ctypes.c_ulonglong, ctypes.c_char_p,
)
BytecodeInstructionSinkV1 = ctypes.CFUNCTYPE(
    ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t,
)
BytecodeDecoderV1 = ctypes.CFUNCTYPE(
    None, ctypes.c_void_p, ctypes.POINTER(ctypes.c_ubyte), ctypes.c_size_t,
    ctypes.c_uint64, BytecodeInstructionSinkV1, ctypes.c_void_p,
)


class NeverDMetadataFieldV1(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("offset", ctypes.c_ulonglong),
        ("size", ctypes.c_ulonglong),
        ("target", VirtualAddress),
        ("name", ctypes.c_char_p),
        ("role", ctypes.c_char_p),
    ]


class NeverDMetadataItemV1(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("address", VirtualAddress),
        ("size", ctypes.c_ulonglong),
        ("type", ctypes.c_char_p),
        ("fields", ctypes.POINTER(NeverDMetadataFieldV1)),
        ("field_count", ctypes.c_size_t),
    ]


MetadataVisitorV1 = ctypes.CFUNCTYPE(
    ctypes.c_int, ctypes.c_void_p, ctypes.POINTER(NeverDMetadataItemV1),
)
FunctionPreviewCallback = ctypes.CFUNCTYPE(None, ctypes.c_void_p)


class OutputLanguage(IntEnum):
    C = 0
    SOLIDITY = 1
    RUST = 2
    GO = 3
    SOURCE = 4
    CPP = 5


class PluginType(IntEnum):
    GENERIC = 0
    LOADER = 1
    PROCESSOR = 2
    UI = 3


class EventType(IntEnum):
    BINARY_LOADED = 1
    BINARY_CLOSING = 2
    FUNCTION_SELECTED = 3
    ADDRESS_CHANGED = 4
    ANALYSIS_DONE = 5
    PATCH_APPLIED = 6


class BinaryLoadedData(ctypes.Structure):
    _fields_ = [("Path", ctypes.c_char_p)]


class FunctionSelectedData(ctypes.Structure):
    _fields_ = [("Addr", VirtualAddress), ("Name", ctypes.c_char_p)]


class AddressChangedData(ctypes.Structure):
    _fields_ = [("Addr", VirtualAddress)]


class PatchAppliedData(ctypes.Structure):
    _fields_ = [("OutputPath", ctypes.c_char_p), ("CodeSize", ctypes.c_int)]


class EventData(ctypes.Union):
    _fields_ = [
        ("BinaryLoaded", BinaryLoadedData),
        ("FuncSelected", FunctionSelectedData),
        ("AddrChanged", AddressChangedData),
        ("PatchApplied", PatchAppliedData),
    ]


class NeverDEvent(ctypes.Structure):
    _fields_ = [
        ("Type", ctypes.c_int),
        ("Session", SessionHandle),
        ("Data", EventData),
    ]


PluginInitCallback = ctypes.CFUNCTYPE(ctypes.c_int, SessionHandle)
PluginTermCallback = ctypes.CFUNCTYPE(None)
PluginRunCallback = ctypes.CFUNCTYPE(ctypes.c_int, SessionHandle, ctypes.c_int)
PluginEventCallback = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.POINTER(NeverDEvent))


class NeverDPlugin(ctypes.Structure):
    _fields_ = [
        ("Name", ctypes.c_char_p),
        ("Version", ctypes.c_char_p),
        ("Author", ctypes.c_char_p),
        ("Description", ctypes.c_char_p),
        ("Type", ctypes.c_int),
        ("Init", PluginInitCallback),
        ("Term", PluginTermCallback),
        ("Run", PluginRunCallback),
        ("Event", PluginEventCallback),
    ]


class SimplifyOutcome(IntEnum):
    """Why the simplifier returned the expression it was given."""

    NOT_APPLICABLE = 0
    ALREADY_SHORTEST = 1
    TOO_MANY_INPUTS = 2
    BUDGET_EXHAUSTED = 3
    REWRITTEN = 4


class SimplifyEvidence(IntEnum):
    """What stands behind a rewrite that was made."""

    NONE = 0
    DERIVATION = 1
    SAMPLES = 2


class ProofStatus(IntEnum):
    """Disposition of the last equivalence query.

    ``UNKNOWN`` is budget-driven; ``INVALID`` means the proof question itself
    was malformed.  Neither permits a rewrite.
    """

    NOT_RUN = 0
    EQUIVALENT = 1
    DIFFERENT = 2
    UNKNOWN = 3
    INVALID = 4


class SynthesisOutcome(IntEnum):
    """Why proof-gated synthesis did or did not commit a rewrite."""

    NOT_APPLICABLE = 0
    ALREADY_SHORTEST = 1
    TOO_MANY_INPUTS = 2
    SEARCH_BUDGET_EXHAUSTED = 3
    COUNTEREXAMPLE = 4
    PROOF_INCOMPLETE = 5
    REWRITTEN = 6


class OptimizationStop(IntEnum):
    """Observable reason a transactional module optimization stopped."""

    STABLE = 0
    CYCLE_DETECTED = 1
    BUDGET_EXHAUSTED = 2
    VERIFICATION_FAILED = 3
    INPUT_INVALID = 4


class OptimizationMode(IntEnum):
    DEFAULT = 0
    CONSERVATIVE = 1
    THIN = 2
    DEEP = 3


class LLVMOptimizationLevel(IntEnum):
    DEFAULT = 0
    O0 = 1
    O1 = 2
    O2 = 3
    O3 = 4


class TranslationObjectFormat(IntEnum):
    """Relocatable object container emitted for the AArch64 target."""

    INVALID = 0
    ELF = 1
    MACHO = 2


class TranslationErrorCode(IntEnum):
    """Stable failure category from the cross-architecture object boundary."""

    NONE = 0
    INVALID_ARGUMENT = 1
    INVALID_REQUEST = 2
    GUEST_STATE_REJECTED = 3
    RUNTIME_CREATION_FAILED = 4
    TARGET_MACHINE_CREATION_FAILED = 5
    BLOCK_BUILDER_CREATION_FAILED = 6
    BLOCK_CONSTRUCTION_FAILED = 7
    INSTRUCTION_BUDGET_EXCEEDED = 8
    BLOCK_LOWERING_FAILED = 9
    OBJECT_COMPILATION_FAILED = 10
    GENERATED_CODE_BUDGET_EXCEEDED = 11
    ARTIFACT_VERIFICATION_FAILED = 12
    ALLOCATION_FAILURE = 13
    INTERNAL_FAILURE = 14


class TranslationSemanticStop(IntEnum):
    """Why proof-gated semantic simplification stopped during translation."""

    NOT_RUN = 0
    STABLE = 1
    CYCLE_DETECTED = 2
    ROUND_BUDGET_EXHAUSTED = 3


class TranslationProofStatus(IntEnum):
    """Most conservative synthesis-proof disposition seen in translation."""

    NOT_RUN = 0
    EQUIVALENT = 1
    DIFFERENT = 2
    UNKNOWN = 3
    INVALID = 4


class SanitizeStrategy(IntEnum):
    """Native binary publication strategy for strict sanitization."""

    SECTION = 0
    INPLACE = 1


class SanitizeStatus(IntEnum):
    """Stable terminal state of a strict sanitizer transaction."""

    OK = 0
    INVALID_ARGUMENT = 1
    INVALID_SESSION = 2
    NOT_LOADED = 3
    UNSUPPORTED_TARGET = 4
    PIPELINE_FAILED = 5
    INCOMPLETE_COVERAGE = 6
    HUNT_INCOMPLETE = 7
    METADATA_INVALID = 8
    PLAN_INCOMPLETE = 9
    GUARD_FAILED = 10
    IO_FAILED = 11
    PATCH_FAILED = 12
    RECEIPT_MISMATCH = 13
    RELOAD_FAILED = 14
    AUTHENTICATION_FAILED = 15
    PUBLISH_FAILED = 16
    SIGNATURE_UNSUPPORTED = 17
    SIGNING_FAILED = 18
    PUBLISH_INDETERMINATE = 19
    PUBLISHED_INCOMPLETE = 20


class SanitizePublicationOutcome(IntEnum):
    """Whether strict sanitizer publication changed the destination namespace."""

    NOT_ATTEMPTED = 0
    NOT_PUBLISHED = 1
    PUBLISHED = 2
    INDETERMINATE = 3


class SanitizePublicationNamespace(IntEnum):
    """The namespace operation authenticated by a publication receipt."""

    NONE = 0
    CREATE_EXCLUSIVE = 1
    NO_CHANGE = 2


class SanitizePublicationGuarantee(IntFlag):
    """Independent guarantees established by the native publication backend."""

    NONE = 0
    NAMESPACE_ATOMIC = 1 << 0
    DESTINATION_CREATE_EXCLUSIVE = 1 << 1
    COMPARE_AND_SWAP = 1 << 2
    CRASH_DURABLE = 1 << 3


class SanitizePublicationOperandBinding(IntEnum):
    """How the publication source operand remained bound to its candidate."""

    NONE = 0
    ACCESS_CONTROL_CONFINED_DISTINCT_CREDENTIALS = 1
    KERNEL_HELD_OBJECT = 2


class NeverDSanitizeOptionsV1(ctypes.Structure):
    """Append-only, size-gated strict sanitizer options."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("strategy", ctypes.c_uint32),
        ("max_paths", ctypes.c_uint32),
        ("max_steps", ctypes.c_uint32),
        ("max_loop", ctypes.c_uint32),
        ("solver_conflicts", ctypes.c_uint64),
        ("max_call_depth", ctypes.c_uint32),
        ("max_summary_iterations", ctypes.c_uint32),
    ]


class NeverDSanitizeResultV1(ctypes.Structure):
    """Append-only, size-gated result from one sanitizer transaction."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("ok", ctypes.c_int),
        ("status", ctypes.c_uint32),
        ("plan_version", ctypes.c_uint32),
        ("findings", ctypes.c_uint64),
        ("guarded_sites", ctypes.c_uint64),
        ("guarded_functions", ctypes.c_uint64),
        ("unsupported_sites", ctypes.c_uint64),
        ("patched_functions", ctypes.c_uint64),
        ("code_size", ctypes.c_uint64),
        ("trampoline_count", ctypes.c_uint64),
        ("publication_outcome", ctypes.c_uint32),
        ("publication_receipt_version", ctypes.c_uint32),
        ("publication_receipt_complete", ctypes.c_uint32),
        ("publication_namespace_disposition", ctypes.c_uint32),
        ("publication_guarantee_flags", ctypes.c_uint32),
        ("publication_operand_binding", ctypes.c_uint32),
    ]


class NeverDSimplifyOptions(ctypes.Structure):
    """Layout of ``neverd_simplify_options``.

    ``struct_size`` leads the struct so the library can tell how much of it the
    caller actually has.  Fields are only ever appended, and a field left zero
    means "keep the engine's default", which is why the layout can grow without
    this declaration having to move in step with it.
    """

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("width", ctypes.c_uint),
        ("shallow", ctypes.c_int),
        ("max_atoms", ctypes.c_uint),
        ("max_work", ctypes.c_size_t),
        ("verify_samples", ctypes.c_uint),
        ("allow_growth", ctypes.c_int),
        ("exhaustive", ctypes.c_int),
    ]


class NeverDSimplifyResult(ctypes.Structure):
    """Layout of ``neverd_simplify_result``.

    The string members are owned by the library; releasing them is what
    ``neverd_simplify_result_dispose`` is for, and it must be called whatever
    the outcome.
    """

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("ok", ctypes.c_int),
        ("error", ctypes.c_char_p),
        ("error_offset", ctypes.c_size_t),
        ("input", ctypes.c_char_p),
        ("output", ctypes.c_char_p),
        ("changed", ctypes.c_int),
        ("cost_before", ctypes.c_size_t),
        ("cost_after", ctypes.c_size_t),
        ("inputs", ctypes.c_uint),
        ("work", ctypes.c_size_t),
        ("outcome", ctypes.c_int),
        ("evidence", ctypes.c_int),
        ("outcome_name", ctypes.c_char_p),
        ("evidence_name", ctypes.c_char_p),
    ]


class NeverDSynthesizeOptions(ctypes.Structure):
    """Append-only layout of ``neverd_synthesize_options``."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("width", ctypes.c_uint),
        ("max_cost", ctypes.c_size_t),
        ("max_samples", ctypes.c_size_t),
        ("verify_samples", ctypes.c_uint),
        ("max_work", ctypes.c_size_t),
        ("max_leaves", ctypes.c_uint),
        ("max_constants", ctypes.c_uint),
        ("stochastic_slots", ctypes.c_uint),
        ("stochastic_restarts", ctypes.c_uint),
        ("stochastic_iterations", ctypes.c_size_t),
        ("solver_max_conflicts", ctypes.c_uint64),
        ("solver_max_propagations", ctypes.c_uint64),
        ("solver_max_watch_visits", ctypes.c_uint64),
        ("exhaustive", ctypes.c_int),
        ("solver_backend", ctypes.c_uint64),
        ("solver_timeout_ms", ctypes.c_uint32),
    ]


class NeverDSynthesizeResult(ctypes.Structure):
    """Owned typed result from proof-gated synthesis."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("ok", ctypes.c_int),
        ("error", ctypes.c_char_p),
        ("error_offset", ctypes.c_size_t),
        ("input", ctypes.c_char_p),
        ("output", ctypes.c_char_p),
        ("changed", ctypes.c_int),
        ("cost_before", ctypes.c_size_t),
        ("cost_after", ctypes.c_size_t),
        ("inputs", ctypes.c_uint),
        ("candidate_cost", ctypes.c_size_t),
        ("outcome", ctypes.c_uint32),
        ("proof_status", ctypes.c_uint32),
        ("search_work", ctypes.c_uint64),
        ("proof_queries", ctypes.c_uint64),
        ("proof_conflicts", ctypes.c_uint64),
        ("proof_propagations", ctypes.c_uint64),
        ("proof_watch_visits", ctypes.c_uint64),
        ("counterexample_json", ctypes.c_char_p),
    ]


class NeverDOptimizeLLVMOptions(ctypes.Structure):
    """Append-only layout of ``neverd_optimize_llvm_ir_options``."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("mode", ctypes.c_int),
        ("llvm_level", ctypes.c_int),
        ("max_rounds", ctypes.c_uint),
        ("enable_synthesis", ctypes.c_int),
        ("synthesis_max_cost", ctypes.c_size_t),
        ("synthesis_max_samples", ctypes.c_size_t),
        ("synthesis_verify_samples", ctypes.c_uint),
        ("synthesis_max_work", ctypes.c_size_t),
        ("synthesis_max_leaves", ctypes.c_uint),
        ("synthesis_max_constants", ctypes.c_uint),
        ("synthesis_stochastic_slots", ctypes.c_uint),
        ("synthesis_stochastic_restarts", ctypes.c_uint),
        ("synthesis_stochastic_iterations", ctypes.c_size_t),
        ("solver_max_conflicts", ctypes.c_uint64),
        ("solver_max_propagations", ctypes.c_uint64),
        ("solver_max_watch_visits", ctypes.c_uint64),
        ("exhaustive", ctypes.c_int),
    ]


class NeverDOptimizeLLVMResult(ctypes.Structure):
    """Owned result and telemetry from a transactional LLVM pipeline."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("ok", ctypes.c_int),
        ("error", ctypes.c_char_p),
        ("error_line", ctypes.c_size_t),
        ("error_column", ctypes.c_size_t),
        ("output_ir", ctypes.c_char_p),
        ("changed", ctypes.c_int),
        ("stop", ctypes.c_uint32),
        ("functions_visited", ctypes.c_uint64),
        ("rounds", ctypes.c_uint),
        ("semantic_rewrites", ctypes.c_uint64),
        ("search_work", ctypes.c_uint64),
        ("proof_queries", ctypes.c_uint64),
        ("proof_conflicts", ctypes.c_uint64),
        ("proof_propagations", ctypes.c_uint64),
        ("proof_watch_visits", ctypes.c_uint64),
    ]


class NeverDTranslateObjectRequestV1(ctypes.Structure):
    """Borrowed request for one canonical x86-64 v1 scalar block.

    The native boundary accepts only canonical, legacy-prefix-free REX.W
    full-width GPR MOV, ADD/SUB, and register/immediate AND/OR/XOR forms;
    full-width register-only CMP 39/3B and register/immediate CMP 81/7, 83/7,
    and 3D; and full-width register-only TEST 85 and register/immediate TEST
    F7/0 and A9. Logical and
    TEST forms compute architecture-defined flags while preserving AF in the
    NeverD state model;
    canonical C3 RET or C2 iw RET imm16 terminates a return block, and
    direct-relative EB cb/E9 cd JMP terminates a direct-branch block.
    Lowering schema 9 accepts canonical, legacy-prefix-free traditional Jcc:
    JO/JNO 70/71 or 0F 80/81, JB/JAE 72/73 or 0F 82/83, JE/JNE 74/75 or
    0F 84/85, JBE/JA 76/77 or 0F 86/87, JS/JNS 78/79 or 0F 88/89, JP/JNP
    7A/7B or 0F 8A/8B, JL/JGE 7C/7D or 0F 8C/8D, and JLE/JG 7E/7F or
    0F 8E/8F, with short cb or near cd displacements respectively.
    Reserved F7 /1, guest-memory operands, partial registers, legacy prefixes,
    semantically redundant REX extension bits, JRCXZ/JECXZ/JCXZ,
    LOOP/LOOPE/LOOPNE, and instructions outside that exact subset fail closed.
    """

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("guest_bytes", ctypes.POINTER(ctypes.c_ubyte)),
        ("guest_bytes_size", ctypes.c_size_t),
        ("entry_pc", ctypes.c_uint64),
        ("executable_generation", ctypes.c_uint64),
        ("object_format", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32),
    ]


class NeverDTranslateObjectResultV1(ctypes.Structure):
    """Owned object bytes, identities, and optimization telemetry."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("ok", ctypes.c_int),
        ("error_code", ctypes.c_uint32),
        ("error_message", ctypes.c_char_p),
        ("object_bytes", ctypes.POINTER(ctypes.c_ubyte)),
        ("object_size", ctypes.c_size_t),
        ("object_format", ctypes.c_uint32),
        ("guest_entry_pc", ctypes.c_uint64),
        ("guest_instruction_count", ctypes.c_uint64),
        ("guest_byte_count", ctypes.c_uint64),
        ("executable_generation", ctypes.c_uint64),
        ("block_ir_symbol", ctypes.c_char_p),
        ("block_object_symbol", ctypes.c_char_p),
        ("host_triple", ctypes.c_char_p),
        ("host_cpu", ctypes.c_char_p),
        ("host_target_identity", ctypes.c_char_p),
        ("runtime_registry_identity", ctypes.c_char_p),
        ("request_cache_key", ctypes.c_char_p),
        ("artifact_cache_key", ctypes.c_char_p),
        ("translation_cache_identity", ctypes.c_char_p),
        ("semantic_changed", ctypes.c_int),
        ("semantic_rewrites", ctypes.c_uint64),
        ("semantic_search_work", ctypes.c_uint64),
        ("semantic_proof_queries", ctypes.c_uint64),
        ("semantic_proof_conflicts", ctypes.c_uint64),
        ("semantic_proof_propagations", ctypes.c_uint64),
        ("semantic_proof_watch_visits", ctypes.c_uint64),
        ("semantic_function_pass_invocations", ctypes.c_uint64),
        ("semantic_max_rounds", ctypes.c_uint),
        ("semantic_stop", ctypes.c_uint32),
        ("semantic_proof", ctypes.c_uint32),
        ("llvm_optimization_pipeline_ran", ctypes.c_int),
        ("object_cache_identity_version", ctypes.c_uint32),
        ("object_pipeline_schema_version", ctypes.c_uint32),
    ]


class NeverDDevirtualizeFrameSlotV1(ctypes.Structure):
    """Entry-RSP-relative context hint; no initialization or alias assumption."""

    _fields_ = [
        ("offset", ctypes.c_int64),
        ("bytes", ctypes.c_uint16),
        ("reserved", ctypes.c_uint16),
    ]


class NeverDDevirtualizeOptionsV1(ctypes.Structure):
    """Exact layout of ``neverd_devirtualize_options_v1``."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("control_registers", ctypes.POINTER(ctypes.c_char_p)),
        ("control_register_count", ctypes.c_size_t),
        ("control_frame_slots", ctypes.POINTER(NeverDDevirtualizeFrameSlotV1)),
        ("control_frame_slot_count", ctypes.c_size_t),
        ("max_nodes", ctypes.c_uint32),
        ("max_contexts_per_address", ctypes.c_uint32),
        ("max_operations", ctypes.c_uint64),
        ("use_llvm", ctypes.c_int),
        ("no_opt", ctypes.c_int),
        ("reserved", ctypes.c_uint32),
    ]


class NeverDDevirtualizeOptionsV2(ctypes.Structure):
    """v1 base plus a refinement limit; zero selects the default of 16.

    Initialize ``base.struct_size`` with ``ctypes.sizeof(options)``.
    """

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV1),
        ("max_control_refinements", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32),
    ]


class NeverDDevirtualizeOptionsV3(ctypes.Structure):
    """v2 base plus control-field and solver-query limits; zero selects the
    defaults of 16 fields and 4096 queries.

    Initialize ``base.base.struct_size`` with ``ctypes.sizeof(options)``.
    """

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV2),
        ("max_control_fields", ctypes.c_uint32),
        ("max_solver_queries", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32),
    ]


class DevirtualizeFlagsV4(IntFlag):
    DISABLE_CONTROL_DISCOVERY = 1
    HAS_ENTRY_FRAME_BOUNDS = 2


class NeverDDevirtualizeOptionsV4(ctypes.Structure):
    """Frozen v3 prefix, chaining policy and unchecked entry-RSP bounds.

    Set ``base.base.base.struct_size`` to the complete size. Zero chaining
    disables it; bounds require the flag and the machine-state entry point.
    Without that flag both endpoints must be zero. The generated C retains
    the numeric nonwrapping precondition; this is not a runtime bounds check.
    """

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV3),
        ("max_chained_transfers", ctypes.c_uint32),
        ("flags", ctypes.c_uint32),
        ("entry_frame_begin", ctypes.c_int64),
        ("entry_frame_end", ctypes.c_int64),
    ]


class NeverDDevirtualizeOptionsV5(ctypes.Structure):
    """v4 prefix plus checked RSP alignment/residue (machine-state API only).

    Set ``base.base.base.base.struct_size`` to the complete size. Zero alignment
    means absent and requires zero residue. Otherwise alignment is a power of
    two, with residue smaller than alignment. Rejected roots return status 2
    before guest accesses or state writes. ``max_symbolic_nodes`` selects the
    per-node symbolic DAG budget; zero retains 262144.
    """

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV4),
        ("entry_frame_alignment", ctypes.c_uint32),
        ("entry_frame_residue", ctypes.c_uint32),
        ("max_symbolic_nodes", ctypes.c_uint32),
    ]


class DevirtualizeFlagsV6(IntFlag):
    EXTERNAL_STORES_DISJOINT_ENTRY_FRAME = 1


class NeverDDevirtualizeOptionsV6(ctypes.Structure):
    """v5 prefix plus an unchecked external-STORE/frame separation contract.

    Set ``base.base.base.base.base.struct_size`` to the complete size. The flag
    requires machine-state source and v4 entry-frame bounds. Each external
    STORE extent must avoid those bounds; no runtime alias check is added.
    """

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV5),
        ("flags", ctypes.c_uint32),
    ]


class DevirtualizeFlagsV7(IntFlag):
    STOP_CHAIN_AT_REPEAT = 1


class NeverDDevirtualizeOptionsV7(ctypes.Structure):
    """v6 prefix plus work budgets and an optional chain boundary strategy.

    Set ``base.base.base.base.base.base.struct_size`` to the complete size.
    Zero limits select 16384 evaluations and 65536 visits. Larger limits add
    work without changing source contracts or authorizing partial output.
    STOP_CHAIN_AT_REPEAT can reduce loop unrolling but lose correlations
    needed to resolve control. Flags default to zero; unknown flags reject.
    """

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV6),
        ("max_node_evaluations", ctypes.c_uint32),
        ("max_discovery_visits", ctypes.c_uint32),
        ("flags", ctypes.c_uint32),
    ]


class NeverDDevirtualizeOptionsV8(ctypes.Structure):
    """v7 prefix plus an ordinary-chain destination visit cap.

    Set ``base.base.base.base.base.base.base.struct_size`` to the full size.
    Count the initial cursor and chained transfer destinations, not sequential
    fallthrough. Zero adds no cap. The v7 stop flag still enforces one visit;
    zero total chain transfers makes both destination controls inactive.
    All inherited contracts apply; reserved must be zero.
    """

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV7),
        ("max_chained_visits_per_destination", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32),
    ]


class DevirtualizeFlagsV9(IntFlag):
    PROVE_STORE_RETURN_SLOT_SEPARATION = 1
    PROVE_STORE_FRAME_SEPARATION = 2


class NeverDDevirtualizeOptionsV9(ctypes.Structure):
    """v8 prefix plus per-store separation proof strategies.

    Set the v1 prefix's struct_size to the full size. Flags default to zero.
    Proofs share existing budgets and add no nonalias premise. Frame proofs
    require machine source and explicit v4 bounds. Reserved must be zero.
    """

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV8),
        ("flags", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32),
    ]


class DevirtualizeMachineSourceABI(IntEnum):
    SCALAR_V1 = 0
    QUERIES_V1 = 1
    QUERIES_XMM_V2 = 2


class NeverDDevirtualizeOptionsV10(ctypes.Structure):
    """v9 prefix plus an explicit machine-source storage layout.

    Set the v1 prefix's struct_size to the full size. Non-scalar layouts require
    machine source. Reserved must be zero. Earlier APIs ignore this tail.
    """

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV9),
        ("machine_source_abi", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32),
    ]


class NeverDDevirtualizeProducerHintV1(ctypes.Structure):
    """Candidate physical-point bit demand; no value or path is assumed."""

    _fields_ = [
        ("address", ctypes.c_uint64),
        ("offset", ctypes.c_uint64),
        ("demanded_bits", ctypes.c_uint64),
        ("bytes", ctypes.c_uint16),
        ("is_register", ctypes.c_uint8),
        ("reserved", ctypes.c_uint8 * 5),
    ]


class NeverDDevirtualizeOptionsV11(ctypes.Structure):
    """v10 prefix plus bounded candidate producer bit demands.

    Set the v1 prefix's struct_size to the full size. Keep the hint array alive
    through the call. The caller binds a saved set to the same physical image;
    the engine still re-proves every reachable edge. Reserved must be zero.
    """

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV10),
        ("producer_hints", ctypes.POINTER(NeverDDevirtualizeProducerHintV1)),
        ("producer_hint_count", ctypes.c_size_t),
        ("reserved", ctypes.c_uint64),
    ]


class NeverDDevirtualizePartitionHintV1(ctypes.Structure):
    """Physical successor and register range; no value or path is assumed."""

    _fields_ = [
        ("address", ctypes.c_uint64),
        ("register_offset", ctypes.c_uint64),
        ("bytes", ctypes.c_uint16),
        ("reserved", ctypes.c_uint8 * 6),
    ]


class NeverDDevirtualizeOptionsV12(ctypes.Structure):
    """v11 prefix plus bounded register partition candidates."""

    _fields_ = [
        ("base", NeverDDevirtualizeOptionsV11),
        ("partition_hints", ctypes.POINTER(NeverDDevirtualizePartitionHintV1)),
        ("partition_hint_count", ctypes.c_size_t),
        ("reserved", ctypes.c_uint64),
    ]


class NeverDSymbolicExploreOptions(ctypes.Structure):
    """Layout of ``neverd_symbolic_explore_options``."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("max_paths", ctypes.c_uint),
        ("max_steps", ctypes.c_uint),
        ("max_block_visits", ctypes.c_uint),
        ("include_expressions", ctypes.c_int),
    ]


class NeverDSolveConstraintsOptionsV2(ctypes.Structure):
    """Append-only budgets, model count and stop probe of constraint solving v2."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("models", ctypes.c_uint),
        ("max_conflicts", ctypes.c_uint64),
        ("max_propagations", ctypes.c_uint64),
        ("max_watch_visits", ctypes.c_uint64),
        ("max_gates", ctypes.c_uint64),
        ("cancel", CancelProbeCallback),
        ("context", ctypes.c_void_p),
    ]


class NeverDLowIRConcolicRegisterSeedV1(ctypes.Structure):
    """Frozen v1 entry-register seed range."""

    _fields_ = [
        ("offset", ctypes.c_uint64),
        ("value", ctypes.c_uint64),
        ("bytes", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32),
    ]


class NeverDLowIRConcolicOptionsV1(ctypes.Structure):
    """Append-only borrowed inputs and bounds for LowIR concolic v1."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        (
            "register_seeds",
            ctypes.POINTER(NeverDLowIRConcolicRegisterSeedV1),
        ),
        ("register_seed_count", ctypes.c_size_t),
        ("max_steps", ctypes.c_uint),
        ("max_block_visits", ctypes.c_uint),
        ("max_loop_iterations", ctypes.c_uint),
        ("max_flip_attempts", ctypes.c_uint),
        ("max_candidates", ctypes.c_uint),
        ("reserved", ctypes.c_uint32),
        ("solver_max_conflicts", ctypes.c_uint64),
        ("solver_max_propagations", ctypes.c_uint64),
        ("solver_max_watch_visits", ctypes.c_uint64),
        ("solver_max_gates", ctypes.c_uint64),
    ]


class NeverDSafetyOptions(ctypes.Structure):
    """Layout of ``neverd_safety_options``."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("max_paths", ctypes.c_uint),
        ("max_steps", ctypes.c_uint),
        ("max_loop", ctypes.c_uint),
        ("solver_conflicts", ctypes.c_ulonglong),
        ("sinks_path", ctypes.c_char_p),
        ("sources_path", ctypes.c_char_p),
        ("max_call_depth", ctypes.c_uint32),
        ("max_summary_iterations", ctypes.c_uint32),
    ]


class NeverDScanOptions(ctypes.Structure):
    """Layout of neverd_scan_options."""
    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("analysis", ctypes.POINTER(NeverDSafetyOptions)),
        ("analyzers", ctypes.c_uint),
        ("cancel", CancelProbeCallback),
        ("context", ctypes.c_void_p),
    ]


class NeverDSourcePatchMappingV1(ctypes.Structure):
    _fields_ = [
        ("symbol", ctypes.c_char_p),
        ("original_va", VirtualAddress),
    ]


class NeverDSourcePatchBindingV1(ctypes.Structure):
    _fields_ = [
        ("symbol", ctypes.c_char_p),
        ("kind", ctypes.c_uint32),
        ("original_va", VirtualAddress),
        ("size", ctypes.c_uint64),
    ]


class NeverDSourcePatchDependencyV1(ctypes.Structure):
    _fields_ = [
        ("library", ctypes.c_char_p),
        ("symbol", ctypes.c_char_p),
        ("kind", ctypes.c_uint32),
    ]


class NeverDBytePatchOptionsV1(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_size_t), ("address", ctypes.c_uint64),
        ("kind", ctypes.c_char_p), ("bytes", ctypes.c_char_p),
        ("text", ctypes.c_char_p), ("value", ctypes.c_uint64),
        ("size", ctypes.c_uint64), ("fill_nops", ctypes.c_int),
        ("allow_overlap", ctypes.c_int), ("dialect", ctypes.c_int),
        ("expected", ctypes.c_char_p), ("symbols", ctypes.c_char_p),
    ]


class NeverDBytePatchRowV1(ctypes.Structure):
    _fields_ = [
        ("file_offset", ctypes.c_uint64),
        ("address", VirtualAddress),
        ("size", ctypes.c_size_t),
        ("original", ctypes.POINTER(ctypes.c_uint8)),
        ("current", ctypes.POINTER(ctypes.c_uint8)),
        ("kind", ctypes.c_char_p),
    ]


class NeverDBytePatchSnapshotV1(ctypes.Structure):
    _fields_ = [
        ("row_count", ctypes.c_size_t),
        ("rows", ctypes.POINTER(NeverDBytePatchRowV1)),
    ]


class NeverDBytePatchRangeV1(ctypes.Structure):
    _fields_ = [("address", VirtualAddress), ("size", ctypes.c_size_t)]


class NeverDBytePatchRangeSnapshotV1(ctypes.Structure):
    _fields_ = [
        ("range_count", ctypes.c_size_t),
        ("ranges", ctypes.POINTER(NeverDBytePatchRangeV1)),
    ]


class NeverDAssembleOptionsV1(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_size_t), ("pc", ctypes.c_uint64),
        ("dialect", ctypes.c_int), ("mode", ctypes.c_int),
        ("text", ctypes.c_char_p), ("symbols", ctypes.c_char_p),
    ]


class NeverDSourcePatchOptionsV1(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("input_kind", ctypes.c_uint32),
        ("compiler", ctypes.c_uint32),
        ("language", ctypes.c_uint32),
        ("artifact", ctypes.c_uint32),
        ("mode", ctypes.c_uint32),
        ("strategy", ctypes.c_uint32),
        ("compiler_path", ctypes.c_char_p),
        ("source_name", ctypes.c_char_p),
        ("compiler_args", ctypes.POINTER(ctypes.c_char_p)),
        ("compiler_arg_count", ctypes.c_size_t),
        ("mappings", ctypes.POINTER(NeverDSourcePatchMappingV1)),
        ("mapping_count", ctypes.c_size_t),
        ("timeout_seconds", ctypes.c_uint32),
        ("bindings", ctypes.POINTER(NeverDSourcePatchBindingV1)),
        ("binding_count", ctypes.c_size_t),
        ("dependencies", ctypes.POINTER(NeverDSourcePatchDependencyV1)),
        ("dependency_count", ctypes.c_size_t),
    ]


class NeverDDriverOptionsV1(ctypes.Structure):
    """Exact layout of ``neverd_driver_options_v1`` (all budgets positive)."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("instruction_limit", ctypes.c_uint64),
        ("memory_limit", ctypes.c_uint64),
        ("event_limit", ctypes.c_uint64),
        ("timeout_milliseconds", ctypes.c_uint64),
        ("service_name", ctypes.c_char_p),
    ]


class NeverDModuleSetOptionsV1(ctypes.Structure):
    """Exact v1 source-catalogue options; no analysis session is required."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("configuration_json", ctypes.c_char_p),
        ("base_directory", ctypes.c_char_p),
    ]


class NeverDExecutionOptionsV1(ctypes.Structure):
    """Exact v1 persistent workload options, independent of analysis sessions."""

    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("module_set", ModuleSetHandle),
        ("configuration_json", ctypes.c_char_p),
    ]


class Ownership(Enum):
    """Memory/lifetime contract for a native result."""

    VALUE = "value"
    BORROWED_STRING = "borrowed_string"
    OWNED_STRING = "owned_string"
    OWNED_OBJECT = "owned_object"
    BORROWED_BUFFER = "borrowed_buffer"


_C_TYPES: dict[str, object] = {
    "int64_t": ctypes.c_int64,
    "void": None,
    "int": ctypes.c_int,
    "uint32_t": ctypes.c_uint32,
    "uint64_t": ctypes.c_uint64,
    "uint8_t *": ctypes.POINTER(ctypes.c_uint8),
    "const uint8_t *": ctypes.POINTER(ctypes.c_uint8),
    "size_t": ctypes.c_size_t,
    "unsigned": ctypes.c_uint,
    "unsigned short": ctypes.c_ushort,
    "long long": ctypes.c_longlong,
    "unsigned long long": ctypes.c_ulonglong,
    "neverd_session_t": SessionHandle,
    "neverd_session_t *": ctypes.POINTER(SessionHandle),
    "neverd_comparison_t": ComparisonHandle,
    "neverd_lineage_t": LineageHandle,
    "neverd_lineage_progress_t": LineageProgressCallback,
    "neverd_cancel_probe_fn": CancelProbeCallback,
    "neverd_comparison_progress_t": ComparisonProgressCallback,
    "neverd_module_set_t": ModuleSetHandle,
    "neverd_execution_t": ExecutionHandle,
    "const neverd_execution_options_v1 *": ctypes.POINTER(NeverDExecutionOptionsV1),
    "const neverd_module_set_options_v1 *": ctypes.POINTER(NeverDModuleSetOptionsV1),
    "neverd_va_t": VirtualAddress,
    "neverd_slot_t": ctypes.c_ulonglong,
    "neverd_output_language_t": ctypes.c_int,
    "neverd_proof_status_t": ctypes.c_uint32,
    "neverd_solver_backend_t": ctypes.c_uint64,
    "neverd_synthesis_outcome_t": ctypes.c_uint32,
    "neverd_optimization_stop_t": ctypes.c_uint32,
    "neverd_translate_object_format_t": ctypes.c_uint32,
    "neverd_translate_error_code_t": ctypes.c_uint32,
    "neverd_translate_semantic_stop_t": ctypes.c_uint32,
    "neverd_translate_proof_status_t": ctypes.c_uint32,
    "neverd_sanitize_status_t": ctypes.c_uint32,
    "const char *": ctypes.c_char_p,
    # Preserve the owned report address so callers can free it explicitly.
    "const char * *": ctypes.POINTER(ctypes.c_void_p),
    "const neverd_devirtualize_options_v1 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV1
    ),
    "const neverd_devirtualize_options_v2 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV2
    ),
    "const neverd_devirtualize_options_v3 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV3
    ),
    "const neverd_devirtualize_options_v4 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV4
    ),
    "const neverd_devirtualize_options_v5 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV5
    ),
    "const neverd_devirtualize_options_v6 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV6
    ),
    "const neverd_devirtualize_options_v7 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV7
    ),
    "const neverd_devirtualize_options_v8 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV8
    ),
    "const neverd_devirtualize_options_v9 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV9
    ),
    "const neverd_devirtualize_options_v10 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV10
    ),
    "const neverd_devirtualize_options_v11 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV11
    ),
    "const neverd_devirtualize_options_v12 *": ctypes.POINTER(
        NeverDDevirtualizeOptionsV12
    ),
    "unsigned char *": ctypes.POINTER(ctypes.c_ubyte),
    "const unsigned char *": ctypes.POINTER(ctypes.c_ubyte),
    "unsigned long long *": ctypes.POINTER(ctypes.c_ulonglong),
    "neverd_va_t *": ctypes.POINTER(ctypes.c_uint64),
    "const neverd_va_t *": ctypes.POINTER(ctypes.c_uint64),
    "const void *": ctypes.c_void_p,
    "void *": ctypes.c_void_p,
    "neverd_load_progress_fn": LoadProgressCallback,
    "neverd_metadata_visitor_fn": MetadataVisitorV1,
    "neverd_func_preview_fn": FunctionPreviewCallback,
    "ND_BytecodeDecoderV1": BytecodeDecoderV1,
    "const neverd_simplify_options *": ctypes.POINTER(NeverDSimplifyOptions),
    "neverd_simplify_result *": ctypes.POINTER(NeverDSimplifyResult),
    "const neverd_synthesize_options *": ctypes.POINTER(NeverDSynthesizeOptions),
    "neverd_synthesize_result *": ctypes.POINTER(NeverDSynthesizeResult),
    "const neverd_optimize_llvm_ir_options *": ctypes.POINTER(
        NeverDOptimizeLLVMOptions
    ),
    "neverd_optimize_llvm_ir_result *": ctypes.POINTER(NeverDOptimizeLLVMResult),
    "const neverd_translate_object_request_v1 *": ctypes.POINTER(
        NeverDTranslateObjectRequestV1
    ),
    "neverd_translate_object_result_v1 *": ctypes.POINTER(
        NeverDTranslateObjectResultV1
    ),
    "const neverd_symbolic_explore_options *": ctypes.POINTER(
        NeverDSymbolicExploreOptions
    ),
    "const neverd_solve_constraints_options_v2 *": ctypes.POINTER(
        NeverDSolveConstraintsOptionsV2
    ),
    "const neverd_lowir_concolic_options_v1 *": ctypes.POINTER(
        NeverDLowIRConcolicOptionsV1
    ),
    "const neverd_scan_options *": ctypes.POINTER(NeverDScanOptions),
    "const neverd_driver_options_v1 *": ctypes.POINTER(NeverDDriverOptionsV1),
    "const neverd_sanitize_options_v1 *": ctypes.POINTER(NeverDSanitizeOptionsV1),
    "neverd_sanitize_result_v1 *": ctypes.POINTER(NeverDSanitizeResultV1),
    "const neverd_byte_patch_options_v1 *": ctypes.POINTER(NeverDBytePatchOptionsV1),
    "const neverd_byte_patch_snapshot_v1 *": ctypes.POINTER(NeverDBytePatchSnapshotV1),
    "const neverd_byte_patch_range_snapshot_v1 *": ctypes.POINTER(NeverDBytePatchRangeSnapshotV1),
    "const neverd_assemble_options_v1 *": ctypes.POINTER(NeverDAssembleOptionsV1),
    "const neverd_source_patch_options_v1 *": ctypes.POINTER(
        NeverDSourcePatchOptionsV1
    ),
}


@dataclass(frozen=True, slots=True)
class FunctionSpec:
    name: str
    c_result: str
    c_arguments: tuple[str, ...]
    ownership: Ownership = Ownership.VALUE

    @property
    def restype(self) -> object:
        if self.ownership is Ownership.OWNED_STRING:
            # Preserve the original pointer so neverd_free_string can own it.
            return ctypes.c_void_p
        return _C_TYPES[self.c_result]

    @property
    def argtypes(self) -> tuple[object, ...]:
        return tuple(_C_TYPES[argument] for argument in self.c_arguments)


FUNCTION_SPECS: dict[str, FunctionSpec] = {}


def _declare(
    name: str,
    result: str,
    arguments: list[str],
    *,
    ownership: Ownership = Ownership.VALUE,
) -> None:
    if name in FUNCTION_SPECS:
        raise RuntimeError(f"duplicate NeverD ABI declaration: {name}")
    if result not in _C_TYPES:
        raise RuntimeError(f"unknown NeverD ABI result type: {result}")
    unknown = [argument for argument in arguments if argument not in _C_TYPES]
    if unknown:
        raise RuntimeError(f"unknown NeverD ABI argument types: {unknown}")
    if ownership is Ownership.OWNED_STRING and result != "const char *":
        raise RuntimeError(f"owned string declaration {name} has result {result}")
    if ownership is Ownership.BORROWED_BUFFER and result != "const unsigned char *":
        raise RuntimeError(f"borrowed buffer declaration {name} has result {result}")
    FUNCTION_SPECS[name] = FunctionSpec(
        name=name,
        c_result=result,
        c_arguments=tuple(arguments),
        ownership=ownership,
    )


_declare("neverd_session_create", "neverd_session_t", [])
_declare("neverd_session_destroy", "void", ["neverd_session_t"])
_declare("neverd_module_set_create_v1", "neverd_module_set_t",
         ["const neverd_module_set_options_v1 *", "const char * *"])
_declare("neverd_execution_create_v1", "neverd_execution_t",
         ["const neverd_execution_options_v1 *", "const char * *"])
_declare("neverd_execution_command_json", "const char *",
         ["neverd_execution_t", "const char *", "const char * *"],
         ownership=Ownership.OWNED_STRING)
_declare("neverd_execution_destroy", "int", ["neverd_execution_t", "const char * *"])
for _execution_report in ("state", "run", "inspect", "instances"):
    _declare(f"neverd_execution_{_execution_report}_json", "const char *",
             ["neverd_execution_t", "const char * *"], ownership=Ownership.OWNED_STRING)
for _execution_action in ("request_pause", "resume"):
    _declare(f"neverd_execution_{_execution_action}", "int",
             ["neverd_execution_t", "const char * *"])
for _execution_input in ("declare_binding", "supply", "invoke"):
    _declare(f"neverd_execution_{_execution_input}_json", "int",
             ["neverd_execution_t", "const char *", "const char * *"])
_declare("neverd_execution_read_memory", "int",
         ["neverd_execution_t", "uint64_t", "uint8_t *", "size_t", "const char * *"])
_declare("neverd_execution_write_memory", "int",
         ["neverd_execution_t", "uint64_t", "const uint8_t *", "size_t", "const char * *"])
_declare("neverd_execution_lookup_symbol_json", "const char *",
         ["neverd_execution_t", "const char *", "const char *", "const char * *"],
         ownership=Ownership.OWNED_STRING)
_declare("neverd_module_set_from_file", "neverd_module_set_t",
         ["const char *", "const char * *"])
_declare("neverd_module_set_destroy", "int", ["neverd_module_set_t", "const char * *"])
_declare("neverd_module_set_inspect_json", "const char *",
         ["neverd_module_set_t", "const char * *"], ownership=Ownership.OWNED_STRING)
_declare("neverd_module_set_add_json", "int",
         ["neverd_module_set_t", "const char *", "const char * *"])
_declare("neverd_module_set_revise_unprepared_json", "int",
         ["neverd_module_set_t", "const char *", "const char * *"])
_declare("neverd_module_set_prepare", "int",
         ["neverd_module_set_t", "const char *", "const char * *"])
_declare("neverd_module_set_prepare_eager", "int", ["neverd_module_set_t", "const char * *"])
_declare("neverd_module_set_attach_debug_json", "int",
         ["neverd_module_set_t", "const char *", "const char *", "const char * *"])
_declare("neverd_module_set_lookup_symbol_json", "const char *",
         ["neverd_module_set_t", "const char *", "const char *", "const char * *"],
         ownership=Ownership.OWNED_STRING)
_declare("neverd_session_load", "int", ["neverd_session_t", "const char *"])
_declare("neverd_session_load_cancellable", "int",
         ["neverd_session_t", "const char *", "neverd_cancel_probe_fn", "void *"])
_declare(
    "neverd_object_inspector_json_v1",
    "const char *",
    ["const char *", "const char *", "neverd_cancel_probe_fn", "void *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_model_scan_json_v1",
    "const char *",
    ["const char *", "const char *", "neverd_cancel_probe_fn", "void *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_model_rebuild_gguf_json_v1",
    "const char *",
    ["const char *", "const char *", "const char *", "neverd_cancel_probe_fn", "void *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_jvm_recover_json_v1",
    "const char *",
    ["const char *", "const char *", "neverd_cancel_probe_fn", "void *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_python_recover_json_v1",
    "const char *",
    ["const char *", "const char *", "int", "neverd_cancel_probe_fn", "void *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_python_export_native_json_v1",
    "const char *",
    ["const char *", "const char *", "unsigned", "const char *", "const char *",
     "neverd_cancel_probe_fn", "void *"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_lua_recover_json_v1", "const char *",
         ["const char *", "const char *", "neverd_cancel_probe_fn", "void *"],
         ownership=Ownership.OWNED_STRING)
_declare(
    "neverd_cil_recover_json_v1",
    "const char *",
    ["const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_vm_document_json_v1",
    "const char *",
    ["const char *", "const char *", "neverd_cancel_probe_fn", "void *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_wasm_recover_json_v1",
    "const char *",
    ["const char *", "const char *", "neverd_cancel_probe_fn", "void *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_identify_json",
    "const char *",
    ["const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_dyld_cache_images_json",
    "const char *",
    ["const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_pdb_reference_json",
    "const char *",
    ["const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_ida_database_json",
    "const char *",
    ["const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_dwarf_reference_json",
    "const char *",
    ["const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_symbol_table_reference_json",
    "const char *",
    ["const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_map_reference_json",
    "const char *",
    ["const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_session_set_analysis_cache_limit",
    "int",
    ["neverd_session_t", "size_t"],
)
_declare(
    "neverd_session_set_load_options",
    "int",
    ["neverd_session_t", "const char *"],
)
_declare(
    "neverd_session_load_options_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_load_options_save", "int", ["neverd_session_t"])
_declare(
    "neverd_session_restrict_function",
    "void",
    ["neverd_session_t", "neverd_va_t"],
)
_declare(
    "neverd_session_set_arm_function_mode",
    "int",
    ["neverd_session_t", "neverd_va_t", "int"],
)
_declare(
    "neverd_session_resolve_function_name_before_load",
    "neverd_va_t",
    ["neverd_session_t", "const char *", "const char *"],
)
_declare("neverd_session_is_loaded", "int", ["neverd_session_t"])
_declare(
    "neverd_analysis_section_add",
    "int",
    ["neverd_session_t", "const char *", "const unsigned char *", "size_t"],
)
_declare(
    "neverd_analysis_section_remove",
    "int",
    ["neverd_session_t", "const char *"],
)
_declare(
    "neverd_analysis_sections_json",
    "const char *",
    ["neverd_session_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_analysis_sections_import_json",
    "int",
    ["neverd_session_t", "const char *"],
)
_declare("neverd_session_analyze", "int", ["neverd_session_t"])
_declare(
    "neverd_session_file_path",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_session_input_sha256",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_sha256_hex",
    "const char *",
    ["const unsigned char *", "size_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_session_arch_name",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_session_format_name",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_session_is_64bit", "int", ["neverd_session_t"])
_declare("neverd_session_bitness", "int", ["neverd_session_t"])
_declare(
    "neverd_session_set_pdb_path",
    "void",
    ["neverd_session_t", "const char *"],
)
_declare(
    "neverd_session_set_pdb_path_ex",
    "int",
    ["neverd_session_t", "const char *", "int"],
)
_declare(
    "neverd_session_inspect_pdb_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_local_types_load_split_btf", "int", ["neverd_session_t", "const char *"])
_declare(
    "neverd_local_types_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_local_type_json",
    "const char *",
    ["neverd_session_t", "const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_local_types_source",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_local_types_declare",
    "const char *",
    ["neverd_session_t", "const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_local_types_forget",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_local_types_prepare", "int", ["neverd_session_t"])
_declare(
    "neverd_type_libraries_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_type_libraries_set",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_type_libraries_save", "int", ["neverd_session_t"])
_declare("neverd_type_libraries_load", "int", ["neverd_session_t"])
_declare(
    "neverd_local_types_fit_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_local_type_member_json",
    "const char *",
    [
        "neverd_session_t", "const char *", "long long",
        "unsigned long long", "const char *",
    ],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_func_type_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_func_preview",
    "int",
    ["neverd_session_t", "neverd_va_t", "const char *", "neverd_func_preview_fn", "void *"],
)
_declare(
    "neverd_source_type_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_types_convert",
    "const char *",
    ["const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_types_languages_json",
    "const char *",
    [],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_type_declarations_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_type_declarations_range_json",
    "const char *",
    ["neverd_session_t", "size_t", "size_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_type_declarations_save", "int", ["neverd_session_t"])
_declare("neverd_type_declarations_load", "int", ["neverd_session_t"])
_declare(
    "neverd_session_load_pdb",
    "int",
    ["neverd_session_t", "const char *"],
)
_declare(
    "neverd_session_load_pdb_ex",
    "int",
    ["neverd_session_t", "const char *", "int"],
)
_declare(
    "neverd_session_set_map_path",
    "void",
    ["neverd_session_t", "const char *"],
)
_declare(
    "neverd_session_set_source_symbolic",
    "void",
    ["neverd_session_t", "int"],
)
_declare(
    "neverd_session_set_map_path_ex",
    "int",
    ["neverd_session_t", "const char *", "int"],
)
_declare(
    "neverd_session_set_ida_database_path",
    "void",
    ["neverd_session_t", "const char *"],
)
_declare(
    "neverd_session_inspect_map_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_session_load_map",
    "int",
    ["neverd_session_t", "const char *", "int"],
)
_declare(
    "neverd_session_set_dwarf_path",
    "void",
    ["neverd_session_t", "const char *"],
)
_declare(
    "neverd_session_load_dwarf",
    "int",
    ["neverd_session_t", "const char *"],
)
_declare(
    "neverd_session_set_debug_info_enabled",
    "void",
    ["neverd_session_t", "int"],
)
_declare(
    "neverd_session_set_pdb_search",
    "void",
    ["neverd_session_t", "int"],
)
_declare(
    "neverd_session_set_dwarf_search",
    "void",
    ["neverd_session_t", "int"],
)
_declare(
    "neverd_session_set_map_search",
    "void",
    ["neverd_session_t", "int"],
)
_declare(
    "neverd_session_set_symbol_table",
    "void",
    ["neverd_session_t", "int"],
)
_declare(
    "neverd_session_set_symbol_path",
    "void",
    ["neverd_session_t", "const char *"],
)
_declare(
    "neverd_session_set_load_progress",
    "void",
    ["neverd_session_t", "neverd_load_progress_fn", "void *"],
)
_declare(
    "neverd_session_debug_info_kind",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_session_debug_info_path",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_session_debug_info_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_func_count", "int", ["neverd_session_t"])
_declare("neverd_func_entry", "neverd_va_t", ["neverd_session_t", "int"])
_declare("neverd_func_size", "int", ["neverd_session_t", "int"])
_declare("neverd_session_discover_functions", "int", ["neverd_session_t"])
_declare("neverd_session_discover_functions_cancellable", "int",
         ["neverd_session_t", "neverd_cancel_probe_fn", "void *"])
_declare("neverd_session_discover_functions_step", "int", ["neverd_session_t"])
_declare(
    "neverd_func_name",
    "const char *",
    ["neverd_session_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_function_presentation_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_metadata_items_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_visit_metadata_items",
    "int",
    ["neverd_session_t", "neverd_va_t", "int", "neverd_metadata_visitor_fn",
     "void *", "neverd_va_t *"],
)
_declare(
    "neverd_disasm_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_disasm_json_ex",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int", "unsigned"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_function_disasm_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "neverd_va_t", "int", "unsigned"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_instruction_ir_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_code_refs_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_pointer_refs_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_candidate_pointer_refs_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_switches_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_pointer_at",
    "int",
    ["neverd_session_t", "neverd_va_t", "neverd_va_t *", "neverd_va_t *"],
)
_declare(
    "neverd_prepare_function",
    "int",
    ["neverd_session_t", "neverd_va_t"],
)
_declare(
    "neverd_forget_function_analysis",
    "int",
    ["neverd_session_t", "neverd_va_t"],
)
_declare(
    "neverd_prepare_function_view",
    "int",
    ["neverd_session_t", "neverd_va_t", "const char *"],
)
_declare(
    "neverd_warm_functions_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_warm_initial_view_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_prepare_call_summaries_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_call_summaries_held",
    "int",
    ["neverd_session_t"],
)
_declare(
    "neverd_user_reads",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_user_reads_hold",
    "int",
    ["neverd_session_t", "const char *"],
)
_declare(
    "neverd_user_reads_renamed_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_user_facts_analysis_reads_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_prefill_callees_json",
    "const char *",
    ["neverd_session_t", "int", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_decompile",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_decompile_image_view",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_decompile_precall_v6",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_decompile_llvm",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_decompile_llvm_ex",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_objc_methods_json",
    "const char *",
    ["neverd_session_t", "size_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_objc_methods_summary_json",
    "const char *",
    ["neverd_session_t", "size_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_swift_methods_json",
    "const char *",
    ["neverd_session_t", "const char *", "size_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_ir_low",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_ir_med",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_ir_high",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_ir_llvm",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_ir_view_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "const char *", "size_t", "size_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_ir_view_ex_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "const char *", "size_t", "size_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_func_find_by_name", "int", ["neverd_session_t", "const char *"])
_declare("neverd_func_find_by_addr", "int", ["neverd_session_t", "neverd_va_t"])
_declare(
    "neverd_read_bytes",
    "int",
    ["neverd_session_t", "neverd_va_t", "unsigned char *", "int"],
)
_declare(
    "neverd_imports_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_import_slots_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
UNWIND_FRAME_QUERY = "neverd_unwind_frame_json"
_declare(
    UNWIND_FRAME_QUERY,
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_function_chunks_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_exports_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_segments_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_strings_json",
    "const char *",
    ["neverd_session_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_string_at",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_strings_ex_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_strings_page_json",
    "const char *",
    ["neverd_session_t", "const char *", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_string_encodings_json",
    "const char *",
    [],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_string_refs_json",
    "const char *",
    ["neverd_session_t", "const char *", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_embedded_objects_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_computed_strings_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_fold_case",
    "const char *",
    ["const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_demangle",
    "const char *",
    ["const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_decode_text_json",
    "const char *",
    ["const unsigned char *", "int", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_xrefs_to_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_xrefs_from_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_cxx_classes_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_call_arguments_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_cfg_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_symbolic_explore_json",
    "const char *",
    [
        "neverd_session_t",
        "neverd_va_t",
        "const neverd_symbolic_explore_options *",
    ],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_solve_constraints_json_v1",
    "const char *",
    ["const char *", "unsigned"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_emulation_features_v1", "uint32_t", [])
_declare(
    "neverd_solve_constraints_json_v2",
    "const char *",
    ["const char *", "unsigned", "const neverd_solve_constraints_options_v2 *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_emulate_driver_json",
    "const char *",
    ["neverd_session_t", "const char *", "const neverd_driver_options_v1 *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_emulate_process_json",
    "const char *",
    ["neverd_session_t", "const char *", "const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_elf_dependencies_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_unpack_json",
    "const char *",
    ["neverd_session_t", "const char *", "const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_emulate_driver_backend_json",
    "const char *",
    [
        "neverd_session_t", "const char *", "const char *",
        "const neverd_driver_options_v1 *", "const char *", "const char *",
    ],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_emulate_driver_scenario_json",
    "const char *",
    [
        "neverd_session_t",
        "const char *",
        "const char *",
        "const neverd_driver_options_v1 *",
    ],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_lowir_concolic_json_v1",
    "const char *",
    [
        "neverd_session_t",
        "neverd_va_t",
        "const neverd_lowir_concolic_options_v1 *",
    ],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_session_scan_json", "const char *",
    ["neverd_session_t", "const neverd_scan_options *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_session_data_ptr_scan_json", "const char *",
    ["neverd_session_t", "neverd_cancel_probe_fn", "void *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_sanitize_status_name",
    "const char *",
    ["neverd_sanitize_status_t"],
    ownership=Ownership.BORROWED_STRING,
)
_declare("neverd_sanitize_publication_abi_version", "uint32_t", [])
_declare(
    "neverd_session_sanitize",
    "int",
    [
        "neverd_session_t",
        "const char *",
        "const neverd_sanitize_options_v1 *",
        "neverd_sanitize_result_v1 *",
    ],
)
_declare(
    "neverd_patch_from_ir",
    "int",
    ["neverd_session_t", "const char *", "int", "const char *"],
)
_declare(
    "neverd_patch_from_c",
    "int",
    ["neverd_session_t", "const char *", "neverd_va_t", "const char *"],
)
_declare(
    "neverd_patch_source",
    "int",
    ["neverd_session_t", "const void *", "size_t",
     "const neverd_source_patch_options_v1 *", "const char *"],
)
_declare(
    "neverd_patch_source_report",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
for _patch_function in ("neverd_byte_patch_preview", "neverd_byte_patch_apply"):
    _declare(_patch_function, "const char *", ["neverd_session_t", "const neverd_byte_patch_options_v1 *"], ownership=Ownership.OWNED_STRING)
for _patch_function in ("neverd_byte_patches_save", "neverd_byte_patches_load"):
    _declare(_patch_function, "int", ["neverd_session_t"])
_declare("neverd_byte_patch_revert", "int", ["neverd_session_t", "neverd_va_t", "uint64_t"])
_declare("neverd_byte_patches_export", "int", ["neverd_session_t", "const char *", "int"])
_declare("neverd_byte_patches_json", "const char *", ["neverd_session_t"], ownership=Ownership.OWNED_STRING)
_declare("neverd_byte_patches_snapshot_v1", "const neverd_byte_patch_snapshot_v1 *",
         ["neverd_session_t"], ownership=Ownership.OWNED_OBJECT)
_declare("neverd_byte_patch_snapshot_free_v1", "void",
         ["const neverd_byte_patch_snapshot_v1 *"])
_declare("neverd_byte_patch_ranges_snapshot_v1", "const neverd_byte_patch_range_snapshot_v1 *",
         ["neverd_session_t"], ownership=Ownership.OWNED_OBJECT)
_declare("neverd_byte_patch_range_snapshot_free_v1", "void",
         ["const neverd_byte_patch_range_snapshot_v1 *"])
_declare("neverd_byte_patch_ranges_json", "const char *", ["neverd_session_t"], ownership=Ownership.OWNED_STRING)
_declare("neverd_byte_patch_context_json", "const char *", ["neverd_session_t", "neverd_va_t"], ownership=Ownership.OWNED_STRING)
_declare("neverd_byte_patch_source_target_json", "const char *", ["neverd_session_t", "neverd_va_t", "const char *", "size_t", "int64_t"], ownership=Ownership.OWNED_STRING)
_declare("neverd_byte_patch_source_preview_json", "const char *", ["neverd_session_t", "neverd_va_t", "const char *", "const neverd_byte_patch_options_v1 *"], ownership=Ownership.OWNED_STRING)
_declare("neverd_source_patch_context_json", "const char *", ["neverd_session_t", "neverd_va_t"], ownership=Ownership.OWNED_STRING)
_declare("neverd_assemble_json", "const char *", ["neverd_session_t", "const neverd_assemble_options_v1 *"], ownership=Ownership.OWNED_STRING)

_declare("neverd_set_inst_substitution", "void", ["neverd_session_t", "int", "int"])
_declare("neverd_patch_substitution_count", "int", ["neverd_session_t"])
_declare("neverd_set_constant_encryption", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_constant_encryption_count", "int", ["neverd_session_t"])
_declare("neverd_set_opaque_predicate", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_opaque_predicate_count", "int", ["neverd_session_t"])
_declare("neverd_set_control_flow_flattening", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_control_flow_flattening_count", "int", ["neverd_session_t"])
_declare("neverd_set_bogus_control_flow", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_bogus_control_flow_count", "int", ["neverd_session_t"])
_declare("neverd_set_indirect_branch", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_indirect_branch_count", "int", ["neverd_session_t"])
_declare("neverd_set_indirect_call", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_indirect_call_count", "int", ["neverd_session_t"])
_declare("neverd_set_mba", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_mba_count", "int", ["neverd_session_t"])
_declare("neverd_set_indirect_global", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_indirect_global_count", "int", ["neverd_session_t"])
_declare("neverd_set_value_launder", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_value_launder_count", "int", ["neverd_session_t"])
_declare("neverd_set_constant_pooling", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_constant_pooling_count", "int", ["neverd_session_t"])
_declare("neverd_set_bit_masking", "void", ["neverd_session_t", "int"])
_declare("neverd_patch_bit_masking_count", "int", ["neverd_session_t"])
_declare("neverd_set_text_section", "void", ["neverd_session_t", "const char *"])
_declare(
    "neverd_patch_output_path",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_patch_code_size", "unsigned long long", ["neverd_session_t"])
_declare("neverd_patch_trampoline_count", "int", ["neverd_session_t"])
_declare(
    "neverd_last_error",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_free_string", "void", ["const char *"])
_declare("neverd_session_file_size", "unsigned long long", ["neverd_session_t"])
_declare("neverd_session_base_addr", "neverd_va_t", ["neverd_session_t"])
_declare("neverd_session_entry_addr", "neverd_va_t", ["neverd_session_t"])
_declare(
    "neverd_session_load_diagnostics_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_session_segment_count", "int", ["neverd_session_t"])
_declare("neverd_session_section_count", "int", ["neverd_session_t"])
_declare("neverd_session_import_count", "int", ["neverd_session_t"])
_declare("neverd_session_export_count", "int", ["neverd_session_t"])
_declare("neverd_session_symbol_count", "int", ["neverd_session_t"])
_declare(
    "neverd_hex_dump",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_hex_dump_ex",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "int", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_annotation_set", "void", ["neverd_session_t", "neverd_va_t", "const char *"]
)
_declare("neverd_annotation_remove", "void", ["neverd_session_t", "neverd_va_t"])
_declare(
    "neverd_annotation_get",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_annotations_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_annotations_save", "int", ["neverd_session_t"])
_declare(
    "neverd_project_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_project_record", "int", ["neverd_session_t"])
_declare("neverd_annotations_load", "int", ["neverd_session_t"])
_declare(
    "neverd_diff_functions",
    "const char *",
    ["neverd_session_t", "neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_diff_decompile",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_rename_func", "int", ["neverd_session_t", "const char *", "const char *"]
)
_declare(
    "neverd_name_check", "int", ["neverd_session_t", "neverd_va_t", "const char *"]
)
_declare("neverd_names_prepare", "int", ["neverd_session_t"])
_declare(
    "neverd_ida_import_json",
    "const char *",
    ["neverd_session_t", "const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_interop_import_json",
    "const char *",
    ["neverd_session_t", "const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_interop_export_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_rename_addr", "int", ["neverd_session_t", "neverd_va_t", "const char *"]
)
_declare(
    "neverd_renames_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_renames_save", "int", ["neverd_session_t"])
_declare("neverd_renames_load", "int", ["neverd_session_t"])
_declare(
    "neverd_rename_original",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_rename_take",
    "int",
    ["neverd_session_t", "neverd_va_t", "const char *"],
)
_declare("neverd_func_create", "int", ["neverd_session_t", "neverd_va_t"])
_declare("neverd_func_delete", "int", ["neverd_session_t", "neverd_va_t"])
_declare(
    "neverd_func_edit", "int", ["neverd_session_t", "neverd_va_t", "const char *"]
)
_declare(
    "neverd_func_attributes_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_functions_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_functions_range_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_functions_save", "int", ["neverd_session_t"])
_declare("neverd_functions_load", "int", ["neverd_session_t"])
_declare(
    "neverd_item_set", "int", ["neverd_session_t", "neverd_va_t", "const char *"]
)
_declare("neverd_item_clear", "int", ["neverd_session_t", "neverd_va_t"])
_declare(
    "neverd_items_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_items_range_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_items_save", "int", ["neverd_session_t"])
_declare("neverd_items_load", "int", ["neverd_session_t"])
_declare(
    "neverd_operand_format_set",
    "int",
    ["neverd_session_t", "neverd_va_t", "int", "const char *"],
)
_declare(
    "neverd_operand_formats_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_operand_formats_save", "int", ["neverd_session_t"])
_declare("neverd_operand_formats_load", "int", ["neverd_session_t"])
_declare(
    "neverd_callgraph_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_call_paths_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_call_tree_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_resolve_addr",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_search_bytes",
    "const char *",
    ["neverd_session_t", "const unsigned char *", "int", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_search_string",
    "const char *",
    ["neverd_session_t", "const char *", "int", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_search_page",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_register_flow_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "neverd_va_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_stack_frame_json",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_enum_value_json",
    "const char *",
    ["neverd_session_t", "const char *", "const char *", "unsigned", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_sections_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_symbols_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_data_symbols_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_data_symbols_page_json",
    "const char *",
    ["neverd_session_t", "uint64_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_relocs_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_headers_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_linux_config_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_linux_kernel_exports_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_linux_module_imports_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_linux_modinfo_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_entrypoints_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_dashboard_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_apply_signatures", "int", ["neverd_session_t", "const char *"])
_declare("neverd_auto_apply_signatures", "int", ["neverd_session_t", "const char *"])
_declare("neverd_apply_signature_file", "int", ["neverd_session_t", "const char *"])
_declare("neverd_sig_match_count", "int", ["neverd_session_t"])
_declare(
    "neverd_sig_matches_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_lift_module",
    "const char *",
    ["neverd_session_t", "const char *", "int", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_lift_to_obj", "int", ["neverd_session_t", "const char *", "int", "int"]
)
_declare(
    "neverd_roundtrip_ir",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_roundtrip_obj",
    "const unsigned char *",
    ["neverd_session_t", "unsigned long long *"],
    ownership=Ownership.BORROWED_BUFFER,
)
_declare("neverd_roundtrip_func_count", "int", ["neverd_session_t"])
_declare(
    "neverd_roundtrip_func_name",
    "const char *",
    ["neverd_session_t", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_roundtrip_func_offset", "unsigned long long", ["neverd_session_t", "int"]
)
_declare(
    "neverd_roundtrip_func_size", "unsigned long long", ["neverd_session_t", "int"]
)
_declare("neverd_roundtrip_func_param_count", "int", ["neverd_session_t", "int"])
_declare(
    "neverd_lift_dump",
    "const char *",
    ["neverd_session_t", "const char *", "int", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_patch_full",
    "int",
    [
        "neverd_session_t",
        "const char *",
        "const char *",
        "int",
        "int",
        "int",
        "int",
        "int",
    ],
)
_declare(
    "neverd_x64_continuation_source_v1",
    "const char *",
    ["neverd_session_t", "const char *", "size_t", "int", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_x64_continuation_source_with_observation_v1",
    "const char *",
    ["neverd_session_t", "const char *", "size_t", "const char *",
     "size_t", "int", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_x64_paged_return_entry_source_v1",
    "const char *",
    ["neverd_session_t", "neverd_va_t", "const char *", "size_t", "int",
     "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_x86_legacy_source_v1",
    "const char *",
    ["neverd_session_t", "const char *", "size_t", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_decompile_all",
    "const char *",
    ["neverd_session_t", "const char *", "int", "int", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_decompile_all_ex",
    "const char *",
    ["neverd_session_t", "const char *", "neverd_output_language_t", "int", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_fast_decompile",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_fast_decompile_function",
    "const char *",
    ["neverd_session_t", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_prepare_fast_view",
    "int",
    ["neverd_session_t"],
)
_declare(
    "neverd_decompile_functions",
    "const char *",
    [
        "neverd_session_t",
        "const char *",
        "neverd_output_language_t",
        "const neverd_va_t *",
        "int",
    ],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_evm_set_strict", "void", ["neverd_session_t", "int"])
_declare("neverd_evm_set_hardfork", "int", ["neverd_session_t", "const char *"])
_declare("neverd_sbf_set_strict", "void", ["neverd_session_t", "int"])
_declare("neverd_sbf_set_version", "int", ["neverd_session_t", "const char *"])
_declare("neverd_sbf_set_idl", "int", ["neverd_session_t", "const char *"])
_declare("neverd_sbf_set_cluster", "int", ["neverd_session_t", "const char *"])
_declare("neverd_sbf_set_slot", "void", ["neverd_session_t", "neverd_slot_t"])
_declare("neverd_sbf_set_loader", "int", ["neverd_session_t", "const char *"])
_declare("neverd_sbf_set_purpose", "int", ["neverd_session_t", "const char *"])
_declare("neverd_inject_hello", "int", ["neverd_session_t"])
_declare(
    "neverd_disasm_text",
    "const char *",
    ["neverd_session_t", "const char *", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_xrefs_scan",
    "const char *",
    ["neverd_session_t", "const char *", "neverd_va_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_cfg_dot",
    "const char *",
    ["neverd_session_t", "const char *", "const char *", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_bench_run",
    "const char *",
    ["neverd_session_t", "const char *", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_bench_decode",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_sig_compute_crc16", "unsigned short", ["const unsigned char *", "int"])
_declare("neverd_plugins_load_dir", "int", ["neverd_session_t", "const char *"])
_declare("neverd_plugins_load_file", "int", ["neverd_session_t", "const char *"])
_declare(
    "neverd_plugins_list_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_plugins_init", "void", ["neverd_session_t"])
_declare("neverd_plugins_term", "void", ["neverd_session_t"])
_declare("neverd_plugins_run", "int", ["neverd_session_t", "const char *", "int"])
_declare(
    "neverd_plugins_architecture_json_v1",
    "const char *",
    ["neverd_session_t", "const char *", "const unsigned char *", "size_t",
     "const char *", "size_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_plugins_count", "int", ["neverd_session_t"])
_declare("neverd_plugins_dispatch_event", "void", ["neverd_session_t", "const void *"])
_declare(
    "neverd_simplify_expr",
    "int",
    [
        "const char *",
        "const neverd_simplify_options *",
        "neverd_simplify_result *",
    ],
)
_declare("neverd_simplify_result_dispose", "void", ["neverd_simplify_result *"])
_declare(
    "neverd_simplify_expr_json",
    "const char *",
    ["const char *", "unsigned", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_proof_status_name",
    "const char *",
    ["neverd_proof_status_t"],
    ownership=Ownership.BORROWED_STRING,
)
_declare("neverd_solver_backend_available", "int", ["neverd_solver_backend_t"])
_declare(
    "neverd_synthesis_outcome_name",
    "const char *",
    ["neverd_synthesis_outcome_t"],
    ownership=Ownership.BORROWED_STRING,
)
_declare(
    "neverd_synthesize_expr",
    "int",
    [
        "const char *",
        "const neverd_synthesize_options *",
        "neverd_synthesize_result *",
    ],
)
_declare("neverd_synthesize_result_dispose", "void", ["neverd_synthesize_result *"])
_declare(
    "neverd_bytecode_recover_json_v1",
    "const char *",
    ["const unsigned char *", "size_t", "const char *", "size_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_bytecode_recover_decoder_json_v1",
    "const char *",
    ["const unsigned char *", "size_t", "const char *", "size_t",
     "ND_BytecodeDecoderV1", "void *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_synthesize_expr_json_v1",
    "const char *",
    ["const char *", "const neverd_synthesize_options *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_optimization_stop_name",
    "const char *",
    ["neverd_optimization_stop_t"],
    ownership=Ownership.BORROWED_STRING,
)
_declare(
    "neverd_optimize_llvm_ir",
    "int",
    [
        "const char *",
        "const neverd_optimize_llvm_ir_options *",
        "neverd_optimize_llvm_ir_result *",
    ],
)
_declare(
    "neverd_optimize_llvm_ir_result_dispose",
    "void",
    ["neverd_optimize_llvm_ir_result *"],
)
_declare(
    "neverd_optimize_llvm_ir_json_v1",
    "const char *",
    ["const char *", "const neverd_optimize_llvm_ir_options *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_x87_capabilities_json",
    "const char *",
    ["neverd_session_t"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_cpu_capabilities_json",
    "const char *",
    ["neverd_session_t", "const char *", "int"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_c_support_file",
    "const char *",
    ["const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_instruction_help_json",
    "const char *",
    ["neverd_session_t", "const char *", "const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_instruction_help_list_json",
    "const char *",
    ["neverd_session_t", "const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_ir_help_json",
    "const char *",
    ["neverd_session_t", "const char *", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_ir_help_list_json",
    "const char *",
    ["neverd_session_t", "const char *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_translate_error_code_name",
    "const char *",
    ["neverd_translate_error_code_t"],
    ownership=Ownership.BORROWED_STRING,
)
_declare(
    "neverd_translate_x86_64_block_to_aarch64_object_v1",
    "int",
    [
        "const neverd_translate_object_request_v1 *",
        "neverd_translate_object_result_v1 *",
    ],
)
_declare(
    "neverd_translate_object_result_dispose",
    "void",
    ["neverd_translate_object_result_v1 *"],
)
_declare(
    "neverd_devirtualize_source_v1",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v1 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v1",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v1 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_source_v2",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v2 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v2",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v2 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_source_v3",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v3 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v3",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v3 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_source_v4",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v4 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v4",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v4 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)

_declare(
    "neverd_devirtualize_source_v5",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v5 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_source_v6",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v6 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_source_v7",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v7 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_source_v8",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v8 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_source_v9",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v9 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v5",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v5 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v6",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v6 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v7",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v7 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v8",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v8 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v9",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v9 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_source_v10",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v10 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v10",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v10 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_source_v11",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v11 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v11",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v11 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_source_v12",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v12 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare(
    "neverd_devirtualize_machine_source_v12",
    "const char *",
    ["neverd_session_t", "neverd_va_t",
     "const neverd_devirtualize_options_v12 *", "const char * *"],
    ownership=Ownership.OWNED_STRING,
)
_declare("neverd_comparison_create", "neverd_comparison_t", [])
_declare("neverd_comparison_destroy", "void", ["neverd_comparison_t"])
_declare("neverd_comparison_cancel", "void", ["neverd_comparison_t"])
_declare("neverd_comparison_run", "int",
         ["neverd_comparison_t", "neverd_session_t", "neverd_session_t",
          "const char *", "neverd_comparison_progress_t", "void *"])
_declare("neverd_comparison_run_owned", "int",
         ["neverd_comparison_t", "neverd_session_t *", "neverd_session_t *",
          "const char *", "neverd_comparison_progress_t", "void *"])
_declare("neverd_comparison_restore_json_with_progress", "int",
         ["neverd_comparison_t", "const char *", "neverd_comparison_progress_t", "void *"])
_declare("neverd_comparison_override_json_with_progress", "int",
         ["neverd_comparison_t", "const char *", "neverd_comparison_progress_t", "void *"])
for _comparison_report in ("status_json", "last_error", "summary_json", "export_json"):
    _declare(f"neverd_comparison_{_comparison_report}", "const char *",
             ["neverd_comparison_t"], ownership=Ownership.OWNED_STRING)
for _comparison_page in (
    "functions", "function_page", "source_page", "source_difference", "graph", "observations",
    "owned_scalar_validation", "reviews", "regions", "region_page",
    "flow_regions", "dataflow", "slice", "impact",
):
    _declare(f"neverd_comparison_{_comparison_page}_json", "const char *",
             ["neverd_comparison_t", "const char *"], ownership=Ownership.OWNED_STRING)
_declare("neverd_comparison_function_json", "const char *",
         ["neverd_comparison_t", "int", "neverd_va_t"], ownership=Ownership.OWNED_STRING)
_declare("neverd_comparison_scalar_validation_json", "const char *",
         ["neverd_comparison_t", "neverd_session_t", "neverd_session_t", "const char *"],
         ownership=Ownership.OWNED_STRING)
for _comparison_action in ("restore", "review_record", "override"):
    _declare(f"neverd_comparison_{_comparison_action}_json", "int",
             ["neverd_comparison_t", "const char *"])
for _comparison_history in ("undo", "redo"):
    _declare(f"neverd_comparison_{_comparison_history}", "int", ["neverd_comparison_t"])
    _declare(f"neverd_comparison_{_comparison_history}_with_progress", "int",
             ["neverd_comparison_t", "neverd_comparison_progress_t", "void *"])
_declare("neverd_comparison_validate_inputs", "int",
         ["neverd_comparison_t", "neverd_session_t", "neverd_session_t"])

_declare("neverd_lineage_create", "neverd_lineage_t", [])
for _lineage_action in ("destroy", "cancel"):
    _declare(f"neverd_lineage_{_lineage_action}", "void", ["neverd_lineage_t"])
for _lineage_read in ("status_json", "last_error", "summary_json"):
    _declare(f"neverd_lineage_{_lineage_read}", "const char *",
             ["neverd_lineage_t"], ownership=Ownership.OWNED_STRING)
_declare("neverd_lineage_load_json", "int",
         ["neverd_lineage_t", "const char *", "const char *",
          "neverd_lineage_progress_t", "void *"])
_declare("neverd_lineage_edit_releases_json", "int",
         ["neverd_lineage_t", "const char *", "const char *",
          "neverd_lineage_progress_t", "void *"])
for _lineage_query in ("query_json", "report_json"):
    _declare(f"neverd_lineage_{_lineage_query}", "const char *",
             ["neverd_lineage_t", "const char *", "neverd_lineage_progress_t", "void *"],
             ownership=Ownership.OWNED_STRING)
_declare("neverd_lineage_export_json", "const char *",
         ["neverd_lineage_t", "neverd_lineage_progress_t", "void *"],
         ownership=Ownership.OWNED_STRING)

_declare("neverd_version", "const char *", [], ownership=Ownership.OWNED_STRING)
_declare("neverd_project_name", "const char *", [], ownership=Ownership.OWNED_STRING)
_declare("neverd_version_number", "const char *", [], ownership=Ownership.OWNED_STRING)


__all__ = [
    "AddressChangedData",
    "BinaryLoadedData",
    "CancelProbeCallback",
    "ComparisonHandle",
    "ComparisonProgressCallback",
    "EventData",
    "EventType",
    "FUNCTION_SPECS",
    "FunctionSelectedData",
    "FunctionSpec",
    "NeverDEvent",
    "NeverDDriverOptionsV1",
    "NeverDModuleSetOptionsV1",
    "ModuleSetHandle",
    "ExecutionHandle",
    "NeverDExecutionOptionsV1",
    "NeverDDevirtualizeFrameSlotV1",
    "NeverDDevirtualizeOptionsV1",
    "NeverDDevirtualizeOptionsV2",
    "NeverDDevirtualizeOptionsV3",
    "NeverDDevirtualizeOptionsV4",
    "NeverDDevirtualizeOptionsV5",
    "NeverDDevirtualizeOptionsV6",
    "NeverDDevirtualizeOptionsV7",
    "NeverDDevirtualizeOptionsV8",
    "NeverDDevirtualizeOptionsV9",
    "DevirtualizeFlagsV9",
    "NeverDDevirtualizeOptionsV10",
    "NeverDDevirtualizeProducerHintV1",
    "NeverDDevirtualizeOptionsV11",
    "NeverDDevirtualizePartitionHintV1",
    "NeverDDevirtualizeOptionsV12",
    "DevirtualizeMachineSourceABI",
    "DevirtualizeFlagsV6",
    "DevirtualizeFlagsV7",
    "DevirtualizeFlagsV4",
    "NeverDPlugin",
    "NeverDOptimizeLLVMOptions",
    "NeverDOptimizeLLVMResult",
    "NeverDLowIRConcolicOptionsV1",
    "NeverDLowIRConcolicRegisterSeedV1",
    "NeverDSafetyOptions",
    "NeverDScanOptions",
    "NeverDSanitizeOptionsV1",
    "NeverDSanitizeResultV1",
    "NeverDSimplifyOptions",
    "NeverDSimplifyResult",
    "NeverDSynthesizeOptions",
    "NeverDSynthesizeResult",
    "NeverDSymbolicExploreOptions",
    "NeverDTranslateObjectRequestV1",
    "NeverDTranslateObjectResultV1",
    "OutputLanguage",
    "LLVMOptimizationLevel",
    "OptimizationMode",
    "OptimizationStop",
    "Ownership",
    "PatchAppliedData",
    "PluginEventCallback",
    "PluginInitCallback",
    "PluginRunCallback",
    "PluginTermCallback",
    "PluginType",
    "ProofStatus",
    "SanitizePublicationGuarantee",
    "SanitizePublicationNamespace",
    "SanitizePublicationOperandBinding",
    "SanitizePublicationOutcome",
    "SanitizeStatus",
    "SanitizeStrategy",
    "SessionHandle",
    "SimplifyEvidence",
    "SimplifyOutcome",
    "SynthesisOutcome",
    "TranslationErrorCode",
    "TranslationObjectFormat",
    "TranslationProofStatus",
    "TranslationSemanticStop",
    "VirtualAddress",
]
