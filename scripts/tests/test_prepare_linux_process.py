"""Test how image observations are combined with explicit workload options."""
import gzip
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from prepare_linux_process import process_options, unique_object
from linux_device_tree import device_tree_node, node_properties, parse_tree, read_tree
from linux_module_catalogue import DriverAliases, of_node


def images(arch="aarch64"):
    identity = {"machine": arch, "sysname": "Linux", "android_branch": "android15-6.6",
                "uname": {"release": "6.6.42-android15-3-test", "version": "#1 SMP",
                          "domainname": "example", "nodename": "phone"}}
    return ({"arch": arch, "target_profile": {"domain": "kernel"},
             "linux_identity": identity, "linux_config": {"features": {"CONFIG_HZ": "300"}}},
            {"arch": arch, "format": "ELF", "target_profile": {"domain": "user"}})


def device_tree(model=b"demo\0", child=b"sensor@a", extra=b"", duplicate=False):
    """A hand-encoded v17 FDT with strings following the structure block."""
    def padded(value):
        return value + bytes(-len(value) % 4)

    names = b"model\0compatible\0gain\0enabled\0status\0security-test\0"

    def prop(key, data, tail=b""):
        return struct.pack(">III", 3, len(data), names.index(key + b"\0")) + padded(data + tail)

    root = struct.pack(">II", 1, 0)
    data = root + prop(b"model", model) + struct.pack(">I", 4)
    data += prop(b"compatible", b"board,v2\0board,v1\0")
    data += struct.pack(">I", 1) + padded(child + b"\0")
    data += prop(b"gain", bytes.fromhex("0000002a12345678"))
    data += prop(b"enabled", b"") * (2 if duplicate else 1)
    # A firmware edit from "disabled" to "okay" can leave this suffix.
    data += prop(b"status", b"okay\0", b"led")
    data += prop(b"security-test", b"value")
    data += struct.pack(">I", 2) + extra + struct.pack(">II", 2, 9)
    header = struct.pack(">10I", 0xd00dfeed, 56 + len(data) + len(names), 56, 56 + len(data),
                         40, 17, 16, 0, len(names), len(data))
    return header + bytes(16) + data + names


