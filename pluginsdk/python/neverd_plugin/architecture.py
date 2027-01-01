"""Processor plugins shared by workbench sessions and standalone queries.

The author selects instruction boundaries, text and scalar LowIR operations.
Only the native bytecode decoder decides reachability and validates semantics.
"""

from __future__ import annotations

from abc import ABC, abstractmethod
from dataclasses import asdict, dataclass, field
import json
import re
from typing import Any, Callable, Literal, Mapping, TypeAlias

from ._limits import (
    MAX_BYTECODE_INSTRUCTION_BYTES,
    MAX_BYTECODE_INSTRUCTIONS,
    MAX_BYTECODE_RECOVERY_INPUT_BYTES,
    MAX_BYTECODE_REGISTER_BYTES,
)
from .api import NeverDError
from .bytecode import BytecodeOutput, recover_bytecode_with_decoder
from .ffi import HostAPI


@dataclass(frozen=True)
class Register:
    """A canonical state field, or a precise view used by one operation."""

    name: str
    offset: int
    size: int

    def view(self, size: int, offset: int = 0) -> Register:
        """Access exactly these bytes, preserving all bytes outside the view."""
        if (type(offset) is not int or type(size) is not int or offset < 0
                or size not in (1, 2, 4, 8) or offset + size > self.size):
            raise ValueError(f"invalid register view of {self.name}")
        return Register(self.name if not offset else f"{self.name}+{offset}",
                        self.offset + offset, size)


@dataclass(frozen=True)
class Operand:
    space: Literal["const", "temp"]
    value: int
    size: int


def const(value: int, size: int = 8) -> Operand:
    """An explicit unsigned bit pattern. No implicit sign or size inference."""
    if (type(value) is not int or type(size) is not int
            or size not in (1, 2, 4, 8) or not 0 <= value < 1 << (8 * size)):
        raise ValueError("constant does not fit the selected size")
    return Operand("const", value, size)


def temp(offset: int, size: int) -> Operand:
    """A byte range in the instruction-local temporary bank."""
    return Operand("temp", offset, size)


Value: TypeAlias = Register | Operand


def _wire(value: Value) -> dict[str, Any]:
    space, position = (("reg", value.offset) if isinstance(value, Register)
                       else (value.space, value.value))
    return {"space": space, "size": value.size, "value": {"addend": position}}


def _spelling(value: Value) -> str:
    if isinstance(value, Register):
        return f"{value.name}:{value.size}"
    if value.space == "temp":
        return f"t{value.value}:{value.size}"
    return f"{value.value:#x}:{value.size}"


@dataclass(frozen=True)
class Operation:
    """One scalar LowIR operation. Arity, dataflow and widths belong to NeverD."""

    opcode: str
    inputs: tuple[Value, ...]
    output: Value | None = None

    def as_dict(self) -> dict[str, Any]:
        row: dict[str, Any] = {"op": self.opcode, "inputs": [_wire(v) for v in self.inputs]}
        if self.output is not None:
            row["output"] = _wire(self.output)
        return row

    def __str__(self) -> str:
        lhs = f"{_spelling(self.output)} = " if self.output is not None else ""
        return f"{lhs}{self.opcode}({', '.join(map(_spelling, self.inputs))})"


def op(opcode: str, *inputs: Value, out: Value | None = None) -> Operation:
    return Operation(opcode, inputs, out)


@dataclass(frozen=True)
class Instruction:
    """One exact boundary. An unsupported reason permits listing, never lifting."""

    size: int
    text: str
    operations: tuple[Operation, ...] = ()
    unsupported: str = ""

    def __post_init__(self) -> None:
        if type(self.size) is not int or not 0 < self.size <= MAX_BYTECODE_INSTRUCTION_BYTES:
            raise ValueError("invalid instruction size")
        if not self.text or bool(self.operations) == bool(self.unsupported):
            raise ValueError("supply instruction text and either operations or an unsupported reason")


