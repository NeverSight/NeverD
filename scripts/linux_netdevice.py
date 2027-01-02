"""Validate the LP64 field offsets accessed by the guest net_device model."""
from __future__ import annotations

# Offset, size and type are checked against the actual target layout.
# reg_state only consumes its low byte on the older bitfield ABI.
FIELDS = {
    "name": (16, 1, "char [16]"),
    "flags": (4, 4, "uint32_t"),
    "priv_flags": (8, 8, "uint64_t"),
    "netdev_ops": (8, 8, "const struct net_device_ops *"),
    "ifindex": (4, 4, "int32_t"),
    "hard_header_len": (2, 2, "uint16_t"),
    "mtu": (4, 4, "uint32_t"),
    "min_mtu": (4, 4, "uint32_t"),
    "max_mtu": (4, 4, "uint32_t"),
    "type": (2, 2, "uint16_t"),
    "min_header_len": (1, 1, "uint8_t"),
    "name_assign_type": (1, 1, "uint8_t"),
    "header_ops": (8, 8, "const struct header_ops *"),
    "addr_len": (1, 1, "uint8_t"),
    "dev_addr": (8, 8, "const uint8_t *"),
    "broadcast": (32, 1, "uint8_t [32]"),
    "num_tx_queues": (4, 4, "uint32_t"),
    "real_num_tx_queues": (4, 4, "uint32_t"),
    "num_rx_queues": (4, 4, "uint32_t"),
    "real_num_rx_queues": (4, 4, "uint32_t"),
    "tx_queue_len": (4, 4, "uint32_t"),
    "reg_state": (1, 1, "u8"),
    "needs_free_netdev": (1, 1, "bool"),
    "priv_destructor": (8, 8, "void (*)(struct net_device *)"),
    "nd_net": (8, 8, "struct possible_net_t"),
    "dev_addr_shadow": (32, 4, "u8 [32]"),
}


def check_layout(layout):
    if (not isinstance(layout, dict) or layout.keys() != FIELDS.keys() | {"size", "ops_size"} or
            not all(type(v) is int for v in layout.values())):
        raise ValueError("expected all net_device layout fields")
    size, ops = layout["size"], layout["ops_size"]
    if not 512 <= size <= 8192 or size % 8 or not 88 <= ops <= 4096 or ops % 8:
        raise ValueError("unsupported net_device or net_device_ops size")
    used = set()
    for name, (width, alignment, _) in FIELDS.items():
        pos = layout[name]
        if pos % alignment or not 0 <= pos <= size - width:
            raise ValueError(f"invalid net_device offset for {name}")
        span = range(pos, pos + width)
        if not used.isdisjoint(span):
            raise ValueError(f"overlapping net_device field {name}")
        used.update(span)


def private_flags(fields):
    # The fast-path union overlays the low private flag bits. Use the
    # unqualified member only, never a similarly named nested alias.
    candidates = []
    for union in fields:
        if (union["kind"] != "union" or union["name"] or union["size"] != 8 or
                union["offset"] != 0 or union["bitOffset"] != 0):
            continue
        for member in union["members"]:
            if (member["kind"] == "struct" and not member["name"] and member["size"] == 8 and
                    member["offset"] == 0 and member["bitOffset"] == 0):
                candidates.extend(m for m in member["members"] if m["name"] == "priv_flags")
    if len(candidates) != 1:
        raise ValueError("expected one anonymous net_device.priv_flags member")
    field = candidates[0]
    if (field["kind"] != "bitfield" or field["type"] != "uint64_t" or field["size"] != 8 or
            field["offset"] != 0 or field["storageOffset"] != 0 or field["bitOffset"] != 0 or
            field["bitWidth"] != 32):
        raise ValueError("unsupported net_device.priv_flags bitfield")
    return 0


def registration_offset(dev, require_field):
    """Read the registration byte in both the enum bitfield and u8 layouts."""
    entries = [m for m in dev["members"] if m["name"] == "reg_state"]
    if len(entries) != 1:
        raise ValueError("expected one net_device.reg_state member")
    field = entries[0]
    pos = field["offset"]
    if type(pos) is not int or not 0 <= pos < dev["size"]:
        raise ValueError("invalid net_device.reg_state offset")
    if field["kind"] == "bitfield":
        if (field["size"] != 4 or field["type"] != "enum /* anonymous */" or
                field["storageOffset"] != pos or field["bitOffset"] != pos * 8 or
                field["bitWidth"] != 8 or pos % 4 or pos > dev["size"] - 4):
            raise ValueError("unsupported net_device.reg_state bitfield")
    else:
        require_field(entries, "reg_state", pos, 1, "u8")
    return pos


def net_device_layout(struct, require_field):
    """Extract checked byte offsets from the kernel BTF, including anonymous fields."""
    dev, ops, net = struct("net_device"), struct("net_device_ops"), struct("possible_net_t")
    if net["size"] != 8:
        raise ValueError("unsupported possible_net_t size")
    require_field(net["members"], "net", 0, 8, "struct net *")
    for name, pos, spelling in (
            ("ndo_init", 0, "int32_t (*)(struct net_device *)"),
            ("ndo_uninit", 8, "void (*)(struct net_device *)"),
            ("ndo_start_xmit", 32, "netdev_tx_t (*)(struct sk_buff *, struct net_device *)"),
            ("ndo_set_mac_address", 72, "int32_t (*)(struct net_device *, void *)"),
            ("ndo_validate_addr", 80, "int32_t (*)(struct net_device *)")):
        require_field(ops["members"], name, pos, 8, spelling)
    fields = dev["members"]
    layout = dict(size=dev["size"], ops_size=ops["size"])
    for name, (width, _, spelling) in FIELDS.items():
        if name == "reg_state":
            layout[name] = registration_offset(dev, require_field)
            continue
        matches = [m for m in fields if m["name"] == name]
        if name == "priv_flags" and not matches:
            layout[name] = private_flags(fields)
            continue
        if len(matches) != 1:
            raise ValueError(f"expected one net_device.{name} member")
        field = matches[0]
        pos = field["offset"]
        require_field(matches, name, pos, width, spelling)
        layout[name] = pos
    check_layout(layout)
    return layout