class DeviceTreeTests(unittest.TestCase):
    def test_module_node_has_typed_handles_and_raw_values(self):
        tree = parse_tree(device_tree())
        node = device_tree_node(tree, "/sensor@a", device=0x1000, fwnode=0x2000,
                                of_node=0xffff800000000100)
        self.assertEqual(node["device"], "0x1000")
        self.assertEqual(node["fwnode"], "0x2000")
        self.assertEqual(node["of_node"], "0xffff800000000100")
        self.assertEqual(node["properties"]["gain"], "0000002a12345678")
        self.assertEqual(node["properties"]["name"], b"sensor\0".hex())
        self.assertEqual(node["properties"]["enabled"], "")
        for kwargs in ({}, {"device": 0}, {"of_node": -1}, {"fwnode": (1 << 64) - 4095}):
            with self.assertRaisesRegex(ValueError, "guest"):
                device_tree_node(tree, "/", **kwargs)
        with self.assertRaisesRegex(ValueError, "unknown"):
            device_tree_node(tree, "/sensor", device=1)

    def test_android_v2_skips_second_stage_and_recovery_overlay(self):
        raw = device_tree()
        header = bytearray(2048)
        struct.pack_into("<8s5I", header, 0, b"ANDROID!", 2, 0, 7, 0, 1)
        struct.pack_into("<II", header, 36, 2048, 2)
        struct.pack_into("<IQII", header, 1632, 6, 8192, 1660, len(raw))
        image = header + bytes(8192) + raw
        self.assertEqual(read_tree(io.BytesIO(image)), parse_tree(raw))
        with self.assertRaisesRegex(ValueError, "extent"):
            read_tree(io.BytesIO(image[:-1]))
        struct.pack_into("<Q", image, 1636, 6144)
        with self.assertRaisesRegex(ValueError, "offset"):
            read_tree(io.BytesIO(image))

    def test_android_table_aliases_compression_and_invalid_extents(self):
        def table(version, encoded, flags, alias=True):
            head = struct.pack(">8I", 0xd7b7ab1e, 96 + len(encoded), 32, 32, 2, 32, 2048, version)
            first = struct.pack(">8I", len(encoded), 96, 0, 0, flags, 0, 0, 0)
            shift = 0 if alias else 1
            second = struct.pack(">8I", len(encoded) - shift, 96 + shift, 1, 0, flags, 0, 0, 0)
            return io.BytesIO(head + first + second + encoded)

        raw = device_tree()
        compressed = gzip.compress(raw)
        for version, encoded, flags in ((0, raw, 7), (1, raw, 0), (1, zlib.compress(raw), 1),
                                        (1, compressed, 2)):
            stream = table(version, encoded, flags)
            with self.assertRaisesRegex(ValueError, "--dtb-index"):
                read_tree(stream)
            for index in (0, 1):
                self.assertEqual(read_tree(stream, index), parse_tree(raw))
        for stream in (table(2, raw, 0), table(1, raw, 3), table(1, raw, 1),
                       table(0, raw, 0, alias=False), table(1, compressed[:-1], 2),
                       table(1, compressed + b"tail", 2), table(1, compressed, 1)):
            with self.assertRaises(ValueError):
                read_tree(stream, 1)

    def test_selects_a_complete_tree_by_index_and_preserves_property_bytes(self):
        raw = device_tree() + device_tree(b"second\0")
        source = io.BytesIO(raw)
        for index in (None, -1, 2):
            with self.assertRaisesRegex(ValueError, "--dtb-index"):
                read_tree(source, index)
        self.assertEqual(read_tree(source, 0)["/"]["model"], b"demo\0")
        tree = read_tree(source, 1)
        self.assertEqual(set(tree), {"/", "/sensor@a"})
        self.assertEqual(node_properties(tree, "/sensor@a")["name"], b"sensor\0")
        self.assertNotIn("name", tree["/sensor@a"])
        paths = ["/proc/device-tree/model", "/proc/device-tree/compatible",
                 "/sys/firmware/devicetree/base/sensor@a/gain",
                 "/proc/device-tree/sensor@a/enabled", "/proc/device-tree/sensor@a/status"]
        values = [b"second\0", b"board,v2\0board,v1\0", bytes.fromhex("0000002a12345678"),
                  b"", b"okay\0"]
        for arch in ("x86_64", "aarch64"):
            result = process_options(*images(arch), {}, tree=tree, dt_properties=paths)
            files = result["linux_files"]["files"]
            self.assertEqual(files, [{"path": p, "bytes_hex": v.hex()}
                                     for p, v in zip(paths, values)])
            with self.assertRaisesRegex(ValueError, "already declared"):
                process_options(*images(arch), result, tree=tree, dt_properties=paths)

    def test_invalid_node_extent_name_offset_and_property_order(self):
        valid = device_tree()
        for length in range(len(valid)):
            with self.assertRaises(ValueError):
                parse_tree(valid[:length])
        for offset, value in ((0, 0), (4, 0xfffffff0), (8, 55), (12, 68), (16, 48),
                              (20, 16), (24, 17), (32, 0xffffffff), (36, 0xfffffff0),
                              (52, 1), (56, 2), (64, 7), (68, 0xffffffff), (72, 0xffffffff)):
            raw = bytearray(valid)
            struct.pack_into(">I", raw, offset, value)
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                parse_tree(bytes(raw))
        for raw in (device_tree(child=b".."), device_tree(child=b"nested/path"),
                    device_tree(child=b"__overlay__"), device_tree(duplicate=True),
                    device_tree(extra=struct.pack(">III", 3, 0, 0)), valid + b"x"):
            with self.assertRaises(ValueError):
                read_tree(io.BytesIO(raw))
        with self.assertRaises(ValueError):
            read_tree(io.BytesIO(valid + valid[:-1]), 0)

    def test_only_explicit_unambiguous_properties_are_exposed(self):
        tree = parse_tree(device_tree())
        model = "/proc/device-tree/model"
        for paths in ([], [model, model], ["/etc/model"], ["/proc/device-tree//model"],
                      ["/proc/device-tree/sensor@a/security-test"], ["/proc/device-tree/missing"],
                      ["/proc/device-tree/sensor@a"], ["/proc/device-tree/../model"]):
            with self.subTest(paths=paths), self.assertRaises(ValueError):
                process_options(*images(), {}, tree=tree, dt_properties=paths)
        with self.assertRaises(ValueError):
            process_options(*images(), {}, dt_properties=[model])
        for key in ("CONFIG_OF", "CONFIG_OF_FLATTREE", "CONFIG_OF_KOBJ", "CONFIG_SYSFS",
                    "CONFIG_PROC_FS"):
            kernel, guest = images()
            kernel["linux_config"]["features"][key] = "n"
            with self.assertRaisesRegex(ValueError, "disables"):
                process_options(kernel, guest, {}, tree=tree, dt_properties=[model])