@dataclass(frozen=True)
class Architecture:
    """Registers are disjoint canonical fields, ordered by byte offset.

    Declare aliases as Register.view() operands instead of extra storage.
    An empty bank advertises a disassembly-only architecture.
    """

    name: str
    registers: tuple[Register, ...] = ()
    byte_order: Literal["little", "big"] = "little"
    description: str = ""
    # Optional syntax hint for the plugin-owned suffix in "id:configuration".
    configuration: str = ""
    graph_only: bool = False

    def __post_init__(self) -> None:
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]*", self.name):
            raise ValueError("invalid architecture identifier")
        if self.graph_only and self.registers:
            raise ValueError("graph-only processors cannot advertise a semantic register bank")
        if self.byte_order not in ("little", "big"):
            raise ValueError("invalid architecture byte order")
        end = 0
        names: set[str] = set()
        for reg in self.registers:
            if (type(reg.offset) is not int or type(reg.size) is not int
                    or not re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*", reg.name)
                    or reg.name in names or reg.offset < end or reg.size not in (1, 2, 4, 8)
                    or reg.offset + reg.size > MAX_BYTECODE_REGISTER_BYTES):
                raise ValueError(f"invalid register layout at {reg.name}")
            end = reg.offset + reg.size
            names.add(reg.name)

    @property
    def register_bytes(self) -> int:
        if not self.registers:
            return 0
        last = self.registers[-1]
        return last.offset + last.size


@dataclass(frozen=True)
class FunctionRange:
    """A disjoint logical function range, end excluded."""

    entry: int
    end: int
    name: str


@dataclass(frozen=True)
class FileRegion:
    """A named extent relative to the input received by load(), not a logical PC."""

    name: str
    offset: int
    size: int
    kind: str


