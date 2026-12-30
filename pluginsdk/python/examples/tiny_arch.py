"""A complete raw-file processor. Try bytes 10 29 20 01 ff (41 + 1)."""

from neverd_plugin import (
    Architecture, ArchitectureImage, ArchitecturePlugin, Instruction,
    Plugin, PluginType, Register,
)
from neverd_plugin.architecture import const, op, temp

ACC = Register("acc", 0, 1)
TINY = Architecture("tiny8", (ACC,), description="8-bit accumulator example")


def decode(data: bytes, pc: int) -> Instruction:
    opcode = data[0]
    if opcode == 0xff:
        return Instruction(1, "ret", (op("RETURN"),))
    if opcode not in (0x10, 0x20, 0x30):
        raise ValueError(f"unknown opcode {opcode:#x}")
    if len(data) < 2:
        raise ValueError("missing operand")
    n = data[1]
    if opcode == 0x10:
        return Instruction(2, f"mov acc, {n}", (op("COPY", const(n, 1), out=ACC),))
    if opcode == 0x20:
        return Instruction(2, f"add acc, {n}", (op("INT_ADD", ACC, const(n, 1), out=ACC),))
    zero = temp(0, 1)
    return Instruction(2, f"jz {n:#x}", (
        op("INT_EQUAL", ACC, const(0, 1), out=zero),
        op("COND_BR", const(n), zero),
    ))


@Plugin(name="Tiny8", version="1.0.0", type=PluginType.PROCESSOR)
class TinyPlugin(ArchitecturePlugin):
    architectures = (TINY,)

    def load(self, data: bytes, architecture: str | None) -> ArchitectureImage:
        return ArchitectureImage(TINY, data, decode, labels={0: "tiny_main"})
