#!/usr/bin/env python3
"""The files of the C support library, from the engine, by the names a
source's `neverd.support` note gives, with no binary open."""
import sys

from transport_test import Client


def run(executable):
    with Client(executable) as client:
        assert "support_files" in client.hello["capabilities"], client.hello
        result = client.call("support_files", {"names": ["neverd_go.c", "neverd_go.h"]})
        assert result["status"] == "ok", result
        assert result["payload"]["files"] == [
            {"name": "neverd_go.c", "text": "/* fixture neverd_go.c */\n"},
            {"name": "neverd_go.h", "text": "/* fixture neverd_go.h */\n"},
        ], result
        # A request names files, a few of them, each one the library has.
        for payload in ({}, {"names": []}, {"names": "neverd_go.c"}, {"names": [1]},
                        {"names": ["neverd_go.c"], "other": 1},
                        {"names": ["neverd_go.c"] * 1000},
                        {"names": ["../neverd_go.c"]}, {"names": ["neverd_missing.h"]}):
            refused = client.call("support_files", payload)
            assert refused["status"] != "ok", (payload, refused)
            assert refused["error"]["code"] == "invalid_request", (payload, refused)


if __name__ == "__main__":
    run(sys.argv[1])