@dataclass(frozen=True)
class ArchitectureImage:
    """One immutable input mapping. decode(window, pc) must be visit-order independent."""

    architecture: Architecture
    code: bytes
    decode: Callable[[bytes, int], Instruction]
    base: int = 0
    labels: Mapping[int, str] = field(default_factory=dict)
    metadata: Mapping[str, Any] = field(default_factory=dict)
    functions: tuple[FunctionRange, ...] = ()
    bindings: Mapping[int, str] = field(default_factory=dict)
    regions: tuple[FileRegion, ...] = ()
    # Offset of an exact, contiguous copy of code in the input to load().
    # Leave unset for transformed images; a logical PC is not a file offset.
    file_offset: int | None = None
    # Independently selectable entry points sharing one code extent. Unlike
    # functions these are not disjoint: the selected root can reach any other.
    roots: tuple[int, ...] = ()
    # Explicit logical base for stored regions. Omit when file offsets do
    # not describe a second readable address space.
    data_base: int | None = None
    # Structural control only: absent = fall through, () = stop. Targets
    # precede the optional fallthrough. This never authorizes a LowIR lift.
    transfers: Mapping[int, tuple[int, ...]] = field(default_factory=dict)
    reports: Mapping[str, str] = field(default_factory=dict)
    report_data: Callable[[str], Mapping[str, Any]] | None = None

    def __post_init__(self) -> None:
        if not isinstance(self.code, bytes) or not 0 < len(self.code) <= MAX_BYTECODE_RECOVERY_INPUT_BYTES:
            raise ValueError("empty or oversized architecture mapping")
        if type(self.base) is not int or not 0 <= self.base < 1 << 64 or self.end >= 1 << 64:
            raise ValueError("invalid architecture address range")
        if any(not self.base <= pc < self.end for pc in self.labels):
            raise ValueError("label outside mapped code")
        if self.roots and (self.functions or self.roots[0] != self.base
                           or tuple(sorted(set(self.roots))) != self.roots
                           or not set(self.roots).issubset(self.labels)):
            raise ValueError("expected ordered, labeled roots starting at the image base")
        if self.transfers and not self.architecture.graph_only:
            raise ValueError("structural transfers require a graph-only processor")

    @property
    def end(self) -> int:
        return self.base + len(self.code)

    def _checked_decode(self, data: bytes, pc: int) -> Instruction:
        instruction = self.decode(data, pc)
        if instruction.size > len(data):
            raise ValueError(f"truncated instruction: need {instruction.size} bytes")
        return instruction

    def _decode(self, data: bytes, pc: int) -> Instruction:
        try:
            return self._checked_decode(data, pc)
        except ValueError as error:
            raise ValueError(f"{self.architecture.name} at {pc:#x}: {error}") from error

    def _row(self, pc: int, instruction: Instruction) -> dict[str, Any]:
        offset = pc - self.base
        return {"address": pc, "size": instruction.size,
                "bytes": self.code[offset:offset + instruction.size].hex(),
                "label": self.labels.get(pc, ""), "text": instruction.text,
                "unsupported": instruction.unsupported}

    def _listing(self, start: int) -> list[dict[str, Any]]:
        rows: list[dict[str, Any]] = []
        pc = start
        while pc < self.end:
            if len(rows) >= MAX_BYTECODE_INSTRUCTIONS:
                raise ValueError("linear instruction budget exhausted")
            offset = pc - self.base
            insn = self._decode(self.code[offset:offset + MAX_BYTECODE_INSTRUCTION_BYTES], pc)
            rows.append(self._row(pc, insn))
            pc += insn.size
        return rows

    def _select(self, entry: int | None) -> tuple[tuple[FunctionRange, ...], dict[int, str]]:
        bindings = dict(self.bindings)
        functions = self.functions
        if not functions:
            pc = self.base if entry is None else entry
            functions = (FunctionRange(pc, self.end, self.labels.get(pc, f"entry_{pc:x}")),)
        elif entry is not None:
            for function in functions:
                if function.entry != entry:
                    if function.entry in bindings:
                        raise ValueError(f"duplicate binding at {function.entry:#x}")
                    bindings[function.entry] = function.name
            functions = tuple(f for f in functions if f.entry == entry)
            if not functions:
                raise ValueError(f"no declared function at {entry:#x}")
        return functions, bindings

    def _declarations(self) -> list[dict[str, Any]]:
        if not self.roots:
            return [asdict(f) for f in self.functions]
        # Disjoint extents are for the function browser only, never recovery.
        return [dict(entry=pc, end=end, name=self.labels[pc])
                for pc, end in zip(self.roots, (*self.roots[1:], self.end))]

    def _ranges(self, functions: tuple[FunctionRange, ...]) -> list[dict[str, Any]]:
        return [dict(asdict(f), start=self.base) if self.roots and f.entry != self.base
                else asdict(f) for f in functions]

    def _graph(self, entry: int) -> list[dict[str, Any]]:
        """Group structural edges only. No data operations or implicit returns."""
        rows = {r["address"]: r for r in self._listing(self.base)}
        leaders = {entry}
        for pc, targets in self.transfers.items():
            if (pc not in rows or len(targets) > 2 or any(t not in rows for t in targets)
                    or (len(targets) == 2 and targets[1] != pc + rows[pc]["size"])):
                raise ValueError(f"invalid structural transfer at {pc:#x}")
            leaders.update(targets)
        if entry not in rows:
            raise ValueError("graph entry is not an instruction boundary")
        blocks: dict[int, dict[str, Any]] = {}
        pending = [entry]
        while pending:
            start = pc = pending.pop()
            if pc in blocks:
                continue
            while True:
                end = pc + rows[pc]["size"]
                if pc in self.transfers:
                    edges = self.transfers[pc]
                    break
                if end == self.end or end in leaders:
                    edges = () if end == self.end else (end,)
                    break
                pc = end
            blocks[start] = dict(function=entry, start=start, end=end, successors=list(edges))
            pending.extend(reversed(edges))
        return list(blocks.values())

    def _layout(self) -> dict[str, Any]:
        return {"version": 1, "register_bytes": self.architecture.register_bytes,
                "byte_order": self.architecture.byte_order}

    def _session_request(self, entry: int, output: str) -> str:
        """Select a single function with the same call bindings as a CLI query."""
        if output == "graph" and self.architecture.graph_only:
            return json.dumps(self._graph(entry), separators=(",", ":"))
        functions, bindings = self._select(entry)
        request = dict(schemaVersion=1, layout=self._layout(), output=output,
                       base=self.base, functions=self._ranges(functions),
                       bindings=[{"address": pc, "name": name} for pc, name in bindings.items()])
        if output == "pseudocode":
            request["registers"] = [asdict(r) for r in self.architecture.registers]
        return json.dumps(request, separators=(",", ":"))

    def _session_decode(self, data: bytes, pc: int, lift: bool) -> tuple[int, str, str, str]:
        # The file session adds the guest PC to diagnostics at its boundary.
        instruction = self._checked_decode(data, pc)
        encoding = ""
        if lift and not instruction.unsupported:
            encoding = json.dumps({"size": instruction.size,
                                   "operations": [item.as_dict() for item in instruction.operations]},
                                  separators=(",", ":"))
        return instruction.size, instruction.text, instruction.unsupported, encoding

    def _recover(self, view: str, entry: int | None, optimize: bool,
                 api: HostAPI | None) -> dict[str, Any]:
        arch = self.architecture
        if view == "cfg" and arch.graph_only:
            blocks = self._graph(self.base if entry is None else entry)
            return dict(scope="structural", cfg=blocks, blocks=len(blocks), functions=1,
                        text="\n".join(f"[{b['start']:#x}, {b['end']:#x}) -> "
                                       f"{', '.join(map(hex, b['successors'])) or 'stop'}"
                                       for b in blocks))
        if not arch.registers:
            raise ValueError(f"{arch.name} is disassembly-only; use info or disasm")
        functions, bindings = self._select(entry)

        lifted: dict[int, Instruction] = {}

        def decode(data: bytes, address: int) -> dict[str, Any]:
            insn = self._decode(data, address)
            if insn.unsupported:
                raise ValueError(f"{arch.name} at {address:#x}: {insn.text}: {insn.unsupported}")
            if view in ("lowir", "report", "xrefs"):
                lifted[address] = insn
            return {"size": insn.size, "operations": [item.as_dict() for item in insn.operations]}

        output: BytecodeOutput
        if view in ("check", "lowir", "cfg", "xrefs"):
            output = "check"
        elif view in ("pseudocode", "report"):
            output = "pseudocode"
        elif view == "highc":
            output = "highc"
        elif view == "llvmc":
            output = "llvmc"
        else:
            raise ValueError(f"unknown architecture view: {view}")
        result = recover_bytecode_with_decoder(
            self.code, self._layout(),
            self._ranges(functions), decode, base=self.base, output=output,
            bindings=[{"address": pc, "name": name} for pc, name in bindings.items()],
            registers=[asdict(reg) for reg in arch.registers] if output == "pseudocode" else None,
            optimize=optimize, include_cfg=view in ("cfg", "report"), api=api,
        )
        report: dict[str, Any] = {
            "scope": result.scope, "functions": result.functions, "blocks": result.blocks,
            "decoded_instructions": result.decoded_instructions,
            "decoded_bytes": result.decoded_bytes, "input_bytes": result.input_bytes,
            "text": result.source,
        }
        if result.cfg:
            report["cfg"] = [asdict(block) for block in result.cfg]
        ordered = sorted(lifted.items())
        if view in ("report", "xrefs"):
            # The native checker requires a final transfer and an exact
            # constant PC for each of these opcodes. Never parse a mnemonic
            # or turn the implicit fallthrough into a direct reference.
            names = {f.entry: f.name for f in functions}
            names.update(bindings)
            names.update(self.labels)
            references: list[dict[str, Any]] = []
            for pc, insn in ordered:
                transfer = insn.operations[-1]
                if transfer.opcode in ("BRANCH", "COND_BR", "CALL"):
                    target = transfer.inputs[0]
                    assert isinstance(target, Operand) and target.space == "const"
                    references.append({"from": pc, "to": target.value, "kind": transfer.opcode,
                                       "label": names.get(target.value, "")})
            report["xrefs"] = references
            if view == "xrefs":
                report["text"] = "\n".join(
                    f"{r['from']:#x}  {r['kind']} -> {r['to']:#x} {r['label']}".rstrip()
                    for r in references) or "No reachable direct references"
        if view == "report":
            report["instructions"] = [self._row(pc, insn) for pc, insn in ordered]
        elif view == "check":
            counts = ((result.functions, "function"), (result.blocks, "block"),
                      (result.decoded_instructions, "instruction"))
            summary = ", ".join(f"{n} {unit}{'' if n == 1 else 's'}" for n, unit in counts)
            report["text"] = (f"{arch.name}: {summary}, "
                              f"{result.decoded_bytes}/{result.input_bytes} reachable bytes")
        elif view == "cfg":
            report["text"] = "\n".join(
                f"[{b.start:#x}, {b.end:#x}) -> {', '.join(map(hex, b.successors)) or 'exit'}"
                for b in result.cfg)
        elif view == "lowir":
            rows = []
            lines = []
            for pc, insn in ordered:
                rows.append(dict(self._row(pc, insn),
                                 operations=[item.as_dict() for item in insn.operations]))
                lines.append(f"{pc:#x}  {insn.text}")
                lines.extend(f"    {item}" for item in insn.operations)
            report.update(instructions=rows, text="\n".join(lines))
        return report


