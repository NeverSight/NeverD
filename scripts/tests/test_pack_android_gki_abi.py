import io
from pathlib import Path
import tempfile
import unittest

from scripts.pack_android_gki_abi import declarations, pack


ABI = """<abi-corpus-group version="2.0" architecture="elf-arm-aarch64">
  <abi-corpus path="vmlinux" architecture="elf-arm-aarch64">
    <elf-function-symbols>
      <elf-symbol name="query" type="func-type" binding="global-binding"
                  is-defined="yes" crc="0x1234"/>
    </elf-function-symbols>
    <abi-instr>
      <type-decl id="i" name="int" size-in-bits="32"/>
      <type-decl id="u" name="unsigned long int" size-in-bits="64"/>
      <qualified-type-def id="q" type-id="u" const="yes"/>
      <typedef-decl id="word" type-id="q"/>
      <pointer-type-def id="p" size-in-bits="64" type-id="i"/>
      <function-decl name="query" mangled-name="query" binding="global" elf-symbol-id="query">
        <parameter type-id="word"/>
        <parameter type-id="p"/>
        <return type-id="i"/>
      </function-decl>
    </abi-instr>
  </abi-corpus>
</abi-corpus-group>"""


class AndroidModuleInterfaceTests(unittest.TestCase):
    def test_only_version_name_and_complete_scalar_layout_survive(self):
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder) / "generated" / "abi.inc"
            pack(io.StringIO(ABI), output)
            self.assertEqual(output.read_bytes(), b'{"query", 0x00001234u, "imPv", 0},\n')
        no_args = ABI.replace('<parameter type-id="word"/>', '').replace('<parameter type-id="p"/>', '')
        self.assertEqual(list(declarations(io.StringIO(no_args))), [("query", 0x1234, "iv", 0)])

    def test_pointee_identity_survives_register_lowering(self):
        symbol = ABI[ABI.index('<elf-symbol name='):ABI.index('</elf-function-symbols>')]
        function = ABI[ABI.index('<function-decl'):ABI.index('</abi-instr>')]
        xml = ABI.replace('</elf-function-symbols>', symbol.replace('query', 'other') +
                          symbol.replace('query', 'same') + '</elf-function-symbols>')
        other = function.replace('query', 'other').replace('type-id="p"', 'type-id="ptr2"')
        xml = xml.replace('</abi-instr>', '<pointer-type-def id="ptr2" type-id="u" size-in-bits="64"/>' +
                          other + function.replace('query', 'same') + '</abi-instr>')
        rows = {name: (code, ordinal) for name, _, code, ordinal in declarations(io.StringIO(xml))}
        self.assertEqual(rows["query"], rows["same"])
        self.assertEqual(rows["query"][0], rows["other"][0])
        self.assertNotEqual(rows["query"][1], rows["other"][1])

    def test_unsupported_or_ambiguous_declarations_are_omitted(self):
        for old, new in (
                ('crc="0x1234"', 'crc="0"'),
                ('crc="0x1234"', 'crc="0x100000000"'),
                ('global-binding', 'weak-binding'),
                ('is-defined="yes"', 'is-defined="no"'),
                ('mangled-name="query"', 'mangled-name="different"'),
                ('query', 'not.a.c.name'),
                ('name="int"', 'name="float"'),
                ('name="int"', 'name="short int"'),
                ('id="p" size-in-bits="64"', 'id="p" size-in-bits="32"'),
                ('id="p" size-in-bits="64" type-id="i"', 'id="p" size-in-bits="64"'),
                ('type-id="i"/>\n      <function-decl', 'type-id="absent"/>\n      <function-decl'),
                ('type-id="i"/>\n      <function-decl', 'type-id="p"/>\n      <function-decl'),
                ('id="q" type-id="u"', 'id="q" type-id="word"'),
                ('<parameter type-id="word"/>', '<parameter type-id="absent"/>'),
                ('<parameter type-id="p"/>', '<parameter is-variadic="yes"/>'),
                ('<parameter type-id="p"/>', '<parameter type-id="p"/>' * 8),
                ('</abi-instr>', '<type-decl id="i"/></abi-instr>'),
                ('</abi-instr>', '<function-decl elf-symbol-id="query"/></abi-instr>'),
                ('</elf-function-symbols>', '<elf-symbol name="query"/></elf-function-symbols>')):
            with self.subTest(change=new):
                self.assertIn(old, ABI)
                self.assertEqual(list(declarations(io.StringIO(ABI.replace(old, new)))), [])

    def test_reject_other_targets_and_empty_interfaces(self):
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder) / "abi.inc"
            for bad in (ABI.replace("elf-arm-aarch64", "elf-amd-x86_64"),
                        ABI.replace("vmlinux", "driver.ko"),
                        ABI.replace('version="2.0"', 'version="3.0"'),
                        ABI.replace('crc="0x1234"', '')):
                with self.assertRaises(ValueError):
                    pack(io.StringIO(bad), output)
                self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()