class DriverAliasTests(unittest.TestCase):
    def test_modaliases_preserve_order_unit_names_device_types_and_status(self):
        tree = parse_tree(device_tree())
        item = of_node(tree, "/")
        self.assertEqual(item["modalias"], "of:NT(null)Cboard,v2Cboard,v1")
        self.assertTrue(item["available"])
        tree["/sensor@a"].update({"name": b"other\0", "device_type": b"spi\0",
                                  "compatible": b"vendor,a b\0vendor,b\0"})
        for status in ("ok", "okay", "disabled", "reserved", "fail", "OK"):
            tree["/sensor@a"]["status"] = status.encode() + b"\0"
            item = of_node(tree, "/sensor@a")
            self.assertEqual(item["modalias"], "of:NsensorTspiCvendor,a_bCvendor,b")
            self.assertEqual(item["available"], status in ("ok", "okay"))

    def test_formatted_aliases_retain_ambiguous_providers(self):
        aliases = DriverAliases()
        aliases.load_index(io.BytesIO(
            b"# generated\nalias platform:demo x\n"
            b"alias of:N*T*Cboard,v2C* first-chip\n"
            b"alias of:N*T*Cboard,v1 first_chip\n"
            b"alias of:Nsens?rT*Cboard,v1 second\n"
            b"alias of:N*Tspi*Cboard,v1 not-a-match\n"))
        found = aliases.match("of:NsensorT(null)Cboard,v2Cboard,v1")
        self.assertEqual(found, [
            {"name": "first_chip", "aliases": ["of:N*T*Cboard,v1", "of:N*T*Cboard,v2C*"]},
            {"name": "second", "aliases": ["of:Nsens?rT*Cboard,v1"]}])
        self.assertEqual(aliases.match("of:NxT(null)Cboard,v11"), [])

    def test_match_exact_tokens_and_kmod_name_normalization(self):
        aliases = DriverAliases()
        aliases.add("a-b", "of:N*T*Cacme,high-temp")
        aliases.add("c", "of:N*T*Cacme,high-tempC*")
        aliases.add("d", "of:N*T*Cvendor,caseCOne")
        for key, name in (("acme,high_temp", "a_b"), ("acme,high-tempCother", "c"),
                          ("vendor,caseCOne", "d")):
            self.assertEqual([c["name"] for c in aliases.match("of:NxT(null)C" + key)], [name])

    def test_bad_of_properties_and_alias_records_fail_closed(self):
        for key, value in (("device_type", b"two\0types\0"), ("status", b"bad"),
                           ("compatible", b"x\0\0"), ("compatible", b"\x01\0")):
            with self.assertRaises(ValueError):
                of_node({"/": {key: value}}, "/")
        for data in (b"alias of:Nx", b"alias of:N* ../a", b"alias of:N* x\0",
                     b"alias of:N[0-9] a", b"not-an-index"):
            with self.assertRaises(ValueError):
                DriverAliases().load_index(io.BytesIO(data))
        with self.assertRaises(ValueError):
            DriverAliases().load_module("a.ko", [{"key": "alias", "value": "of:N*"}])


