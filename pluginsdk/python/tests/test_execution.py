"""Exercise the public execution owner against the actual ctypes declarations."""

import ctypes
import gc
import json
from pathlib import Path
import unittest
from unittest.mock import Mock

from neverd_plugin import Execution, NeverDError, abi
from neverd_plugin.ffi import HostAPI


class ExecutionTests(unittest.TestCase):
    def setUp(self):
        self.library = Mock()
        self.host = HostAPI(self.library)
        self.source = 0x123400000001
        self.handle = 0x567800000002
        self.library.neverd_module_set_create_v1.return_value = self.source
        self.library.neverd_module_set_from_file.return_value = self.source
        self.library.neverd_module_set_destroy.return_value = 1
        self.library.neverd_execution_create_v1.return_value = self.handle
        self.library.neverd_execution_destroy.return_value = 1
        self.live = {}
        self.library.neverd_free_string.side_effect = self.release
        self.addCleanup(self.assertEqual, self.live, {})

    def owned(self, text):
        value = ctypes.create_string_buffer(text.encode())
        address = ctypes.addressof(value)
        self.live[address] = value
        return address

    def release(self, pointer):
        del self.live[ctypes.cast(pointer, ctypes.c_void_p).value]

    def fail(self, *args):
        pointer = ctypes.cast(args[-1], ctypes.POINTER(ctypes.c_void_p))
        pointer[0] = self.owned("执行失败")
        return 0

    def test_in_memory_catalogue_and_execution_are_owned_separately(self):
        inputs = {"modules": [{"id": "core", "image": "/images/核心"}]}
        config = {"environment": {"kind": "linux-kernel", "module_id": "core"}}

        def catalog(pointer, error):
            options = ctypes.cast(pointer, ctypes.POINTER(abi.NeverDModuleSetOptionsV1)).contents
            self.assertEqual(options.struct_size, ctypes.sizeof(options))
            self.assertEqual(json.loads(options.configuration_json), inputs)
            self.assertIsNone(options.base_directory)
            return self.source

        def create(pointer, error):
            options = ctypes.cast(pointer, ctypes.POINTER(abi.NeverDExecutionOptionsV1)).contents
            self.assertEqual(options.struct_size, ctypes.sizeof(options))
            self.assertEqual(options.module_set, self.source)
            self.assertEqual(json.loads(options.configuration_json), config)
            return self.handle

        def lookup(handle, request, error):
            self.assertEqual(handle, self.handle)
            fields = json.loads(request)
            identity = fields.pop("id")
            self.assertEqual(fields, {"op": "lookup", "instance_id": "core", "symbol": "示例"})
            return self.owned(json.dumps({"schema_version": 1, "id": identity, "ok": True,
                                          "result": {"address": "0xfffffffffffff000"}}))

        self.library.neverd_module_set_create_v1.side_effect = catalog
        self.library.neverd_execution_create_v1.side_effect = create
        self.library.neverd_execution_command_json.side_effect = lookup
        with Execution(config, modules=inputs, host=self.host) as guest:
            self.library.neverd_module_set_destroy.assert_called_once()
            result = guest.command("lookup", instance_id="core", symbol="示例")
            self.assertEqual(result["address"], "0xfffffffffffff000")
            self.assertFalse(self.live)
        guest.close()
        with self.assertRaisesRegex(NeverDError, "closed"):
            guest.command("state")
        self.library.neverd_execution_destroy.assert_called_once()
        self.assertEqual(self.library.neverd_execution_destroy.call_args.args[0], self.handle)

    def test_native_errors_preserve_ownership_and_busy_close_can_retry(self):
        path = Path("模块.json")
        self.library.neverd_execution_create_v1.side_effect = self.fail
        with self.assertRaisesRegex(NeverDError, "执行失败"):
            Execution({}, modules=path, host=self.host)
        self.assertEqual(self.library.neverd_module_set_from_file.call_args.args[0],
                         str(path).encode())
        self.library.neverd_module_set_destroy.assert_called_once()
        self.library.neverd_execution_destroy.assert_not_called()
        self.library.neverd_execution_create_v1.side_effect = None
        with Execution({}, host=self.host) as guest:
            self.library.neverd_execution_destroy.side_effect = self.fail
            with self.assertRaisesRegex(NeverDError, "执行失败"):
                guest.close()
            self.library.neverd_execution_destroy.side_effect = None
            self.library.neverd_execution_command_json.side_effect = self.fail
            with self.assertRaisesRegex(NeverDError, "执行失败"):
                guest.command("run")
        self.assertEqual(self.library.neverd_execution_destroy.call_count, 2)

    def test_invalid_requests_and_replies_do_not_leak(self):
        with self.assertRaises(ValueError):
            Execution({}, modules="bad\0path", host=self.host)
        self.library.neverd_module_set_from_file.assert_not_called()
        with Execution({}, host=self.host) as guest:
            with self.assertRaises(ValueError):
                guest.command("run", id="other")
            with self.assertRaises(ValueError):
                guest.command("write", address=float("nan"))
            self.library.neverd_execution_command_json.assert_not_called()
            for reply in ("invalid", '{"schema_version":1,"id":"other","ok":true,"result":{}}',
                          '{"schema_version":1,"id":"3","ok":true,"result":null}'):
                self.library.neverd_execution_command_json.return_value = self.owned(reply)
                with self.assertRaises(NeverDError):
                    guest.command("inspect")
                self.assertFalse(self.live)

    def test_unclosed_execution_releases_only_its_own_handle(self):
        guest = Execution({}, host=self.host)
        del guest
        gc.collect()
        self.library.neverd_execution_destroy.assert_called_once_with(self.handle, None)


if __name__ == "__main__":
    unittest.main()