class ArchitecturePlugin(ABC):
    """One processor plugin may offer multiple independently named ISAs."""

    architectures: tuple[Architecture, ...]

    @abstractmethod
    def load(self, data: bytes, architecture: str | None) -> ArchitectureImage:
        """Map bytes starting at the requested offset, or reject the input."""

    def probe(self, data: bytes) -> str | None:
        """Optionally identify a file by content. Raw ISAs are manual by default."""
        return None

    def _architectures(self) -> dict[str, Architecture]:
        available = {a.name: a for a in self.architectures}
        if not available or len(available) != len(self.architectures):
            raise ValueError("empty or duplicate architecture registration")
        return available

    def load_configured(self, data: bytes, architecture: str, configuration: str) -> ArchitectureImage:
        """Optional, explicit loader setting; never forwarded to another plugin."""
        raise ValueError(f"{architecture} does not support configuration")

    def _map(self, data: bytes, architecture: str | None, offset: int,
             entry: int | None) -> ArchitectureImage:
        available = self._architectures()
        configuration = ""
        if isinstance(architecture, str) and ":" in architecture:
            architecture, _, configuration = architecture.partition(":")
            if not configuration or architecture not in available or not available[architecture].configuration:
                raise ValueError(f"invalid processor configuration for {architecture}")
        if architecture is not None and (not isinstance(architecture, str) or architecture not in available):
            raise ValueError(f"unregistered architecture: {architecture}")
        if not 0 <= offset < len(data):
            raise ValueError("empty input or offset outside input")
        image = (self.load_configured(data[offset:], architecture, configuration)
                 if configuration and architecture else self.load(data[offset:], architecture))
        arch = image.architecture
        if available.get(arch.name) != arch or (architecture is not None and arch.name != architecture):
            raise ValueError("loader returned an unregistered or different architecture")
        previous = 0
        for region in image.regions:
            if (type(region.offset) is not int or type(region.size) is not int
                    or region.offset < previous or region.size <= 0
                    or region.offset + region.size > len(data) - offset):
                raise ValueError(f"invalid file region: {region.name}")
            previous = region.offset + region.size
        start = image.file_offset
        if start is not None and (type(start) is not int or start < 0 or
                                  data[offset + start:offset + start + len(image.code)] != image.code):
            raise ValueError("mapped code does not match the declared file offset")
        if entry is not None and not image.base <= entry < image.end:
            raise ValueError(f"entry {entry:#x} outside mapped code")
        return image

    def analyze(self, data: bytes = b"", *, view: str = "pseudocode",
                architecture: str | None = None, offset: int = 0, entry: int | None = None,
                optimize: bool = False, api: HostAPI | None = None) -> dict[str, Any]:
        """Return a JSON-compatible report, or raise without partial source."""
        if not isinstance(data, bytes) or len(data) > MAX_BYTECODE_RECOVERY_INPUT_BYTES:
            raise ValueError("invalid or oversized architecture input")
        if type(offset) is not int or offset < 0 or (entry is not None and type(entry) is not int):
            raise ValueError("offset and entry must be integer addresses")
        if type(optimize) is not bool or (optimize and view != "llvmc"):
            raise ValueError("optimize requires llvmc")
        if view in ("list", "probe"):
            available = self._architectures()
            if (data and view == "list") or offset or entry is not None or architecture is not None:
                raise ValueError(f"{view} takes no input or selection" if view == "list"
                                 else "probe takes no selection")
            if view == "probe":
                match = self.probe(data)
                if match is not None and match not in available:
                    raise ValueError("probe returned an unregistered architecture")
                return {"view": view, "match": match,
                        "architectures": [{"name": a.name, "description": a.description,
                                           "configuration": a.configuration,
                                           "graph_only": a.graph_only, "lift": bool(a.registers)} for a in self.architectures]}
            return {"view": view, "architectures": [asdict(a) for a in self.architectures],
                    "text": "\n".join(
                        f"{a.name}  {a.byte_order}  {'lift' if a.registers else 'cfg' if a.graph_only else 'disasm'}  {a.description}"
                        for a in self.architectures)}
        if not view.startswith("plugin:") and view not in (
                "info", "disasm", "lowir", "cfg", "xrefs", "check",
                "pseudocode", "highc", "llvmc", "report"):
            raise ValueError(f"unknown architecture view: {view}")
        image = self._map(data, architecture, offset, entry)
        arch = image.architecture
        report: dict[str, Any] = {
            "view": view, "architecture": arch.name, "offset": offset,
            "base": image.base, "end": image.end, "register_bytes": arch.register_bytes,
            "metadata": dict(image.metadata),
        }
        if view == "info":
            if entry is not None:
                raise ValueError("info takes no entry")
            report.update(byte_order=arch.byte_order, registers=[asdict(r) for r in arch.registers],
                          regions=[dict(asdict(r), offset=offset + r.offset) for r in image.regions],
                          labels={hex(pc): name for pc, name in image.labels.items()},
                          functions=image._declarations())
            if image.reports:
                report["reports"] = list(image.reports)
            if arch.graph_only:
                report["graph_only"] = True
            report["text"] = json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False)
        elif view.startswith("plugin:"):
            key = view.removeprefix("plugin:")
            if entry is not None or key not in image.reports:
                raise ValueError(f"unknown image report or unexpected entry: {key}")
            report["text"] = image.reports[key]
            if image.report_data:
                report["data"] = dict(image.report_data(key))
        elif view == "disasm":
            rows = image._listing(image.base if entry is None else entry)
            lines = []
            for row in rows:
                if row["label"]:
                    lines.append(f"{row['label']}:")
                line = f"{row['address']:#010x}  {row['bytes']:<16}  {row['text']}"
                if row["unsupported"]:
                    line += f"  ; {row['unsupported']}"
                lines.append(line)
            report.update(instructions=rows, text="\n".join(lines))
        else:
            report.update(image._recover(view, entry, optimize, api))
        return report


