"""Turn one observed Linux CPU placement into syscall options and sysfs bytes."""

from __future__ import annotations

import re


MAX_CPUS = 8192  # LinuxKernelOptions / KernelCPULimit
SYSFS = "/sys/devices/system/cpu/"
RANGE = re.compile(r"(0|[1-9][0-9]{0,3})(?:-(0|[1-9][0-9]{0,3}))?")


def _mask(text, key, limit):
    """Read an ordered CPU list in the notation used by the CPU subsystem."""
    if not isinstance(text, str) or len(text) > 5 * MAX_CPUS:
        raise ValueError(f"expected a CPU list for {key}")
    ids = set()
    previous = -1
    for part in text.removesuffix("\n").split(","):
        match = RANGE.fullmatch(part)
        if not match:
            raise ValueError(f"invalid CPU list for {key}")
        start = int(match[1])
        end = int(match[2] or match[1])
        if not previous < start <= end < limit:
            raise ValueError(f"unordered, overlapping or out-of-range CPU list for {key}")
        ids.update(range(start, end + 1))
        previous = end
    return ids


def _span(start, end):
    return str(start) if start == end else f"{start}-{end}"


def _format(ids):
    spans = []
    for cpu in sorted(ids):
        if cpu - 1 not in ids:
            start = cpu
        if cpu + 1 not in ids:
            spans.append(_span(start, cpu))
    return ",".join(spans)


def cpu_topology(snapshot, features, page_size):
    """Preserve explicit placement. An online mask alone says nothing about task affinity."""
    required = {"current", "node", "nr_cpu_ids", "mask_bytes", "configured",
                "affinity", "possible", "present", "online"}
    if not isinstance(snapshot, dict) or not required <= snapshot.keys():
        raise ValueError("CPU topology requires placement, affinity and three CPU lists")
    if snapshot.keys() - required - {"kernel_max", "total_cpus", "allowed_cpus"}:
        raise ValueError("unknown CPU topology field")
    if features.get("CONFIG_SYSFS") == "n":
        raise ValueError("kernel configuration disables sysfs")

    def number(key, low, high):
        value = snapshot[key]
        if type(value) is not int or not low <= value <= high:
            raise ValueError(f"invalid CPU topology field {key}")
        return value

    compiled = features.get("CONFIG_NR_CPUS")
    if compiled is not None:
        if not isinstance(compiled, str) or not re.fullmatch(r"[1-9][0-9]{0,3}", compiled):
            raise ValueError("invalid CONFIG_NR_CPUS in kernel configuration")
        compiled = int(compiled) - 1
    if features.get("CONFIG_SMP") == "n":
        if compiled not in (None, 0):
            raise ValueError("CONFIG_NR_CPUS conflicts with a uniprocessor kernel")
        compiled = 0
    if "kernel_max" in snapshot:
        maximum = number("kernel_max", 0, MAX_CPUS - 1)
        if compiled is not None and maximum != compiled:
            raise ValueError("kernel_max conflicts with the kernel configuration")
    elif compiled is None or compiled >= MAX_CPUS:
        raise ValueError("CPU topology requires a supported kernel_max or CONFIG_NR_CPUS")
    else:
        maximum = compiled

    limit = number("nr_cpu_ids", 1, maximum + 1)
    masks = {key: _mask(snapshot[key], key, limit) for key in ("possible", "present", "online")}
    if not masks["online"] <= masks["present"] <= masks["possible"]:
        raise ValueError("online CPUs must be present and present CPUs must be possible")
    online = len(masks["online"])
    configured = number("configured", online, len(masks["possible"]))
    width = number("mask_bytes", 8, (maximum // 64 + 1) * 8)
    if width % 8 or width * 8 < limit:
        raise ValueError("mask_bytes must cover nr_cpu_ids in whole LP64 words")
    current = number("current", 0, limit - 1)
    node = number("node", 0, 0x7fffffff)
    affinity = snapshot["affinity"]
    if (not isinstance(affinity, list) or len(affinity) > online or
            any(type(i) is not int or i not in masks["online"] for i in affinity) or
            len(set(affinity)) != len(affinity) or current not in affinity):
        raise ValueError("affinity must include current and contain unique online CPU IDs")
    placement = {"current": current, "node": node, "nr_cpu_ids": limit, "mask_bytes": width,
                 "configured": configured, "online": online, "affinity": affinity.copy()}
    if "allowed_cpus" in snapshot:
        entries = snapshot["allowed_cpus"]
        if not isinstance(entries, list) or not 0 < len(entries) <= online:
            raise ValueError("allowed_cpus requires the active cpuset and its NUMA nodes")
        allowed = {}
        for item in entries:
            if not isinstance(item, dict) or item.keys() != {"cpu", "node"}:
                raise ValueError("each allowed_cpus entry requires a CPU and a node")
            cpu, numa = item["cpu"], item["node"]
            if (type(cpu) is not int or cpu not in masks["online"] or cpu in allowed or
                    type(numa) is not int or not 0 <= numa <= 0x7fffffff):
                raise ValueError("allowed_cpus requires unique online CPUs with valid nodes")
            allowed[cpu] = numa
        if not set(affinity) <= allowed.keys() or allowed[current] != node:
            raise ValueError("allowed_cpus conflicts with current placement or affinity")
        placement["allowed_cpus"] = [item.copy() for item in entries]

    files = {name: _format(ids) for name, ids in masks.items()}
    files["kernel_max"] = str(maximum)
    files["offline"] = _format(masks["possible"] - masks["online"])
    if "total_cpus" in snapshot:
        total = number("total_cpus", 0, 0x7fffffff)
        if total > limit:
            # drivers/base/cpu.c emits this comma even with an empty first list.
            files["offline"] += "," + _span(limit, total - 1)
    if any(len(value) + 1 >= page_size for value in files.values()):
        raise ValueError("CPU list exceeds the guest sysfs page")
    return placement, {SYSFS + name: (value + "\n").encode("ascii")
                       for name, value in files.items()}
