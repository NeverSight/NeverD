#!/usr/bin/env python3
"""A disassembly window that reaches bytes of no known instruction mode keeps
the instructions before them and says where it stopped."""
from pathlib import Path
import sys
import tempfile

from transport_test import BASE, Client


def run(worker):
    code = int(BASE, 16) + 0x2700
    gap = hex(code + 5)
    with tempfile.TemporaryDirectory(prefix='neverd-mode-gap-') as directory:
        binary = Path(directory) / 'mode-gap.bin'
        binary.write_bytes(b'mock input')
        with Client(worker) as client:
            opened = client.call('open', {'path': str(binary), 'analysis': False})
            assert opened['status'] == 'ok', opened
            page = client.call('disasm', {'address': hex(code), 'limit': 16})
            assert page['status'] == 'ok', page
            payload = page['payload']
            assert [row['mnemonic'] for row in payload['items']] == ['nop', 'add'], payload
            assert payload['next_address'] == gap and payload['complete'] is False, payload
            assert payload['stopped'] == 'no instruction mode at ' + gap, payload
            # A window that ends before the gap is an ordinary page.
            short = client.call('disasm', {'address': hex(code), 'limit': 1})['payload']
            assert 'stopped' not in short and short['next_address'] == hex(code + 1), short
            # One that starts there has nothing to show.
            refused = client.call('disasm', {'address': gap, 'limit': 4})
            assert refused['error']['code'] == 'engine_error', refused
            assert 'instruction mode' in refused['error']['message'], refused
    print('disassembly: the rows before an unknown instruction mode, and where it stopped')


if __name__ == '__main__':
    run(sys.argv[1])
