#!/usr/bin/env python3
"""Portable C ABI smoke for image names and arithmetic EVM analysis."""
from pathlib import Path
import hashlib
import struct
import sys
import tempfile
from call_site_types_test import pe
from source_synthesis_test import elf
from transport_test import Client


def verify_format_display(executable, directory):
    arm64 = 0xAA64
    amd64 = 0x8664
    cases = (
        ("Image", arm64, 10, True, "Linux ARM64 Image (EFI)"),
        ("arm64.exe", arm64, 3, True, ""),
        ("arm64.efi", arm64, 10, False, "UEFI Application (ARM64)"),
        ("amd64.efi", amd64, 10, True, "UEFI Application (AMD64)"),
        ("driver.efi", arm64, 11, True, "UEFI Boot Service Driver (ARM64)"),
    )
    images = []
    for name, machine, subsystem, linux_magic, display in cases:
        code = bytes.fromhex("c0035fd6" if machine == arm64 else "c3")
        data = bytearray(pe(code, machine, subsystem=subsystem))
        if linux_magic:
            data[0x38:0x3C] = b"ARM\x64"
        images.append((name, data, "pe", "PE", display))
    images.append(("native.elf", elf(b"\xc3"), "elf", "ELF", ""))

    with Client(executable) as client:
        for name, data, loader, image_format, display in images:
            path = Path(directory) / name
            path.write_bytes(data)
            identified = client.call("identify", {"path": str(path)})
            assert identified["status"] == "ok", identified
            row = identified["payload"]["rows"][0]
            assert row["loader"] == loader and row["loadable"], row
            assert row.get("format_display", "") == display, row
            opened = client.call("open", {"path": str(path), "read_only": True})
            assert opened["status"] == "ok", opened
            metadata = opened["payload"]
            assert metadata["format"] == image_format, metadata
            assert metadata["architecture"] == row["processor"], metadata
            assert metadata.get("format_display", "") == display, metadata


def verify_riscv_efi(executable, directory):
    # Load 7 into a0 and return, using two compressed instructions.
    code = bytes.fromhex("1d45 8280")
    with Client(executable) as client:
        for bits, machine in ((32, 0x5032), (64, 0x5064)):
            processor = f"riscv{bits}"
            # Compact EFI files keep their headers in the code's first page,
            # so the headers are not separately mapped in memory.
            app_image = pe(code, machine, bits=bits, subsystem=10, section_alignment=512)
            boot_image = bytearray(app_image)
            struct.pack_into("<I", boot_image, 0x20, 2)
            boot_image[0x30:0x3C] = b"RISCV\0\0\0RSC\x05"
            cases = (
                ("Image", boot_image, "Linux RISC-V Image (EFI)"),
                ("app.efi", app_image, f"UEFI Application (RISC-V {bits})"),
                ("boot-driver.efi", pe(code, machine, bits=bits, subsystem=11),
                 f"UEFI Boot Service Driver (RISC-V {bits})"),
                ("driver.efi", pe(code, machine, bits=bits, subsystem=12),
                 f"UEFI Runtime Driver (RISC-V {bits})"),
            )
            for name, data, display in cases:
                path = Path(directory) / f"{processor}-{name}"
                path.write_bytes(data)
                request = {"path": str(path), "read_only": True, "step_discovery": True}
                identified = client.call("identify", request)
                assert identified["status"] == "ok", identified
                row = identified["payload"]["rows"][0]
                assert row["loader"] == "pe" and row["loadable"], row
                assert (row["processor"], row["bits"], row["endian"]) == (
                    processor, bits, "little"), row
                assert row["format_display"] == display, row
                opened = client.call("open", request)
                assert opened["status"] == "ok", opened
                metadata = opened["payload"]
                assert (metadata["format"], metadata["architecture"], metadata["bitness"]) == (
                    "PE", processor, bits), metadata
                assert metadata["format_display"] == display, metadata
                entry = metadata["entry_address"]
                client.next(lambda message: message.get("type") == "heartbeat"
                            and message.get("project_id") == opened["project_id"]
                            and (message.get("background") or {}).get("discovery_complete"))
                functions = client.call("functions", {"seek_address": entry, "limit": 1})
                assert functions["status"] == "ok", functions
                assert [item["address"] for item in functions["payload"]["items"]] == [entry], functions
                disasm = client.call("disasm", {"address": entry, "limit": 2})
                assert disasm["status"] == "ok", disasm
                instructions = disasm["payload"]["items"]
                assert [item["mnemonic"] for item in instructions] == ["li", "ret"], disasm
                assert int(instructions[1]["address"], 16) == int(entry, 16) + 2, disasm
                assert int(disasm["payload"]["next_address"], 16) == int(entry, 16) + len(code), disasm
                for representation, expected in (
                    ("c", "return 7;"),
                    ("llvm", f"ret i{bits} 7"),
                ):
                    source = client.call("decompile", {
                        "address": entry, "representation": representation, "limit": 32,
                    })
                    assert source["status"] == "ok", (processor, name, representation, source)
                    assert expected in source["payload"]["text"], (processor, name, representation, source)
            other_width = 32 if bits == 64 else 64
            rejected = (
                ("windows.exe", pe(code, machine, bits=bits)),
                ("wrong-width.efi", pe(code, machine, bits=other_width, subsystem=10)),
            )
            for name, data in rejected:
                path = Path(directory) / f"{processor}-{name}"
                path.write_bytes(data)
                request = {"path": str(path), "read_only": True}
                identified = client.call("identify", request)
                assert identified["status"] == "ok", identified
                row = identified["payload"]["rows"][0]
                assert row["loader"] == "pe" and not row["loadable"], row
                assert "format_display" not in row, row
                assert client.call("open", request)["status"] == "error"


