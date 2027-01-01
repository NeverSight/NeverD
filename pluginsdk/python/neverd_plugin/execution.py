"""Persistent execution of a guest workload through the public NeverD ABI."""

from __future__ import annotations

from contextlib import contextmanager
import ctypes
from itertools import count
import json
import os
from types import TracebackType
from typing import Any, Iterator, Mapping
import weakref

from . import abi
from .api import NeverDError, _decode_json, _utf8_argument
from .ffi import HostAPI


def _encode(value: Mapping[str, object]) -> bytes:
    if not isinstance(value, Mapping):
        raise TypeError("execution JSON requires a mapping")
    return json.dumps(dict(value), allow_nan=False, separators=(",", ":")).encode()


@contextmanager
def _error(host: HostAPI) -> Iterator[ctypes.c_void_p]:
    """The module and execution APIs return independent owned diagnostics."""
    error = ctypes.c_void_p()
    try:
        yield error
        if error.value:
            raise NeverDError(ctypes.string_at(error).decode("utf-8"))
    finally:
        if error.value:
            host.call("neverd_free_string", ctypes.cast(error, ctypes.c_char_p))


def _call(host: HostAPI, name: str, *args: object) -> int:
    with _error(host) as error:
        result = host.call(name, *args, ctypes.byref(error))
    if not isinstance(result, int) or not result:
        raise NeverDError(f"{name} failed without a diagnostic")
    return result


def _sources(
    host: HostAPI, modules: Mapping[str, object] | str | os.PathLike[str] | None
) -> int:
    if modules is None:
        return _call(host, "neverd_module_set_create_v1", None)
    if isinstance(modules, Mapping):
        options = abi.NeverDModuleSetOptionsV1(
            ctypes.sizeof(abi.NeverDModuleSetOptionsV1), _encode(modules), None
        )
        return _call(host, "neverd_module_set_create_v1", ctypes.byref(options))
    path = _utf8_argument("module catalogue", os.fspath(modules), allow_empty=False)
    return _call(host, "neverd_module_set_from_file", path)


class Execution:
    """An owned, initially stopped guest. Use as a context manager or call close().

    Pass the same configuration and module catalogue as the execution CLI.
    An in-memory catalogue can specify its own absolute base_directory. A file
    keeps the native reader's path rules. By default the embedded host provides
    the ABI. Outside NeverD pass HostAPI(ctypes.CDLL(library_path)).
    """

    def __init__(
        self,
        configuration: Mapping[str, object],
        *,
        modules: Mapping[str, object] | str | os.PathLike[str] | None = None,
        host: HostAPI | None = None,
    ) -> None:
        config = _encode(configuration)
        self._host = host if host is not None else HostAPI()
        self._ids = count(1)
        source = _sources(self._host, modules)
        try:
            options = abi.NeverDExecutionOptionsV1(
                ctypes.sizeof(abi.NeverDExecutionOptionsV1), source, config
            )
            self._handle = _call(
                self._host, "neverd_execution_create_v1", ctypes.byref(options)
            )
            self._release = weakref.finalize(
                self, self._host.call, "neverd_execution_destroy", self._handle, None
            )
        finally:
            # Creation retains the native catalogue for the execution's lifetime.
            _call(self._host, "neverd_module_set_destroy", source)

    def __enter__(self) -> Execution:
        self._require_open()
        return self

    def __exit__(
        self,
        exc_type: type[BaseException] | None,
        exc: BaseException | None,
        traceback: TracebackType | None,
    ) -> None:
        self.close()

    def _require_open(self) -> None:
        if not self._release.alive:
            raise NeverDError("execution is closed")

    def close(self) -> None:
        """Release the workload. A busy native workload remains open for retry."""
        if self._release.alive:
            _call(self._host, "neverd_execution_destroy", self._handle)
            self._release.detach()

    def command(self, op: str, **fields: object) -> dict[str, Any]:
        """Run one synchronous command and return its result object.

        State and pause can be requested from another thread during a run.
        The host owns operation validation, limits and guest state transitions.
        """
        self._require_open()
        if "id" in fields:
            raise ValueError("execution command IDs are assigned automatically")
        identity = str(next(self._ids))
        request = _encode({"id": identity, "op": op, **fields})
        with _error(self._host) as error:
            text = self._host.owned_string(
                "neverd_execution_command_json", self._handle, request, ctypes.byref(error)
            )
        response = _decode_json("execution command", text)
        if (
            not isinstance(response, dict)
            or response.get("schema_version") != 1
            or response.get("id") != identity
            or response.get("ok") is not True
        ):
            raise NeverDError("invalid execution command response")
        result = response.get("result")
        if not isinstance(result, dict):
            raise NeverDError("invalid execution command result")
        return result
