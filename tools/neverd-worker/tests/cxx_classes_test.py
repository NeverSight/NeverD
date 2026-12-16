#!/usr/bin/env python3
"""Real worker: C++ classes from run-time type information, and what each
caller passes a function, as the classes and call_arguments operations
answer for a compiled shared object."""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path
from transport_test import Client
from source_variable_types_test import ok

SOURCE = r"""
struct Shape { virtual int area() const; virtual int sides() const; int tag = 1; };
struct Square : Shape { int area() const override; int side = 2; };
int Shape::area() const { return tag; }
int Shape::sides() const { return 4; }
int Square::area() const { return side * side; }
extern "C" {
__attribute__((noinline)) int pick(const char *xs, long i) { return xs[i]; }
int first(char **v) { return pick(v[0], 3); }
int second(const char *s, long n) { return pick(s, n + 1); }
}
"""


def run(worker, compiler):
    if not compiler:
        print("SKIP: no compiler builds the fixture")
        return 77
    with tempfile.TemporaryDirectory(prefix="neverd-classes-") as directory:
        root = Path(directory)
        source = root / "shapes.cpp"
        source.write_text(SOURCE)
        library = root / "shapes.so"
        # Hidden symbols are called directly, not through PLT stubs.
        built = subprocess.run(
            [compiler, "-x", "c++", "-O1", "-fPIC", "-fvisibility=hidden",
             "-shared", "-nostdlib", "-o", str(library), str(source)],
            capture_output=True, text=True, timeout=120)
        if built.returncode:
            print("SKIP: %s cannot build the fixture: %s" % (compiler, built.stderr))
            return 77
        with Client(worker) as client:
            ok(client, "open", {"path": str(library)})
            classes = ok(client, "classes", {"filter": "S"})
            named = {row["name"]: row for row in classes["items"]}
            assert {"Shape", "Square"} <= named.keys(), classes
            assert [base["name"] for base in named["Square"]["bases"]] == ["Shape"], named
            table, = named["Square"]["vtables"]
            assert len(table["slots"]) == 2, table
            functions = ok(client, "functions", {"filter": "pick", "limit": 8})["items"]
            pick = next(row for row in functions if row.get("name") == "pick")
            calls = ok(client, "call_arguments",
                       {"address": pick["address"], "max_callers": 4})
            assert calls["callers"] == 2 and calls["complete"], calls
            by_caller = {row["caller_name"]: row for row in calls["calls"]}
            assert by_caller["first"]["arguments"][1].endswith("3"), by_caller
            assert len(by_caller["second"]["arguments"]) == 2, by_caller
            refused = client.call("call_arguments",
                                  {"address": pick["address"], "max_callers": 0})
            assert refused["status"] == "error", refused
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("worker")
    parser.add_argument("--cc")
    arguments = parser.parse_args()
    sys.exit(run(arguments.worker, arguments.cc))