def run(executable):
    with tempfile.TemporaryDirectory(prefix="neverd-real-worker-") as directory:
        verify_format_display(executable, directory)
        verify_riscv_efi(executable, directory)
        binary = Path(directory) / "arithmetic.evm"
        binary.write_text("0x600160020100", encoding="ascii")
        client = Client(executable)
        try:
            opened = client.call("open", {"path": str(binary), "read_only": True})
            assert opened["status"] == "ok", opened
            assert opened["payload"]["architecture"] == "evm"
            assert opened["payload"]["bitness"] == 256
            assert opened["payload"]["function_count"] is None
            functions = client.call("functions")
            assert functions["status"] == "ok", functions
            assert functions["revision"] != opened["revision"]
            assert functions["payload"]["items"][0]["address"] == "0x0"
            first = client.call("disasm", {"address": "0x0", "limit": 2})
            assert first["status"] == "ok", first
            assert first["payload"]["next_address"] == "0x4"
            second = client.call("disasm", {"address": "0x4", "limit": 8})
            assert [item["mnemonic"] for item in second["payload"]["items"]] == ["ADD", "STOP"]
            assert second["payload"]["complete"]
            assert client.call("bytes", {"address": "0x0", "size": 6})["payload"]["data"] == "600160020100"
            for representation in ("c", "low", "med", "high", "llvm"):
                code = client.call("decompile", {"address": "0x0", "representation": representation, "limit": 32})
                assert code["status"] == "ok", (representation, code)
                assert code["payload"]["text"]
            graph = client.call("cfg", {"address": "0x0"})
            assert graph["status"] == "ok" and graph["payload"]["complete"], graph
            assert graph["payload"]["nodes"][0]["start"] == "0x0"
            assert isinstance(graph["payload"]["nodes"][0]["id"], str)
            summary = client.call("cfg_summary", {"address": "0x0"})
            assert summary["status"] == "ok", summary
            viewport = dict(summary["payload"]["bounds"], address="0x0", scale=1,
                            layout_revision=summary["payload"]["layout_revision"])
            tile = client.call("cfg_viewport", viewport)
            assert tile["status"] == "ok" and tile["payload"]["complete"], tile
            assert tile["payload"]["nodes"][0]["address"] == "0x0"
            assert client.call("xrefs", {"address": "0x0"})["error"]["code"] == "unsupported"
            assert client.call("annotation_set", {"address": "0x0", "text": "forbidden"})["error"]["code"] == "read_only"
            history = client.call("history")
            assert history["status"] == "ok", history
            assert history["payload"]["source_sha256"] == hashlib.sha256(binary.read_bytes()).hexdigest()
            print("real engine: EVM load, explicit analysis revision, disassembly boundaries, bytes, C/all IR stages, CFG and read-only checks passed")
        finally:
            client.close()


if __name__ == "__main__":
    run(sys.argv[1])