class CPUTopologyTests(unittest.TestCase):
    def setUp(self):
        self.topology = dict(current=2, node=1, nr_cpu_ids=12, mask_bytes=8,
                             configured=9, affinity=[2, 8], possible="0-4,6,8-10",
                             present="0-3,6,8-10", online="0,1-2,6,8,9\n",
                             kernel_max=63)

    def files(self, result):
        return {item["path"]: bytes.fromhex(item["bytes_hex"])
                for item in result["linux_files"]["files"]}

    def test_task_placement_and_system_masks_are_distinct(self):
        for arch in ("x86_64", "aarch64"):
            kernel, guest = images(arch)
            kernel["linux_config"]["features"].update(CONFIG_SMP="y", CONFIG_NR_CPUS="64")
            result = process_options(kernel, guest, {}, topology=self.topology)
            self.assertEqual(result["linux_kernel"]["cpu"], {
                "current": 2, "node": 1, "nr_cpu_ids": 12, "mask_bytes": 8,
                "configured": 9, "online": 6, "affinity": [2, 8],
            })
            prefix = "/sys/devices/system/cpu/"
            self.assertEqual(self.files(result), {
                prefix + "possible": b"0-4,6,8-10\n", prefix + "present": b"0-3,6,8-10\n",
                prefix + "online": b"0-2,6,8-9\n", prefix + "offline": b"3-4,10\n",
                prefix + "kernel_max": b"63\n",
            })
            without_max = {k: v for k, v in self.topology.items() if k != "kernel_max"}
            self.assertEqual(process_options(kernel, guest, {}, topology=without_max), result)
            with self.assertRaisesRegex(ValueError, "already declared"):
                process_options(kernel, guest, result, topology=self.topology)
            with self.assertRaisesRegex(ValueError, "conflicts"):
                process_options(kernel, guest, {"linux_kernel": {"cpu": {}}},
                                topology=self.topology)

    def test_affinity_changes_require_an_explicit_active_cpuset(self):
        valid = [{"cpu": 8, "node": 2}, {"cpu": 2, "node": 1}, {"cpu": 6, "node": 0}]
        for arch in ("x86_64", "aarch64"):
            kernel, guest = images(arch)
            raw = dict(self.topology, allowed_cpus=valid)
            result = process_options(kernel, guest, {}, topology=raw)
            self.assertEqual(result["linux_kernel"]["cpu"]["allowed_cpus"], valid)
            self.assertIsNot(result["linux_kernel"]["cpu"]["allowed_cpus"][0], valid[0])
            legacy = process_options(kernel, guest, {}, topology=self.topology)
            self.assertEqual(self.files(result), self.files(legacy))
            for bad in ([], {}, None, valid[:1], valid[1:], valid + valid[:1],
                        valid + [6], valid + [{"cpu": 1}], valid + [{"node": 1}],
                        valid + [{"cpu": 1, "node": 0, "extra": 1}],
                        [valid[0], {"cpu": 2, "node": 3}]):
                with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "allowed_cpus"):
                    process_options(kernel, guest, {}, topology=dict(raw, allowed_cpus=bad))
            for cpu, node in [(4, 0), (3, 0), (12, 0), (True, 1), (1, False),
                              (1, -1), (1, 0x80000000), (1.0, 0), (1, 0.0)]:
                bad = valid + [{"cpu": cpu, "node": node}]
                with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "allowed_cpus"):
                    process_options(kernel, guest, {}, topology=dict(raw, allowed_cpus=bad))

    def test_uniprocessor_and_architecture_extra_offline_range(self):
        kernel, guest = images("x86_64")
        kernel["linux_config"]["features"]["CONFIG_SMP"] = "n"
        one = dict(current=0, node=0, nr_cpu_ids=1, mask_bytes=8,
                   configured=1, affinity=[0], possible="0", present="0", online="0")
        for total, expected in ((0, b"\n"), (1, b"\n"), (2, b",1\n"), (6, b",1-5\n")):
            result = process_options(kernel, guest, {}, topology=dict(one, total_cpus=total))
            self.assertEqual(self.files(result)["/sys/devices/system/cpu/offline"], expected)
            self.assertEqual(self.files(result)["/sys/devices/system/cpu/kernel_max"], b"0\n")

    def test_contradictions_and_partial_masks_are_rejected(self):
        kernel, guest = images()
        for key, value in (("possible", ""), ("possible", "1-2,2-4"), ("possible", "0-12"),
                           ("present", "0-11"), ("present", "0-2"), ("present", "3-1"),
                           ("online", "1,0"), ("online", "0,02"), ("online", "0-2,,8"),
                           ("affinity", [2, 2]), ("affinity", [2, 4]), ("affinity", [8]),
                           ("affinity", [2, True]), ("current", True), ("current", 8.0),
                           ("mask_bytes", 16), ("mask_bytes", 7), ("kernel_max", 4),
                           ("node", -1), ("configured", 5), ("configured", 10),
                           ("total_cpus", -1), ("nr_cpu_ids", 0), ("unexpected", 1)):
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                process_options(kernel, guest, {}, topology={**self.topology, key: value})
        for change in ({"CONFIG_SYSFS": "n"}, {"CONFIG_SMP": "n"},
                       {"CONFIG_NR_CPUS": "32"}, {"CONFIG_NR_CPUS": "65x"}):
            kernel, guest = images()
            kernel["linux_config"]["features"].update(change)
            with self.assertRaises(ValueError):
                process_options(kernel, guest, {}, topology=self.topology)

    def test_sparse_masks_must_fit_the_observed_guest_page(self):
        kernel, guest = images()
        ids = ",".join(map(str, range(0, 4096, 2)))
        snapshot = dict(self.topology, possible=ids, present=ids, online=ids, configured=2048,
                        nr_cpu_ids=4096, mask_bytes=512, kernel_max=4095)
        with self.assertRaisesRegex(ValueError, "sysfs page"):
            process_options(kernel, guest, {}, topology=snapshot)
        kernel["linux_arm64_image"] = {"page_size": 16384}
        result = process_options(kernel, guest, {}, topology=snapshot)
        self.assertEqual(self.files(result)["/sys/devices/system/cpu/online"], (ids + "\n").encode())