def _open_processor(plugin: object, data: bytes, request: bytes) -> tuple[bytes, str, ArchitectureImage]:
    """Host-only session mapping. The returned image owns the per-file decoder."""
    if not isinstance(plugin, ArchitecturePlugin):
        raise ValueError("processor does not implement ArchitecturePlugin")
    options = json.loads(request)
    offset = options["offset"]
    entry = options.get("entry")
    image = plugin._map(data, options["processor"], offset, entry)
    functions, _ = image._select(entry)
    start = image.file_offset
    if start is None and image.code == data[offset:]:
        start = 0
    regions = []
    if image.data_base is not None:
        for r in image.regions:
            address = image.data_base + r.offset
            if address == image.base and r.size == len(image.code) and r.offset == start:
                continue  # Already mapped as the executable segment.
            if address < image.end and image.base < address + r.size:
                raise ValueError(f"stored region overlaps processor code: {r.name}")
            regions.append(dict(asdict(r), address=address, offset=offset + r.offset))
    description = dict(base=image.base, regions=regions, byte_order=image.architecture.byte_order,
                       lift=bool(image.architecture.registers),
                       file_offset=None if start is None else offset + start,
                       entry=functions[0].entry,
                       functions=image._declarations() or [asdict(f) for f in functions],
                       graph_only=image.architecture.graph_only,
                       reports=dict(image.reports),
                       labels={hex(pc): label for pc, label in image.labels.items()})
    return image.code, json.dumps(description, separators=(",", ":")), image


def _architecture_request(plugin: object, data: bytes, request: bytes) -> str:
    """Host boundary. Never expose api or a file path through a JSON request."""
    try:
        if not isinstance(plugin, ArchitecturePlugin):
            raise ValueError("processor does not implement ArchitecturePlugin")
        options = json.loads(request.decode("utf-8"))
        if (not isinstance(options, dict) or type(options.get("schemaVersion")) is not int
                or options.pop("schemaVersion") != 1 or not isinstance(options.get("view"), str)
                or options.keys() - {"view", "architecture", "offset", "entry", "optimize"}
                or any(value is None for value in options.values())):
            raise ValueError("invalid architecture request (expected schemaVersion 1 and view)")
        result = plugin.analyze(data, **options)
        if options["view"] == "probe":
            result["plugin"] = getattr(plugin, "__neverd_plugin__").name
        return json.dumps(dict(result, schemaVersion=1, ok=True), allow_nan=False, separators=(",", ":"))
    except (ValueError, NeverDError) as error:
        return json.dumps({"schemaVersion": 1, "ok": False, "error": str(error)})
