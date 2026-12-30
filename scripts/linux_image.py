"""Read NeverD's Linux header observations for local workload preparation."""
import json
import re
import subprocess


def guest_unsigned(value):
    if isinstance(value, str):
        if re.fullmatch(r"0[xX][0-9a-fA-F]+", value):
            value = int(value, 16)
        elif re.fullmatch(r"[0-9]+", value):
            digits = value.lstrip("0") or "0"
            if len(digits) > 20:
                return None
            value = int(digits, 10)
    return value if type(value) is int and 0 <= value < 1 << 64 else None


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON field {key}")
        result[key] = value
    return result


def kernel_parameters(kernel):
    """Reconcile kernel build settings with the selected arm64 Image."""
    arch = kernel["arch"]
    config = kernel.get("linux_config", {})
    if "error" in config:
        raise ValueError(config["error"])
    features = config.get("features", {})
    image = kernel.get("linux_arm64_image", {})
    if image.get("endianness") == "big":
        raise ValueError("these Linux profiles require little-endian inputs")
    page = image.get("page_size")
    if page is not None and (type(page) is not int or page not in (4096, 16384, 65536)):
        raise ValueError("invalid arm64 Image page size")
    for size in (4, 16, 64):
        if features.get(f"CONFIG_ARM64_{size}K_PAGES") == "y":
            if page is not None and page != size * 1024:
                raise ValueError("conflicting kernel page sizes")
            page = size * 1024
    if page is not None and arch != "aarch64":
        raise ValueError("arm64 page size supplied by an incompatible architecture")
    hz = None
    if "CONFIG_HZ" in features:
        hz = features["CONFIG_HZ"]
        if not isinstance(hz, str) or not re.fullmatch(r"[1-9][0-9]*", hz):
            raise ValueError("invalid CONFIG_HZ in kernel configuration")
        hz = int(hz)
        # Both execution environments use the Linux SHIFT_HZ range.
        if not 12 <= hz < 12288:
            raise ValueError("CONFIG_HZ must be between 12 and 12287")
    return features, page, hz


def module_records(cli, path, timeout):
    """Read ordered .modinfo key/value records for an explicit module."""
    return _headers(cli, path, timeout, ["--modinfo"])["records"]


def image_headers(cli, path, timeout, *, kernel_config=False):
    return _headers(cli, path, timeout, ["--kernel-config"] if kernel_config else [])


def module_imports(cli, path, timeout):
    return _headers(cli, path, timeout, ["--module-imports"])


def kernel_exports(cli, path, timeout):
    return _headers(cli, path, timeout, ["--kernel-exports"])


def image_bytes(cli, path, timeout, address, size):
    """Read a complete range at the image's link-time address."""
    path = path.resolve(strict=True)
    result = subprocess.run([cli, "hex", "--json", "--no-debug", f"--addr={address:#x}",
                             f"--size={size}", path], capture_output=True, timeout=timeout)
    if result.returncode:
        error = result.stderr[-2048:].decode(errors="replace").strip()
        raise ValueError(f"{path}: {error}")
    row = json.loads(result.stdout)
    data = bytes.fromhex(row["bytes"])
    if int(row["addr"], 0) != address or row["size"] != size or len(data) != size:
        raise ValueError(f"expected {size} bytes at {address:#x} in {path}")
    return data


def image_table(cli, path, timeout, table):
    """Read an image table using the same load addresses as image_bytes."""
    if table not in ("symbols", "sections", "relocs"):
        raise ValueError(f"unsupported image table {table}")
    rows = _query(cli, path, timeout, table, [])
    if not isinstance(rows, list) or not all(isinstance(row, dict) for row in rows):
        raise ValueError(f"expected a list of {table} in {path}")
    return rows


def _headers(cli, path, timeout, flags):
    return _query(cli, path, timeout, "headers", flags)


def _query(cli, path, timeout, command, flags):
    path = path.resolve(strict=True)
    if not path.is_file():
        raise ValueError(f"expected an ordinary file, got {path}")
    result = subprocess.run([cli, command, "--json", "--no-debug", *flags, path],
                            capture_output=True, timeout=timeout)
    if result.returncode:
        error = result.stderr[-2048:].decode(errors="replace").strip()
        raise ValueError(f"{path}: {error}")
    return json.loads(result.stdout)