class ProcessImageTests(unittest.TestCase):
    def test_rseq_config_preserves_unknowns_and_existing_syscall_observations(self):
        for arch in ("aarch64", "x86_64"):
            kernel, guest = images(arch)
            features = kernel["linux_config"]["features"]
            base = {"linux_kernel": {"unavailable_syscalls": ["close_range"]}}
            features["CONFIG_RSEQ"] = "n"
            absent = process_options(kernel, guest, base)
            self.assertEqual(absent["linux_kernel"]["unavailable_syscalls"],
                             ["close_range", "rseq"])
            self.assertEqual(base["linux_kernel"]["unavailable_syscalls"], ["close_range"])
            self.assertEqual(process_options(kernel, guest, absent), absent)
            sample = {"abi": "extended", "clear_on_register": True,
                      "mm_cids": [{"cpu": 3, "mm_cid": 0}]}
            enabled = {"linux_kernel": {"rseq": sample}}
            with self.assertRaisesRegex(ValueError, "CONFIG_RSEQ=n"):
                process_options(kernel, guest, enabled)
            features["CONFIG_RSEQ"] = "y"
            with self.assertRaisesRegex(ValueError, "CONFIG_RSEQ=y"):
                process_options(kernel, guest, absent)
            selected = process_options(kernel, guest, {}, gki_from_image=True)["linux_kernel"]
            self.assertNotIn("unavailable_syscalls", selected)
            self.assertNotIn("rseq", selected)
            features["CONFIG_SCHED_MM_CID"] = "n"
            with self.assertRaisesRegex(ValueError, "SCHED_MM_CID"):
                process_options(kernel, guest, enabled)
            sample["mm_cids"][0]["mm_cid"] = 3
            ok = process_options(kernel, guest, enabled)["linux_kernel"]
            self.assertEqual(ok["rseq"], sample)
            features["CONFIG_DEBUG_RSEQ"] = "y"
            with self.assertRaisesRegex(ValueError, "debug"):
                process_options(kernel, guest, enabled)
            del features["CONFIG_DEBUG_RSEQ"]
            sample["abi"] = "v2"
            features["CONFIG_RSEQ_SLICE_EXTENSION"] = "y"
            with self.assertRaisesRegex(ValueError, "RSEQ_SLICE_EXTENSION"):
                process_options(kernel, guest, enabled)
            features["CONFIG_RSEQ_SLICE_EXTENSION"] = "n"
            features["CONFIG_RSEQ_DEBUG_DEFAULT_ENABLE"] = "y"
            with self.assertRaisesRegex(ValueError, "debug"):
                process_options(kernel, guest, enabled)
            features["CONFIG_RSEQ_DEBUG_DEFAULT_ENABLE"] = "n"
            self.assertEqual(process_options(kernel, guest, enabled)["linux_kernel"]["rseq"],
                             sample)
            features["CONFIG_RSEQ"] = "m"
            with self.assertRaisesRegex(ValueError, "invalid CONFIG_RSEQ"):
                process_options(kernel, guest, {})
            del features["CONFIG_RSEQ"]
            unknown = process_options(kernel, guest, {}, gki_from_image=True)
            self.assertNotIn("unavailable_syscalls", unknown["linux_kernel"])
            with self.assertRaisesRegex(ValueError, "array"):
                process_options(kernel, guest, {"linux_kernel": {"unavailable_syscalls": "rseq"}})

    def test_identity_and_frequency_preserve_existing_observations(self):
        for arch in ("aarch64", "x86_64"):
            kernel, guest = images(arch)
            base = {"android": {"entry_symbol": "identify"}, "linux_kernel": {"tasks": []},
                    "linux_time": {"hrtimer_resolution_ns": 1}}
            result = process_options(kernel, guest, base)
            self.assertNotIn("tick_hz", base["linux_time"])
            self.assertEqual(result["android"], base["android"])
            self.assertEqual(result["linux_time"], {"tick_hz": 300, "hrtimer_resolution_ns": 1})
            self.assertEqual(result["linux_kernel"], {
                "tasks": [], "uname": kernel["linux_identity"]["uname"]})
            self.assertNotIn("linux_files", result)
            self.assertEqual(process_options(kernel, guest, result), result)

    def test_absent_config_and_explicit_branch(self):
        kernel, guest = images()
        del kernel["linux_config"]
        result = process_options(kernel, guest, {}, gki_from_image=True)
        self.assertEqual(result["linux_kernel"]["gki"], "android15-6.6")
        self.assertNotIn("linux_time", result)
        del kernel["linux_identity"]["android_branch"]
        with self.assertRaisesRegex(ValueError, "branch"):
            process_options(kernel, guest, {}, gki_from_image=True)
        self.assertNotIn("gki", process_options(kernel, guest, {})["linux_kernel"])

    def test_uts_strings_are_fixed_bytes_and_never_overwrite_files(self):
        kernel, guest = images()
        base = {"linux_files": {"files": [{"path": "/existing", "bytes_hex": "00"}]}}
        result = process_options(kernel, guest, base, uts_files=True)
        rows = result["linux_files"]["files"]
        self.assertEqual(len(base["linux_files"]["files"]), 1)
        self.assertEqual(len(rows), 6)
        self.assertEqual(rows[0], base["linux_files"]["files"][0])
        self.assertEqual({x["path"]: bytes.fromhex(x["bytes_hex"]) for x in rows[1:]}, {
            "/proc/sys/kernel/ostype": b"Linux\n",
            "/proc/sys/kernel/hostname": b"phone\n",
            "/proc/sys/kernel/osrelease": b"6.6.42-android15-3-test\n",
            "/proc/sys/kernel/version": b"#1 SMP\n",
            "/proc/sys/kernel/domainname": b"example\n"})
        with self.assertRaisesRegex(ValueError, "already declared"):
            process_options(kernel, guest, result, uts_files=True)
        for key in ("CONFIG_PROC_FS", "CONFIG_PROC_SYSCTL"):
            kernel["linux_config"]["features"] = {key: "n"}
            with self.assertRaisesRegex(ValueError, "disables"):
                process_options(kernel, guest, {}, uts_files=True)

    def test_proc_files_preserve_initial_line_and_original_compression(self):
        version = "Linux version 6.6.42-android15-3-test (build@worker) (cc) #1 SMP\n"
        packed = gzip.compress(b"CONFIG_IKCONFIG_PROC=y\n", mtime=123456)
        for arch in ("aarch64", "x86_64"):
            kernel, guest = images(arch)
            kernel["linux_identity"]["proc_version"] = version
            config = kernel["linux_config"]
            config["features"]["CONFIG_IKCONFIG_PROC"] = "y"
            config.update(gzip_size=len(packed), gzip_sha256=hashlib.sha256(packed).hexdigest())
            full = {"gzip_hex": packed.hex()}
            self.assertNotIn("linux_files", process_options(kernel, guest, {}))
            result = process_options(kernel, guest, {}, uts_files=True, proc_version=True,
                                     proc_config=full)
            files = {item["path"]: bytes.fromhex(item["bytes_hex"])
                     for item in result["linux_files"]["files"]}
            self.assertEqual(len(files), 7)
            self.assertEqual(files["/proc/version"], version.encode())
            self.assertEqual(files["/proc/config.gz"], packed)
            for extra in ({"proc_version": True}, {"proc_config": full}):
                with self.assertRaisesRegex(ValueError, "already declared"):
                    process_options(kernel, guest, result, **extra)
            for data in (packed[:-1], packed[:-1] + b"\x01"):
                with self.assertRaisesRegex(ValueError, "changed"):
                    process_options(kernel, guest, {}, proc_config={"gzip_hex": data.hex()})

    def test_proc_files_require_image_evidence(self):
        kernel, guest = images()
        with self.assertRaisesRegex(ValueError, "/proc/version"):
            process_options(kernel, guest, {}, proc_version=True)
        with self.assertRaisesRegex(ValueError, "IKCONFIG_PROC"):
            process_options(kernel, guest, {}, proc_config={})
        kernel["linux_identity"]["proc_version"] = "Linux version test\n"
        kernel["linux_config"]["features"].update(CONFIG_IKCONFIG_PROC="y", CONFIG_PROC_FS="n")
        for extra in ({"proc_version": True}, {"proc_config": {}}):
            with self.assertRaises(ValueError):
                process_options(kernel, guest, {}, **extra)

    def test_conflicting_and_malformed_observations(self):
        kernel, guest = images()
        for options in ([], {"linux_kernel": False}, {"linux_kernel": {"gki": "android12-5.10"}},
                        {"linux_kernel": {"uname": {}}}, {"linux_time": {"tick_hz": 250}},
                        {"linux_time": {"tick_hz": 300.0}}, {"linux_files": {"files": False}},
                        {"linux_files": {"files": [{}]}}):
            with self.subTest(options=options), self.assertRaises(ValueError):
                process_options(kernel, guest, options, uts_files=True)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            json.loads('{"linux_time":{"tick_hz":100,"tick_hz":300}}',
                       object_pairs_hook=unique_object)

    def test_mismatched_or_unsupported_inputs(self):
        kernel, guest = images()
        for fields in ({"arch": "x86_64"}, {"format": "PE"}, {"target_profile": {"domain": "kernel"}}):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                process_options(kernel, {**guest, **fields}, {})
        for fields in ({"linux_identity": None}, {"linux_config": {"error": "invalid stream"}},
                       {"linux_module": {}}, {"linux_config": {"features": {"CONFIG_HZ": "n"}}},
                       {"linux_arm64_image": {"page_size": 8192}},
                       {"linux_arm64_image": {"page_size": 4096.0}}):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                process_options({**kernel, **fields}, guest, {})
        with self.assertRaises(ValueError):
            process_options(*images("i386"), {})

    def test_arm64_boot_fields_apply_without_an_embedded_configuration(self):
        kernel, guest = images()
        del kernel["linux_config"]
        for size in (4096, 16384, 65536):
            kernel["linux_arm64_image"] = {"page_size": size}
            prepared = process_options(kernel, guest, {})
            self.assertEqual(prepared["linux_kernel"]["page_size"], size)
            self.assertEqual(process_options(kernel, guest, prepared), prepared)
        kernel["linux_arm64_image"]["endianness"] = "big"
        with self.assertRaisesRegex(ValueError, "little-endian"):
            process_options(kernel, guest, {})

    def test_page_granule_uses_consistent_observations(self):
        for size in (4, 16, 64):
            kernel, guest = images()
            features = kernel["linux_config"]["features"]
            features[f"CONFIG_ARM64_{size}K_PAGES"] = "y"
            expected = size * 1024
            other = 4096 if size > 4 else 16384
            self.assertEqual(process_options(kernel, guest, {})["linux_kernel"]["page_size"],
                             expected)
            kernel["linux_arm64_image"] = {"page_size": expected}
            with self.assertRaisesRegex(ValueError, "linux_kernel.page_size"):
                process_options(kernel, guest, {"linux_kernel": {"page_size": other}})
            kernel["linux_arm64_image"]["page_size"] = other
            with self.assertRaisesRegex(ValueError, "conflicting"):
                process_options(kernel, guest, {})
            del kernel["linux_arm64_image"]
            features[f"CONFIG_ARM64_{other // 1024}K_PAGES"] = "y"
            with self.assertRaisesRegex(ValueError, "conflicting"):
                process_options(kernel, guest, {})
        with self.assertRaisesRegex(ValueError, "x86-64"):
            process_options(*images("x86_64"), {"linux_kernel": {"page_size": 16384}})


if __name__ == "__main__":
    unittest.main()
