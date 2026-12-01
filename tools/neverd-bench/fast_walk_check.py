#!/usr/bin/env python3
"""Compare the fast decompile route's walk with the default builder's.

    fast_walk_check.py REFERENCE.low WALK [--list N]

REFERENCE.low is what `neverd lift --dump-low IMAGE` wrote; WALK is what
`neverd-fast-check --walk=WALK IMAGE` wrote. For the functions both kept the
script compares the set of instruction addresses and, for each instruction
both have, the set of instructions it leads to. A value check cannot find a
wrong walk, since it evaluates the blocks the walk produced; this can.

The two builders are allowed to differ: one may resolve a jump table the
other leaves, or know that a function never returns where the other does
not. The script reports and classifies every difference and exits 0; read
the classes. Exit status 2 means an input could not be read.
"""

from __future__ import annotations

import argparse
import collections
import re
import sys

FUNCTION = re.compile(r"^func (\S+) @ 0x([0-9A-Fa-f]+)")
BLOCK = re.compile(
    r"^\s+block (\d+) \[0x([0-9A-Fa-f]+) - 0x([0-9A-Fa-f]+)\] succs=\[([^\]]*)\]")
OPERATION = re.compile(r"^\s+\[0x([0-9A-F]+)\.\d+\] (\S+)")


def read_reference(path):
    """Entry -> {instruction address: set of successors, or 'end'}."""
    functions = {}
    entry, blocks, block = None, {}, None

    def finish():
        if entry is None:
            return
        starts = {number: (min(addresses) if addresses else start)
                  for number, (start, addresses, _) in blocks.items()}
        leads = {}
        for start, addresses, successors in blocks.values():
            # By address: the listing has the instruction of a delay slot
            # where it runs, among the operations of the transfer that
            # carries it.
            addresses.sort()
            for index, address in enumerate(addresses):
                if index + 1 < len(addresses):
                    leads[address] = {addresses[index + 1]}
                else:
                    leads[address] = {starts[number] for number in successors
                                      if number in starts} or {"end"}
        functions[entry] = leads

    with open(path, errors="replace") as lines:
        for line in lines:
            m = FUNCTION.match(line)
            if m:
                finish()
                entry, blocks, block = int(m.group(2), 16), {}, None
                continue
            m = BLOCK.match(line)
            if m and entry is not None:
                block = int(m.group(1))
                blocks[block] = (int(m.group(2), 16), [],
                                 [int(x) for x in m.group(4).split(",")
                                  if x.strip()])
                continue
            m = OPERATION.match(line)
            if m and entry is not None and block is not None:
                address = int(m.group(1), 16)
                addresses = blocks[block][1]
                if address not in addresses[-2:]:
                    addresses.append(address)
    finish()
    return functions


def read_walk(path):
    """The same for the fast route, and the functions it left out."""
    functions, left_out, current = {}, {}, None
    with open(path) as lines:
        for line in lines:
            parts = line.split()
            if not parts:
                continue
            if parts[0] == "F":
                current = int(parts[1], 16)
                functions[current] = {}
            elif parts[0] == "X":
                left_out[int(parts[1], 16)] = " ".join(parts[2:])
            elif parts[0] == "I":
                address, how = int(parts[1], 16), parts[2]
                target = None if parts[3] == "-" else int(parts[3], 16)
                following, marks = int(parts[4], 16), parts[5]
                leads = set()
                if how == "N":
                    # A call that never returns and a run into the next
                    # function end the path.
                    leads.add("end" if "K" in marks or "F" in marks
                              else following)
                elif how == "J":
                    leads.add("end" if "L" in marks else target)
                elif how == "C":
                    if "L" not in marks:
                        leads.add(target)
                    if "F" not in marks:
                        leads.add(following)
                elif how == "X" and "table" in parts[6:]:
                    leads.update(int(x, 16)
                                 for x in parts[parts.index("table") + 1:])
                functions[current][address] = leads or {"end"}
    return functions, left_out


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("reference", help="output of neverd lift --dump-low")
    parser.add_argument("walk", help="output of neverd-fast-check --walk")
    parser.add_argument("--list", type=int, default=0,
                        help="show this many differing functions")
    args = parser.parse_args()
    try:
        reference = read_reference(args.reference)
        fast, left_out = read_walk(args.walk)
    except OSError as failure:
        print(failure)
        return 2

    both = sorted(set(reference) & set(fast))
    print("functions: reference %d, fast kept %d, fast left out %d, only "
          "reference %d, only fast %d" % (
              len(reference), len(fast), len(left_out),
              len(set(reference) - set(fast) - set(left_out)),
              len((set(fast) | set(left_out)) - set(reference))))
    reasons = collections.Counter(re.sub(r"0x[0-9A-Fa-f]+", "ADDR", reason)
                                  for reason in left_out.values())
    for reason, count in reasons.most_common(6):
        print("  left out %d: %s" % (count, reason))
    print("instructions in functions both keep: reference %d, fast %d" % (
        sum(len(reference[e]) for e in both), sum(len(fast[e]) for e in both)))

    same_addresses = same_leads = 0
    address_rows, lead_rows = [], []
    for entry in both:
        ours, theirs = fast[entry], reference[entry]
        if set(ours) == set(theirs):
            same_addresses += 1
        else:
            address_rows.append((entry, sorted(set(theirs) - set(ours)),
                                 sorted(set(ours) - set(theirs))))
        differing = [(address, theirs[address], ours[address])
                     for address in set(ours) & set(theirs)
                     if ours[address] != theirs[address]]
        if differing:
            lead_rows.append((entry, differing))
        else:
            same_leads += 1
    print("same instruction addresses: %d of %d; same successors on shared "
          "instructions: %d of %d" % (same_addresses, len(both), same_leads,
                                      len(both)))

    def shape(leads):
        return tuple(sorted(x if isinstance(x, str) else "address"
                            for x in leads))

    classes = collections.Counter()
    for _, differing in lead_rows:
        for _, theirs, ours in differing:
            classes[(shape(theirs), shape(ours))] += 1
    for (theirs, ours), count in classes.most_common(12):
        print("  %6d successor differences: reference %s, fast %s" % (
            count, theirs, ours))
    address_rows.sort(key=lambda row: -(len(row[1]) + len(row[2])))
    for entry, missed, extra in address_rows[:args.list]:
        print("  0x%x: fast lacks %d instructions (first 0x%x), has %d more "
              "(first 0x%x)" % (entry, len(missed), missed[0] if missed else 0,
                                len(extra), extra[0] if extra else 0))
    for entry, differing in lead_rows[:args.list]:
        address, theirs, ours = min(differing, key=lambda row: row[0])

        def show(leads):
            return "{" + ", ".join(sorted(
                hex(x) if isinstance(x, int) else x for x in leads)) + "}"

        print("  0x%x: %d successor differences, first at 0x%x: reference "
              "%s, fast %s" % (entry, len(differing), address, show(theirs),
                               show(ours)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
