#!/usr/bin/env python3
"""Exercise ordinary chats through the shipped stdio workspace and loopback HTTP.

No API account, live model, project objects or fixtures outside the temp tree.
CTest supplies the wall-clock bound, including a hung CLI or missing response.
"""

import argparse
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
from queue import SimpleQueue
import subprocess
import sys
import tempfile
import threading
import time

DRAFT = "Part A: the wind.\n\n## Last line\n"
TAIL = "Part B: BLUE-KITE"
HEADING = "## Last line\n"
QUESTION = "Finish the poem."
RULE = "Keep BLUE-KITE as the closing word."
NOTES = [f"Note {i}: " + "The wind. The sky. " * 2100 for i in range(1, 4)]
SUMMARY = json.dumps(
    dict(objective="Keep BLUE-KITE", facts=[], evidence=[], open_questions=[], next_steps=[])
)
USAGE = dict(
    prompt_tokens=112,
    completion_tokens=30,
    prompt_cache_hit_tokens=90,
    prompt_cache_miss_tokens=22,
    completion_tokens_details=dict(reasoning_tokens=13),
)
BUSY = (503, "busy")
# Track the actual discarded fragment, not a word also used in instructions.
PREFLIGHT_REASONING = "fixture-preflight-reasoning"
OVERFLOW = (400, "context_length_exceeded")
LEGACY = dict(model="text-fixture", completionTokenField="max_tokens")
DATE = "Sat, 01 Jan 2000 00:00:00 GMT"
# The replay client runs serve --stdio with --language zh-CN.
INCONSISTENT_STREAM = "响应流不一致"
INCOMPLETE_RESPONSE = "模型未完成响应。"


def chat(text, stop="stop", *, native=False, tokens=112, cached=90):
    message = dict(role="assistant", content=text)
    if native:
        message["reasoning_content"] = "fixture-private"
    usage = dict(
        USAGE,
        prompt_tokens=tokens,
        prompt_cache_hit_tokens=cached,
        prompt_cache_miss_tokens=tokens - cached,
    )
    return dict(choices=[dict(index=0, message=message, finish_reason=stop)], usage=usage)


def frame(text, stop=None):
    choice = dict(index=0, delta=dict(content=text), finish_reason=stop)
    return (
        b"data: "
        + json.dumps(dict(choices=[choice], usage=USAGE if stop else None)).encode()
        + b"\n\n"
    )


def stream(text, stop="stop", done=True):
    return frame(text) + frame("", stop) + (b"data: [DONE]\n\n" if done else b"")


def packet(**data):
    return b"data: " + json.dumps(data).encode() + b"\n\n"


def prompt_filter_preamble(**changes):
    header = dict(id="", object="", model="", created=0, choices=[],
                  prompt_filter_results=[dict(prompt_index=0, content_filter_results={})])
    return packet(**(header | changes))


def response_item(text):
    return dict(type="message", role="assistant", content=[dict(type="output_text", text=text)])


def protocol_reply(protocol, text, *, tokens=112, limited=False):
    if protocol == "chat-completions":
        if limited or tokens != 112:
            return chat(text, "length" if limited else "stop", native=True, tokens=tokens)
        return stream(text)
    if protocol == "responses":
        usage = dict(
            input_tokens=tokens, output_tokens=30, input_tokens_details=dict(cached_tokens=90)
        )
        status = "incomplete" if limited else "completed"
        response = dict(status=status, output=[response_item(text)], usage=usage)
        if limited:
            response["incomplete_details"] = dict(reason="max_output_tokens")
        return packet(type="response.output_text.delta", delta=text) + packet(
            type="response." + status, response=response
        )
    usage = dict(
        input_tokens=tokens - 92,
        cache_creation_input_tokens=2,
        cache_read_input_tokens=90,
        output_tokens=0,
    )
    return b"".join(
        [
            packet(
                type="message_start",
                message=dict(type="message", role="assistant", content=[], usage=usage),
            ),
            packet(type="content_block_start", index=0, content_block=dict(type="text", text="")),
            packet(type="content_block_delta", index=0, delta=dict(type="text_delta", text=text)),
            packet(type="content_block_stop", index=0),
            packet(
                type="message_delta",
                delta=dict(stop_reason="max_tokens" if limited else "end_turn"),
                usage=dict(output_tokens=30),
            ),
            packet(type="message_stop"),
        ]
    )


def long_stream(width):
    # Same logical reply with 800 versus 80,000 SSE envelopes.
    body = dict(
        id="fixture-long-chat-4dfb-8329-47e3-9c91-491ded57b3af",
        object="chat.completion.chunk",
        created=1780000000,
        model="deepseek-flash",
        choices=[dict(index=0, delta=dict(reasoning_content="x" * width), finish_reason=None)],
        usage=None,
    )
    event = b"data: " + json.dumps(body, separators=(",", ":")).encode() + b"\n\n"
    return event * (80000 // width) + stream("Stream completed.")


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        server = self.server
        index = len(server.requests)
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        server.requests.append(body)
        server.times.append(time.monotonic())
        gate = getattr(server, "reply_gate", None)
        if gate is not None:
            assert gate.wait(10), "queued input was not submitted"
        reply = server.plan[index] if index < len(server.plan) else (400, "unexpected_request")
        try:
            if isinstance(reply, str) and reply != "malformed":
                self.chunked(reply)
                return
            status, code = reply if isinstance(reply, tuple) else (200, None)
            self.send_response_only(status)
            self.send_header("Date", DATE)
            if isinstance(code, dict):
                reply = dict(error=code)
            elif code:
                if status in (429, 503):
                    self.send_header("Retry-After", code)
                reply = dict(error=dict(code=code, message=code))
            sse = isinstance(reply, bytes)
            wire = (
                reply
                if sse
                else b'{"choices":['
                if reply == "malformed"
                else json.dumps(reply).encode()
            )
            self.send_header("Content-Type", "text/event-stream" if sse else "application/json")
            self.send_header("Content-Length", str(len(wire)))
            self.end_headers()
            self.wfile.write(wire)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass  # terminal event, timeout or deliberate process interruption

    def chunked(self, mode):
        if mode.startswith("slow_error:"):
            # Headers have already established the rejection or cooldown.
            # The summary deadline must not forget them while reading the body.
            status = int(mode.split(":")[1])
            if status == 0:
                time.sleep(1.6)
                return
            self.send_response(status)
            if status == 503:
                self.send_header("Retry-After", "120")
            self.send_header("Content-Length", "2")
            self.end_headers()
            time.sleep(1.6)
            self.wfile.write(b"{}")
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()

        def emit(data):
            self.wfile.write(b"%x\r\n" % len(data) + data + b"\r\n")

        if mode.startswith(("wait:", "stall:")) or mode in (
            "busy_summary",
            "queued_summary",
            "wrong_comment",
        ):
            protocol = mode.split(":")[-1]
            reply = protocol_reply(protocol, TAIL) if ":" in mode else stream(SUMMARY)
            if mode.startswith("stall:"):
                # Keep-alives after actual output cannot renew the idle timeout.
                parts = reply.split(b"\n\n", 3 if protocol == "messages" else 1)
                emit(b"\n\n".join(parts[:-1]) + b"\n\n")
                reply = parts[-1]
            for _ in range(6):
                if mode == "busy_summary":
                    delta = dict(reasoning_content=PREFLIGHT_REASONING)
                    emit(packet(choices=[dict(index=0, delta=delta)]))
                elif mode == "wrong_comment":
                    emit(b": ping\n\n")
                else:
                    emit(b": keep-alive\n\n")
                time.sleep(0.26)
            emit(reply)
            self.wfile.write(b"0\r\n\r\n")
            return
        if mode in ("hold_empty", "hold_text"):
            if mode == "hold_text":
                emit(frame(TAIL))
            self.rfile.read(1)  # Keep streaming until the test closes the CLI.
            return
        if mode == "timed":
            emit(b": keep-alive\n\n")
            time.sleep(0.12)
            emit(b'data: {"choices":[{"index":0,"delta":{"reasoning_content":"X"}}]}\n\n')
            time.sleep(0.12)
            emit(frame("Spring. " * 1000))
            time.sleep(0.12)
            emit(frame("", "stop") + b"data: [DONE]\n\n")
            self.wfile.write(b"0\r\n\r\n")
            return
        if mode == "slow_summary":
            time.sleep(0.65)
            emit(stream(SUMMARY))
            self.wfile.write(b"0\r\n\r\n")
            return
        if mode in ("quiet", "heartbeats"):
            for _ in range(7):
                if mode == "heartbeats":
                    emit(b": keep-alive\n\n")
                time.sleep(0.25)
        if mode in ("idle-text", "clean-eof", "abrupt"):
            emit(frame("VISIBLE-042"))
            if mode == "abrupt":
                return
        else:
            emit(stream("VISIBLE-042"))
        if mode in ("late-end", "idle-text"):
            time.sleep(1.75)
        self.wfile.write(b"0\r\n\r\n")


class Workspace:
    def __init__(self, cli, server, root, prefix_test=""):
        self.cli, self.server, self.root = cli, server, root
        self.prefix_test = prefix_test
        self.policy_test = ""
        self.join_test = False
        self.adaptive_test = False
        self.automatic_titles = False
        self.interactive_approvals = False
        self.book = root / "book"
        self.proc = None

    def open(self, *, env=None, cwd=None, stderr=None):
        self.state, self.rows, self.notices, self.i = {}, [], [], 0
        self.side_opened = 0
        self.side, self.side_rows, self.side_id = {}, [], ""
        if env is None:
            env = dict(os.environ, NEVERD_HARNESS_CHAT_PREFIX=self.prefix_test)
            env.pop("NEVERD_HARNESS_LOCAL_EFFORT_ONLY", None)
            env.pop("NEVERD_HARNESS_EFFORT_BUDGET", None)
            env.pop("NEVERD_HARNESS_HIGH_BUDGET", None)
            env.pop("NEVERD_HARNESS_CHAT_COMPUTE_ONLY", None)
            if self.policy_test:
                env.update(
                    NEVERD_HARNESS_CHAT_TEXT_ONLY="1", NEVERD_HARNESS_CHAT_POLICY=self.policy_test
                )
        env.pop("NEVERD_HARNESS_PREVIEW_SCHEDULE", None)
        if self.adaptive_test:
            env["NEVERD_HARNESS_PREVIEW_SCHEDULE"] = "adaptive"
        env.pop("NEVERD_HARNESS_PREVIEW_JOIN", None)
        if self.join_test:
            env["NEVERD_HARNESS_PREVIEW_JOIN"] = "bounded"
        self.proc = subprocess.Popen(
            [
                self.cli,
                "serve",
                "--stdio",
                "--data-dir",
                str(self.root / "home"),
                "--language",
                "zh-CN",
            ],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            env=env,
            cwd=cwd,
            stderr=stderr,
            text=True,
            encoding="utf-8",
        )
        # Like the desktop client, drain stdout even while a test waits for
        # an on-disk receipt. A full pipe blocks the CLI before it can make
        # the next request. Only read() applies frames to workspace state.
        self.frames = SimpleQueue()
        self.reader = threading.Thread(target=self._read_frames, daemon=True)
        self.reader.start()
        self.send(
            command="initialize",
            protocol=1,
            mode="workspace",
            automaticTitles=self.automatic_titles,
            interactiveObjectApprovals=self.interactive_approvals,
        )

    def _read_frames(self):
        try:
            for line in self.proc.stdout:
                self.frames.put(line)
        except (OSError, UnicodeError) as error:
            self.frames.put(error)
        finally:
            self.frames.put(None)

    def create(self, settings, *, title="Text notes"):
        self.open()
        assert self.invoke("createProject", title, str(self.book))
        options = dict(
            protocol="chat-completions",
            model="deepseek-flash",
            url=f"http://127.0.0.1:{self.server.server_port}/chat/completions",
        )
        if not settings.pop("useModelDefaults", False):
            options.update(timeoutSeconds=10, contextTokens=64000, outputTokens=4096)
        options.update(settings)
        assert self.invoke("updateModelSettings", options, "", False, "")

    def close(self, crash=False):
        if not self.proc:
            return
        if crash or self.proc.poll() is not None:
            self.proc.kill()
        self.proc.stdin.close()
        try:
            code = self.proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
            raise
        finally:
            self.reader.join()
            self.proc.stdout.close()
            self.proc = None
        assert crash or code == 0, code

    def reopen(self, crash=False):
        side_id = self.side_id
        self.close(crash)
        self.open()
        if side_id and side_id != self.side_id:
            assert self.invoke("selectSideChat", side_id)

    def read(self):
        line = self.frames.get()
        if isinstance(line, Exception):
            raise line
        assert line, "CLI closed"
        msg = json.loads(line)
        kind = msg["type"]
        if kind == "workspace_state":
            self.state.update(msg["values"])
        elif kind == "workspace_messages":
            self.rows[msg["from"] :] = msg["entries"]
        elif kind == "side_chat_opened":
            self.side_opened += 1
        elif kind == "side_chat":
            self.side_id = msg["id"]
            self.side.update(msg["values"])
            if "tail" in msg:
                tail = msg["tail"]
                self.side_rows[tail["from"] :] = tail["entries"]
        elif kind in ("error", "operation_error", "notice"):
            self.notices.append(msg.get("text"))
        return msg

    def send(self, **data):
        self.proc.stdin.write(json.dumps(data) + "\n")
        self.proc.stdin.flush()
        while True:
            msg = self.read()
            if msg["type"] in ("response", "ready"):
                assert "error" not in msg, msg
                return msg.get("result")

    def invoke(self, name, *args):
        self.i += 1
        target = dict(sideChat=self.side_id) if name.startswith("side.") else {}
        return self.send(command="invoke", id=self.i, method=name, arguments=args, **target)

    def submit(self, text, side=False):
        self.invoke("side.setDraft" if side else "setDraft", text)
        assert self.invoke("sendSideRequest") if side else self.invoke("sendRequest", "")

    def ask(self, text=QUESTION, side=False, status="succeeded"):
        rows, state = (self.side_rows, self.side) if side else (self.rows, self.state)
        count = len(rows)
        self.submit(text, side)
        while len(rows) == count or rows[-1]["status"] == "running" or state["running"]:
            self.read()
        row = rows[-1]
        assert row["status"] == status, (row["status"], row["text"][:200])
        return row

    def export(self, side=False):
        return self.invoke(
            "sessionMarkdown",
            self.state["activeId"],
            self.state["activeProject"]["sessionId"],
            self.side_id if side else "",
        )

    def compact(self, changed):
        path = next(self.book.rglob("context.json"))
        previous = path.read_bytes()
        n = len(self.notices)
        assert self.invoke("compactSession", False)
        while self.state["running"] or len(self.notices) == n:
            self.read()
        assert (previous != path.read_bytes()) == changed, self.notices[-1]

    @property
    def requests(self):
        return self.server.requests

    @property
    def last(self):
        return self.requests[-1]["messages"]

    @property
    def usage(self):
        return self.state["contextUsage"]

    def journal(self, state, *, after_requests=0):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            if len(self.requests) >= after_requests:
                for path in self.book.rglob("retry.json"):
                    entry = json.loads(path.read_bytes())
                    if entry["state"] == state:
                        return entry
            time.sleep(0.04)
        raise AssertionError(f"Missing retry state: {state} ({len(self.requests)} requests)")

    def conversation_versions(self):
        versions = {}
        for path in self.book.rglob("conversation.json"):
            info = path.stat()
            versions[path] = (info.st_mtime_ns, info.st_size)
        return versions

    def wait_saved(self, before, *, text=None, draft=None):
        # Opening the previous conversation can block QSaveFile's replacement
        # on Windows. Observe the change first, then verify that one snapshot.
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            for path, version in self.conversation_versions().items():
                if before.get(path) == version:
                    continue
                before[path] = version
                saved = json.loads(path.read_bytes())
                if draft is not None and saved.get("draft") != draft:
                    continue
                if text is None or text in saved["messages"][-1]["text"]:
                    return path, saved
            time.sleep(0.05)
        raise AssertionError("conversation was not autosaved")

    def context(self, side=False):
        return (self.side if side else self.state)["contextUsage"]

    def manage(self, action, side=False, run=None):
        return self.invoke("manageCompaction", side, run or self.context(side)["run"]["id"], action)

    def wait_summary(self, state, side=False):
        while self.context(side).get("backgroundSummary") == "preparing":
            self.read()
        assert self.context(side).get("backgroundSummary") == state, self.context(side)

    def idle(self, side=False):
        while (self.side if side else self.state)["running"]:
            self.read()

    def events(self):
        return [
            json.loads(line)
            for path in self.book.rglob("events.jsonl")
            for line in path.read_bytes().splitlines()
            if line
        ]


@contextmanager
def case(name, plan, **settings):
    print("RUN", name, flush=True)
    assert name not in passed, name
    server.plan, server.requests, server.times = plan, [], []
    with tempfile.TemporaryDirectory() as root:
        c = Workspace(args.cli, server, Path(root), settings.pop("prefix_test", ""))
        c.automatic_titles = settings.pop("automatic_titles", False)
        c.interactive_approvals = settings.pop("interactive_approvals", False)
        c.policy_test = settings.pop("policy_test", "")
        c.join_test = settings.pop("join_test", False)
        c.adaptive_test = settings.pop("adaptive_test", False)
        if settings.get("protocol") in ("messages", "responses"):
            settings["url"] = f"http://127.0.0.1:{server.server_port}/{settings['protocol']}"
        try:
            c.create(settings)
            yield c
            assert len(c.requests) == len(plan), (name, len(c.requests), len(plan))
        finally:
            c.close()
    passed.add(name)


def capacity(native=True, final=49500):
    return [chat("Noted.", native=native, tokens=n) for n in (18000, 32000, final)]


def pressure(c):
    for text in NOTES:
        c.ask(text)


def counts(row, n=1, incomplete=False):
    usage = row["turnUsage"]
    for k, v in dict(
        input=112 * n, output=30 * n, cached=90 * n, reasoningTokens=13 * n, incomplete=incomplete
    ).items():
        assert usage[k] == v, (k, usage)


def chat_token_fields():
    old, new = "max_tokens", "max_completion_tokens"

    def refusal(sent, wanted):
        return dict(
            type="invalid_request_error", code="unsupported_parameter", param=sent,
            message=f"Unsupported parameter: '{sent}' is not supported with this model. "
                    f"Use '{wanted}' instead.",
        )

    # A gateway may expose models with different wire contracts. Both a
    # saved choice and the model's automatic default can need correction.
    for name, model, pref, sent, wanted, side in (
        ("stored", "notes", old, old, new, False),
        ("generic", "notes", old, old, new, False),
        ("auto", "deepseek-flash", "auto", old, new, False),
        ("legacy", "notes", "auto", new, old, True),
    ):
        problem = refusal(sent, wanted)
        if name == "generic":
            problem.update(code="invalid_request", param=None)
        if name == "auto":
            problem = dict(message=problem["message"])
        if side:
            problem["message"] = "当前模型不接受此参数。"
        plan = [(400, problem), chat("OK"), chat("Next"), chat("Other")]
        with case(
            "field_" + name, plan, model=model,
            completionTokenField=pref, reasoningEffort="xhigh", outputTokens=2048,
        ) as c:
            if side:
                assert c.invoke("createSideChat")
            row = c.ask("mock下试试", side)
            assert row["text"] == "OK"
            first, second = c.requests
            assert first[sent] == second[wanted] == 2048
            assert first["reasoning_effort"] == "xhigh"
            assert wanted not in first and sent not in second
            assert {k: v for k, v in first.items() if k != sent} == {
                k: v for k, v in second.items() if k != wanted
            }
            totals = c.context(side)["sessionTotals"]
            assert totals["requests"] == 2 and totals["unknown"] == totals["failed"] == 1
            assert totals["input"] == 112 and totals["output"] == 30
            assert row["turnUsage"]["phases"]["retry"]["requests"] == 1
            assert c.ask("Next?", side)["text"] == "Next"
            assert wanted in c.requests[-1] and sent not in c.requests[-1]
            assert c.state["modelSettings"]["completionTokenField"] == pref

            options = c.state["sideSessionModel" if side else "sessionModel"]
            pick = "deepseek-other" if name == "auto" else "other-notes"
            assert c.invoke(
                "updateSessionModel",
                dict(projectId=options["projectId"], sessionId=options["sessionId"],
                     side=side, overrides=dict(model=pick)),
            )
            assert c.ask("Another model", side)["text"] == "Other"
            assert c.requests[-1]["model"] == pick and sent in c.requests[-1]

    for model, expected, other in (("notes", old, new), ("deepseek-flash", new, old)):
        declared = {"supported_parameters": ["temperature", expected]}
        with case("field_catalog_" + model, [chat("OK")], model=model, capabilities=declared) as c:
            assert c.ask()["text"] == "OK"
            assert expected in c.requests[0] and other not in c.requests[0]

    error = refusal(old, new)
    for name, key, field in (("probe", "", new), ("unsaved", "fixture", old),
                             ("filter_probe", "", new)):
        plan = [(400, error), chat("OK"), chat("Ready")]
        if name == "filter_probe":
            plan[0] = (400, dict(error, code="invalid_request_error", param=None))
            plan[1] = prompt_filter_preamble() + stream("OK")
        with case("field_" + name, plan, **LEGACY) as c:
            c.invoke("testConnection", c.state["modelSettings"], key, False)
            while c.state["testingConnection"]:
                c.read()
            assert "OK" in c.state["connectionStatus"], c.state["connectionStatus"]
            assert c.ask()["text"] == "Ready"
            probe, retry, answer = c.requests
            assert probe[old] == retry[new] and field in answer
            assert "tools" not in probe and "tools" not in retry
            assert c.context(False)["sessionTotals"]["requests"] == 1

    read = tool_reply(("read", "read_project_file", dict(path="sample.txt")))
    with case("field_after_read", [read, (400, error), chat("Done")]) as c:
        (c.book / "sample.txt").write_text("A line.", encoding="utf-8")
        assert c.ask("Read sample.txt with read_project_file.")["text"] == "Done"
        _, original, retry = c.requests
        assert original[old] == retry[new] and retry["messages"] == original["messages"]
        assert retry["messages"][-1]["tool_call_id"] == "read"
        assert len([e for e in c.events() if e["kind"] == "tool_receipt"]) == 1

    with case("field_summary", capacity() + [(422, error), chat(SUMMARY), chat("OK")]) as c:
        pressure(c)
        assert c.ask()["text"] == "OK"
        first, second, answer = c.requests[-3:]
        assert first[old] == second[new] and first["messages"] == second["messages"]
        assert new in answer and c.usage["compactions"] == 1

    unknown = dict(message=f"Unrecognized request argument supplied: {new}")
    with case("field_legacy_message", [(400, unknown), stream("OK")], model="notes") as c:
        assert c.ask()["text"] == "OK"
        assert new in c.requests[0] and old in c.requests[1]

    # Invalid values, unrelated parameters and other protocols must not
    # change the field. Contradictory rejections must not loop.
    for name, plan, extra in (
        ("conflict", [(400, error), (400, refusal(new, old)), chat("OK")], {}),
        ("value", [(400, dict(error, code="invalid_value"))], {}),
        ("generic_value", [(400, dict(code="invalid_request", param=old,
                                      message="Output limit is too high."))], {}),
        ("generic_mismatch", [(400, dict(error, code="invalid_request",
                                         param="temperature"))], {}),
        ("unrelated", [(400, dict(error, param="temperature"))], {}),
        ("malformed", [(400, dict(error, param=[old]))], {}),
        ("denied", [(403, error)], {}),
        ("messages", [(400, error)], dict(protocol="messages")),
        ("responses", [(400, error)], dict(protocol="responses")),
        ("wrong_field", [(400, refusal(new, old))], {}),
        ("range", [(400, dict(message=f"{old} exceeds the output limit for {new}"))], {}),
        ("in_band", [dict(error=error)], {}),
    ):
        with case("field_" + name, plan, **LEGACY, **extra) as c:
            c.ask(status="failed")
            assert new not in c.requests[0]
            if name == "conflict":
                assert len(c.requests) == 2 and new in c.requests[1]
                # Neither POST succeeded. The next question must still
                # start with the configured preference, not the failed trial.
                assert c.ask("Next?")["text"] == "OK"
                assert old in c.requests[-1] and new not in c.requests[-1]


def initial():
    cut, end = stream(DRAFT, "length"), stream(TAIL)
    answer = DRAFT + TAIL
    for name, opening, suffix in [
        ("clean", [], end),
        ("transport_then_length", [BUSY], end),
        ("history_control", [chat("Yes")], end),
        ("history_with_503", [BUSY, chat("Yes")], end),
        ("overlap", [], stream(HEADING + TAIL)),
        ("full_restart", [], stream(answer)),
    ]:
        with case(name, opening + [cut, suffix], **LEGACY) as c:
            if name.startswith("history"):
                c.ask(RULE)
            assert c.ask()["text"] == answer
            assert c.export().count(answer) == 1
            assert any(DRAFT in m["content"] for m in c.last)
            assert "Continue exactly" in str(c.last)
            if name.startswith("history"):
                assert RULE in str(c.last)
    for done in (True, False):
        with case("terminal_" + str(done), [stream("Last word", done=done)], **LEGACY) as c:
            counts(c.ask(status="succeeded" if done else "failed"), incomplete=not done)
    for name, plan, status, expected in [
        ("continuation_503", [cut, BUSY, end], "succeeded", answer),
        (
            "double_length_next",
            [cut, stream(TAIL, "length"), stream(answer, "length")],
            "interrupted",
            answer,
        ),
        ("continuation_busy_next", [cut, BUSY, BUSY, BUSY], "failed", DRAFT),
        ("missing_done_next", [stream(DRAFT, done=False)], "failed", DRAFT),
    ]:
        follow = name.endswith("next")
        with case(name, plan + ([chat("Final")] if follow else []), **LEGACY) as c:
            assert c.ask(status=status)["text"].startswith(expected)
            assert expected in c.export()
            if follow:
                c.ask("Continue")
                assert c.last[-2]["content"] == "Unfinished reply:\n" + expected
                assert c.last[-3]["content"] == QUESTION
    for busy in (False, True):
        with case(
            "input_reject_" + str(busy), ([BUSY] if busy else []) + [OVERFLOW], **LEGACY
        ) as c:
            c.ask("Too big", status="interrupted")
            assert c.state["draft"] == "Too big" and not c.state["queuePaused"]
    interruptions("legacy", LEGACY)
    with case("default_field", [chat("OK")], model="text-fixture") as c:
        c.ask()
        assert "max_completion_tokens" in c.requests[0]
    tiny("short_manual", LEGACY)
    history("profile_control", False, LEGACY)
    history("profile_after_continue", True, LEGACY)
    for busy in (False, True):
        with case(
            "capacity_" + str(busy),
            capacity(False) + ([BUSY] if busy else []) + [chat(SUMMARY), chat("A short poem.")],
            **LEGACY,
        ) as c:
            pressure(c)
            assert c.ask()["text"] == "A short poem."
            assert c.usage["compactions"] == 1
    for header in ("120", "Sat, 01 Jan 2000 00:02:00 GMT"):
        with case("cancel_" + header, [(429, header)], **LEGACY) as c:
            c.submit("Hi")
            retry = c.journal("scheduled")
            assert retry["dueMs"] > time.time() * 1000 + 110000
            c.invoke("cancelRun")
            assert c.journal("ended")["outcome"] == "cancelled"
            events = [e for e in c.events() if e["kind"] == "model_retry"]
            assert len(events) == 1 and events[0]["delayMs"] == 120000


def interruptions(prefix, settings):
    for reason in ("aborted", "insufficient_system_resource"):
        with case(
            prefix + "_" + reason, [stream("Line unfinished", reason), chat("OK")], **settings
        ) as c:
            c.ask(status="interrupted")
            assert not c.state["queuePaused"]
            c.ask("New question")
            assert c.last[-2]["content"] == "Unfinished reply:\nLine unfinished"


def history(name, joined, settings, repeat=False):
    plan = [chat("Start", native=True, stop="length" if joined else "stop")]
    if joined:
        plan.append(chat(" end", native=True))
    plan.extend([chat("Next", native=True)] * (2 if repeat else 1))
    with case(name, plan, **settings) as c:
        c.ask()
        for _ in range(2 if repeat else 1):
            c.ask("More")
            assert bool(c.requests[-1].get("tools")) != joined
            assert ("fixture-private" in str(c.last)) != joined
        if repeat:
            assert bool(c.usage.get("textOnlyHistory")) == joined


def tiny(name, settings):
    with case(name, [chat("OK")], **settings) as c:
        c.ask("Hi")
        c.invoke("setDraft", "draft unaffected")
        c.compact(False)
        c.compact(False)
        assert c.state["draft"] == "draft unaffected" and not c.state["queuePaused"]


def summary_failures():
    invalid = [chat("bad-checkpoint")] * 2
    ok = chat("A short poem.")
    for name, responses, status in [
        ("summary_busy_exhausted", [BUSY] * 3 + [ok], "succeeded"),
        ("summary_invalid", invalid + [ok], "succeeded"),
        ("summary_bad_then_reject", invalid + [OVERFLOW], "interrupted"),
        ("summary_auth", [(401, "unauthorized")], "failed"),
        ("no_margin", invalid, "interrupted"),
    ]:
        with case(name, capacity(final=59800 if name == "no_margin" else 49500) + responses) as c:
            pressure(c)
            c.ask(status=status)
            assert c.usage["compactions"] == 0
            if status == "succeeded":
                assert not c.state["queuePaused"] and "bad-checkpoint" not in str(c.last)
                assert all(
                    any(note.rstrip() in m.get("content", "") for m in c.last)
                    for note in (NOTES[0], NOTES[-1])
                )
            if status == "interrupted":
                assert c.state["draft"] == QUESTION and not c.state["queuePaused"]
    with case("confirmed_overflow", [chat("OK"), OVERFLOW] + invalid) as c:
        c.ask("Old text. " * 1800)
        c.ask(status="interrupted")
        assert c.state["draft"] == QUESTION
    for continued in (False, True):
        with case(
            "no_done_" + str(continued),
            ([stream(DRAFT, "length")] if continued else []) + [stream(TAIL, done=False)],
        ) as c:
            counts(c.ask(status="failed"), 2 if continued else 1, True)
    history("continued", True, {})
    history("ordinary", False, {})
    with case("override", [chat("OK")], completionTokenField="max_completion_tokens") as c:
        c.ask()
        assert "max_completion_tokens" in c.requests[-1]
    interruptions("native", {})
    with case("content_filter", [stream("Part", "content_filter"), ok]) as c:
        c.ask(status="failed")
        c.ask("Next")
        assert "Unfinished reply:" not in str(c.last)


def reopen_cases():
    a, b = "清晨，  \n", "蓝风筝。\n"
    cut = chat(a, "length", native=True)
    for side in (False, True):
        for name, plan, status, expected in [
            (
                "both_cut",
                [cut, chat(b, "length", native=True), stream(a + b, "length")],
                "interrupted",
                a + b,
            ),
            (
                "503_first_restarted",
                [BUSY, cut, stream(a + b, "length"), stream(a + b, "length")],
                "interrupted",
                a + b,
            ),
            ("busy_suffix", [cut, BUSY, (402, "payment")], "failed", a),
            ("abrupt_end", [stream(a, done=False)], "failed", a),
            ("echo_abrupt_end", [cut, stream(a + b, done=False)], "failed", a + b),
            ("held_prefix_eof", [cut, stream(a[:1], done=False)], "failed", a),
        ]:
            with case(("side_" if side else "main_") + name, plan + [chat("Last.")], **LEGACY) as c:
                if side:
                    assert c.invoke("createSideChat")
                row = c.ask("写一首小诗", side, status)
                assert row["text"].startswith(expected) and row["text"].count(a) == 1
                assert expected in c.export(side)
                c.reopen()
                assert (c.side_rows if side else c.rows)[-1]["text"] == row["text"]
                assert expected in c.export(side) and len(c.requests) == len(plan)
                c.ask("继续", side)
                assert c.last[-2] == dict(
                    role="assistant", content="Unfinished reply:\n" + expected
                )
                assert c.last[-3]["content"] == "写一首小诗" and c.last[-1]["content"] == "继续"
                assert "fixture-private" not in str(c.last) and "Continue exactly" not in str(
                    c.last
                )


def sections():
    for status, header in [(429, "3"), (503, "Sat, 01 Jan 2000 00:00:03 GMT")]:
        with case(f"retry_{status}", [(status, header), chat("OK")]) as c:
            c.ask()
            assert server.times[1] - server.times[0] >= 3
            assert c.requests[0] == c.requests[1]
            stages = [e["retry"] for e in c.events() if "retry" in e]
            assert [e["state"] for e in stages] == ["scheduled", "started", "ended"]
            assert len({e["id"] for e in stages}) == 1 and stages[-1]["outcome"] == "completed"
    with case("summary_delay", [chat("Spring. " * 1000), (503, "3"), chat(SUMMARY)]) as c:
        c.ask()
        c.compact(True)
        assert server.times[2] - server.times[1] >= 3 and c.requests[1] == c.requests[2]
        assert c.journal("ended")["summary"]
    tiny("tiny_twice", {})
    for name, opening, tail, expected, mode in [
        ("stream", DRAFT, HEADING + TAIL, DRAFT + TAIL, "stop"),
        ("nonstream", DRAFT, HEADING + TAIL, DRAFT + TAIL, "json"),
        ("cut_again", DRAFT, HEADING + TAIL, DRAFT + TAIL, "length"),
        ("abrupt_end", DRAFT, HEADING + TAIL, DRAFT + TAIL, "eof"),
        (
            "same_first_letter",
            "### First\n\n" + HEADING,
            HEADING + TAIL,
            "### First\n\n" + HEADING + TAIL,
            "stop",
        ),
        ("section", DRAFT + "春天", HEADING + "春天和风", DRAFT + "春天和风", "stop"),
        ("verse", "chorus\nagain\n", "again\nthe end", "chorus\nagain\nagain\nthe end", "stop"),
        ("code", "~~~\n" + HEADING, HEADING + "~~~", "~~~\n" + HEADING * 2 + "~~~", "stop"),
        (
            "near_match",
            DRAFT,
            HEADING.strip() + "  \n" + TAIL,
            DRAFT + HEADING.strip() + "  \n" + TAIL,
            "stop",
        ),
    ]:
        if mode == "json":
            reply = chat(tail, native=True)
        else:
            reply = b"".join(
                b": keep-alive\n\n" + frame(s) for s in (tail[:1], tail[1:6], tail[6:])
            )
            reply += frame("", "stop" if mode == "eof" else mode)
            if mode != "eof":
                reply += b"data: [DONE]\n\n"
        plan = [chat(opening, "length", native=True), reply]
        if mode == "length":
            plan.append(stream(" Done."))
            expected += " Done."
        with case(name, plan + [chat("OK")]) as c:
            status = "failed" if mode == "eof" else "succeeded"
            row = c.ask(status=status)
            assert (
                row["text"] == expected
                if status == "succeeded"
                else row["text"].startswith(expected)
            )
            assert c.export().count("## Last line") == expected.count("## Last line")
            c.ask("More")
            assert c.last[-2]["content"].endswith(expected)
    opening = HEADING + "Part One\n" + HEADING
    for mode in ("length", "stop", "eof"):
        with case(
            "echo_" + mode,
            [
                stream(opening, "length"),
                stream(HEADING, "stop" if mode == "eof" else mode, mode != "eof"),
                chat("OK"),
            ],
        ) as c:
            c.ask(status="failed" if mode == "eof" else "interrupted")
            assert c.export().count(HEADING) == 2
            c.ask("Next")
            assert c.last[-2]["content"].endswith(opening)


def transport():
    for mode in ("normal", "quiet", "heartbeats", "late-end", "idle-text", "clean-eof", "abrupt"):
        status = {"idle-text": "interrupted", "abrupt": "interrupted", "clean-eof": "failed"}.get(
            mode, "succeeded"
        )
        plan = [mode] + ([chat("SECOND-ATTEMPT")] if mode == "quiet" else []) + [chat("More")]
        with case(mode, plan, timeoutSeconds=1) as c:
            row = c.ask(status=status)
            assert c.state["queuePaused"] == (mode == "clean-eof")
            text = "SECOND-ATTEMPT" if mode == "quiet" else "VISIBLE-042"
            assert row["text"].count(text) == 1 and text in c.export()
            if status == "succeeded" and mode != "quiet":
                counts(row)
            else:
                assert row["turnUsage"]["incomplete"]
            assert len(c.requests) == len(plan) - 1
            c.ask("Next")
            assert c.last[-2]["content"] == (
                text if status == "succeeded" else "Unfinished reply:\n" + text
            )
    for name, reply in [
        ("bad-summary", chat("bad-checkpoint")),
        ("bad-envelope", "malformed"),
        ("empty-choices", {"choices": []}),
        ("unauthorized", (401, "unauthorized")),
        ("filtered", chat("", "content_filter")),
    ]:
        fail = name in ("unauthorized", "filtered")
        with case(
            name, capacity() + [reply] + ([] if fail else [reply, chat("A short poem.")])
        ) as c:
            pressure(c)
            row = c.ask(status="failed" if fail else "succeeded")
            assert c.usage["compactions"] == 0 and c.state["queuePaused"] == fail
            assert all(
                "Write a short handoff" in r["messages"][0]["content"]
                for r in c.requests[3 : 4 if fail else 5]
            )
            if not fail:
                assert row["text"] == "A short poem." and c.last[-1]["content"] == QUESTION
                assert any(NOTES[0].rstrip() in m.get("content", "") for m in c.last)
                assert "bad-checkpoint" not in str(c.last)
    for effort in ("", "high"):
        with case(
            "gateway_" + (effort or "default"),
            [chat("Spring. " * 1000), chat(SUMMARY)],
            reasoningEffort=effort,
        ) as c:
            c.ask()
            c.compact(True)
            assert c.requests[0].get("reasoning_effort", "") == effort
            assert c.requests[1].get("reasoning_effort", "") == ("low" if effort else "")
            assert all("thinking" not in r for r in c.requests)
    history("after-join", True, {}, True)
    history("native-control", False, {}, True)
    for width in (100, 1):
        data = long_stream(width)
        assert (len(data) > 16 * 1024 * 1024) == (width == 1)
        with case(
            f"frames_{80000 // width}",
            [data],
            timeoutSeconds=45,
            contextTokens=1048576,
            outputTokens=256000,
        ) as c:
            assert c.ask()["text"] == "Stream completed."
            assert c.requests[0]["max_tokens"] == 256000 and not c.state["queuePaused"]


def tool_reply(*calls):
    reply = chat(None, "tool_calls")
    reply["choices"][0]["message"]["tool_calls"] = [
        dict(id=key, type="function", function=dict(name=name, arguments=json.dumps(args)))
        for key, name, args in calls
    ]
    return reply


def approval_recovery():
    def tool(name, **args):
        return tool_reply((name, name, args))

    def pending(c, prompt):
        c.submit(prompt)
        while not c.state["analysisObjectApprovals"]:
            assert c.state["running"], (c.rows[-1]["text"], c.notices)
            c.read()
        assert not c.state["activeProject"]["objects"]
        assert len(c.requests) == 1
        (request,) = c.state["analysisObjectApprovals"]
        return request["id"]

    def interrupt(c):
        (c.book / "manifest.txt").write_text("original", encoding="utf-8")
        original = pending(c, "Register the manifest")
        c.reopen(crash=True)
        return original

    def approve(c, original):
        assert c.invoke("resolveAnalysisObjectApproval", original, True)
        c.idle()
        assert c.rows[-1]["status"] == "succeeded"
        assert len(c.state["activeProject"]["objects"]) == 1

    register = tool("add_analysis_object", path="manifest.txt", reason="Review manifest")
    done = tool("submit_result", result=dict(answer="Done", findings=[], unresolved=[]))
    for mode in ("control", "reuse"):
        with case(
            "approval_" + mode, [register, done], prefix_test=mode, interactive_approvals=True
        ) as c:
            original = interrupt(c)
            assert pending(c, "Continue") == original
            approve(c, original)

    for access in ("read-only", "chat-only"):
        with case(
            "approval_" + access, [register, done], interactive_approvals=True
        ) as c:
            original = interrupt(c)
            assert c.invoke("updateToolAccess", access)
            c.submit("Continue with restricted access")
            while c.state["running"]:
                assert not c.state["analysisObjectApprovals"]
                c.read()
            assert c.rows[-1]["status"] == "failed"
            assert not c.state["analysisObjectApprovals"]
            assert not c.state["activeProject"]["objects"] and len(c.requests) == 1
            assert c.invoke("updateToolAccess", "full")
            assert pending(c, "Continue after restoring full access") == original
            approve(c, original)

    search = tool("docs__search", query={"terms": ["manifest"]})
    with case(
        "approval_tool_center",
        [register, search, done],
        model="morph-dsv41flash-1214",
        interactive_approvals=True,
    ) as c:
        original = interrupt(c)
        # A provider granted during the interruption must not start while
        # awaiting the original decision, but must be usable on the next turn.
        marker = c.root / "provider-started"
        fixture = Path(__file__).resolve().with_name("tool_hub.py")
        cmd = [sys.executable, "-I", "-B", str(fixture), "--mcp", "resumed-docs", str(marker)]
        assert "error" not in c.invoke("manageTools", ["add-mcp", "docs", "--", *cmd])
        assert "error" not in c.invoke("manageTools", ["grant", "docs", "agent"])
        assert pending(c, "Continue") == original
        assert not marker.exists()
        approve(c, original)
        assert marker.is_file()
        assert "docs__search" in {t["function"]["name"] for t in c.requests[1]["tools"]}
        (reply,) = [m for m in c.last if m.get("tool_call_id") == "docs__search"]
        assert "resumed-docs" in reply["content"]


def recovery():
    with case("damaged_retry_record", [(429, "120")]) as c:
        c.submit(QUESTION)
        c.journal("scheduled")
        c.close(crash=True)
        next(c.book.rglob("retry.json")).write_bytes(b'{"state":')
        c.open()
        assert c.rows[-1]["status"] == "interrupted"
        assert c.rows[-1]["retryState"] == "unknown"
        assert "retryId" not in c.rows[-1] and not c.state["draft"]
        assert c.rows[-1]["text"] in c.export()
    with case("newer_draft", [(429, "120")]) as c:
        c.submit(QUESTION)
        c.journal("scheduled")
        before = c.conversation_versions()
        c.invoke("setDraft", RULE)
        c.wait_saved(before, draft=RULE)
        c.reopen(crash=True)
        assert c.state["draft"] == RULE
        assert c.rows[-1]["retryState"] == "paused"
    with case("pending_input", [(429, "120")]) as c:
        c.submit(QUESTION)
        c.journal("scheduled")
        c.submit(RULE)
        c.reopen(crash=True)
        assert c.rows[-1]["retryState"] == "paused"
        assert c.state["queuePaused"] and not c.state["draft"]
        assert [m["text"] for m in c.state["pendingInputs"]] == [RULE]
    with case("different_session", [(429, "120")]) as c:
        c.submit(QUESTION)
        entry = c.journal("scheduled")
        c.close(crash=True)
        entry["sessionId"] = "b624f6a0-7b45-4e4c-b2e6-a36ec5cd0de9"
        next(c.book.rglob("retry.json")).write_text(json.dumps(entry), encoding="utf-8")
        c.open()
        assert c.rows[-1]["status"] == "interrupted"
        assert "retryState" not in c.rows[-1] and not c.state["draft"]


def quality():
    # The mock summary intentionally omits the correction. Its survival must
    # come from retained user text, not an accommodating model.
    correction = "北极星 Polaris: quantity corrected from 42 to 37. 请以 37 为准。"
    plan = [chat("OK", native=True)]
    for _ in range(3):
        plan.extend(
            [
                chat("Noted", native=True, tokens=9000, cached=7000),
                chat(SUMMARY),
                chat("Next", native=True, tokens=900, cached=400),
            ]
        )
    with case("three_compactions", plan) as c:
        c.ask(correction)
        for n in range(1, 4):
            c.ask(f"Appendix {n}\n" + "Spring and summer. " * 1600)
            c.compact(True)
            if n == 2:
                c.reopen()
            c.ask("Read my correction")
            assert any(correction in msg.get("content", "") for msg in c.last)
            assert c.usage["compactions"] == n
            assert c.usage["beforeCache"] == {"hit": 7000, "miss": 2000}
            assert c.usage["afterCache"] == {"hit": 400, "miss": 500}
            assert c.usage["estimatedInput"] > 0 and c.usage["input"] == 900
    with case(
        "text_scope",
        [
            chat("The wind", "length", native=True),
            chat(" returns.", native=True),
            chat("OK", native=True),
        ],
    ) as c:
        c.ask()
        c.reopen()
        assert c.usage["textOnlyHistory"]
        assert c.invoke("createSession", c.state["activeId"])
        c.ask("Hello")
        assert not c.usage.get("textOnlyHistory") and "The wind" not in str(c.last)
    for side in (False, True):
        for waiting in (True, False):
            plan = [(429, "120")] if waiting else [BUSY, "hold_empty"]
            with case(f"restart_{side}_{waiting}", plan) as c:
                if side:
                    assert c.invoke("createSideChat")
                c.submit(QUESTION, side)
                # The CLI replaces the scheduled receipt before posting the
                # retry. Don't hold it open during replacement on Windows.
                # Keep the reply pending until the simulated crash.
                entry = c.journal("scheduled" if waiting else "started", after_requests=len(plan))
                assert QUESTION not in str(entry)
                assert len(c.requests) == len(plan)
                c.reopen(crash=True)
                state = c.side if side else c.state
                row = (c.side_rows if side else c.rows)[-1]
                assert not state["running"] and row["status"] == "interrupted"
                assert row["retryState"] == ("paused" if waiting else "unknown")
                assert row["retryId"] == entry["id"] and row["retryDueMs"] == entry["dueMs"]
                assert state["draft"] == (QUESTION if waiting else "")
                assert row["text"] and row["text"] in c.export(side)
                c.reopen()
                assert (c.side_rows if side else c.rows)[-1]["text"] == row["text"]
    with case("restart_preflight", capacity() + [(429, "120")]) as c:
        pressure(c)
        c.submit(QUESTION)
        assert c.journal("scheduled")["summary"]
        c.reopen(crash=True)
        assert c.state["draft"] == QUESTION and c.rows[-1]["retryState"] == "paused"
        assert c.usage["compactions"] == 0
    with case("retry_cancel_restart", [(429, "120")]) as c:
        c.submit(QUESTION)
        c.journal("scheduled")
        c.invoke("cancelRun")
        assert c.journal("ended")["outcome"] == "cancelled"
        while c.state["running"] or c.rows[-1]["status"] == "running":
            c.read()
        c.reopen()
        assert "retryState" not in c.rows[-1] and not c.state["draft"]


def timing():
    with case("queue_reasoning_body", ["timed"]) as c:
        row = c.ask()
        phases = row["turnUsage"]["phases"]
        answer = phases["answer"]
        # A descheduled client can process multiple chunks in one read.
        # CI checks the phase boundaries; measure elapsed time separately.
        assert 0 <= answer["queueMs"] <= phases["firstTextMs"] <= row["turnUsage"]["elapsedMs"]
        assert answer["bodyMs"] >= 0
        if args.check_timing:
            assert 80 <= answer["queueMs"] < phases["firstTextMs"]
            assert phases["firstTextMs"] >= 200 and answer["bodyMs"] >= 80
        assert answer["ms"] >= answer["queueMs"] + answer["bodyMs"]
        assert answer["requests"] == 1 and answer["input"] == 112 and answer["output"] == 30
        assert not answer["incomplete"] and not answer["estimated"]
        assert answer["cached"] == 90 and "summary" not in phases and "retry" not in phases
        c.reopen()
        assert c.rows[-1]["turnUsage"]["phases"] == phases
    reply = chat("A short poem about spring.")
    del reply["usage"]
    with case("usage_estimate", [reply]) as c:
        answer = c.ask()["turnUsage"]["phases"]["answer"]
        assert answer["estimated"] and answer["input"] > 0 and answer["output"] > 0
        assert "cached" not in answer
    with case("usage_missing", [(401, "unauthorized")]) as c:
        usage = c.ask(status="failed")["turnUsage"]["phases"]
        assert "firstTextMs" not in usage and usage["answer"]["incomplete"]
        assert not {"input", "output", "cached"}.intersection(usage["answer"])
    with case("retry_time", [(429, "1"), chat("Hello")]) as c:
        phases = c.ask()["turnUsage"]["phases"]
        assert phases["retryWaitMs"] >= 1900 and phases["firstTextMs"] >= phases["retryWaitMs"]
        assert phases["answer"]["incomplete"] and "input" not in phases["answer"]
        assert phases["retry"]["input"] == 112 and phases["retry"]["output"] == 30
    with case("summary_time", capacity() + [chat(SUMMARY), chat("Done")]) as c:
        pressure(c)
        row = c.ask()
        phases = row["turnUsage"]["phases"]
        assert phases["summary"]["requests"] == 1 and phases["summary"]["input"] == 112
        assert phases["answer"]["input"] + phases["summary"]["input"] == row["turnUsage"]["input"]
        assert row["turnUsage"]["elapsedMs"] >= phases["firstTextMs"] >= phases["summary"]["ms"]


def deferred():
    for side in (False, True):
        with case(f"deferred_{side}", ["timed", chat(SUMMARY)]) as c:
            if side:
                assert c.invoke("createSideChat")
            c.submit(QUESTION, side)
            assert c.manage("defer", side)
            assert c.invoke("compactSession", side)
            assert c.context(side)["compactionIntent"] == "waiting"
            c.idle(side)
            assert c.context(side)["compactionIntent"] == "confirm" and len(c.requests) == 1
            assert not c.manage("defer", side)
            assert not c.manage("confirm", side, "stale")
            c.invoke("side.setDraft" if side else "setDraft", RULE)
            assert c.manage("confirm", side)
            c.idle(side)
            assert c.context(side)["compactions"] == 1
            assert "compactionIntent" not in c.context(side)
            assert (c.side if side else c.state)["draft"] == RULE
            assert len(c.side_rows if side else c.rows) == 2
    for action in ("cancel", "reject", "stop", "switch", "close", "queued"):
        plan = ["timed"] + ([chat("Next")] if action == "queued" else [])
        with case("intent_" + action, plan) as c:
            c.submit(QUESTION)
            assert c.invoke("compactSession", False)
            run = c.context()["run"]["id"]
            if action == "cancel":
                assert c.manage("cancel")
            if action == "stop":
                deadline = time.monotonic() + 3
                while not c.requests:
                    assert time.monotonic() < deadline
                    time.sleep(0.01)
                c.invoke("cancelRun")
            if action == "queued":
                c.submit(RULE)
                while len(c.rows) < 4 or c.rows[-1]["status"] == "running":
                    c.read()
            c.idle()
            if action == "reject":
                assert c.manage("cancel")
            if action == "switch":
                session = c.state["activeProject"]["sessionId"]
                assert c.invoke("createSession", c.state["activeId"])
                assert c.invoke("selectSession", c.state["activeId"], session)
            if action == "close":
                c.reopen()
            assert "compactionIntent" not in c.context()
            assert not c.manage("confirm", run=run)
            assert c.context().get("compactions", 0) == 0


def background():
    long_reply = chat("Spring. " * 1000, native=True)
    for side in (False, True):
        with case(f"prepare_{side}", [long_reply, chat(SUMMARY)]) as c:
            if side:
                assert c.invoke("createSideChat")
            c.ask(QUESTION, side)
            state = c.context(side)
            assert state["canPrepare"] and "backgroundSummary" not in state
            path = next(c.book.rglob("context.json"))
            saved = path.read_bytes()
            assert c.manage("prepare", side)
            assert not c.manage("prepare", side)
            c.wait_summary("ready", side)
            assert not (c.side if side else c.state)["running"]
            assert saved == path.read_bytes() and c.context(side)["compactions"] == 0
            assert c.context(side)["backgroundUsage"]["summary"]["input"] == 112
            assert c.invoke("compactSession", side)
            c.idle(side)
            assert c.context(side)["compactions"] == 1 and path.read_bytes() != saved
            assert c.context(side)["manualUsage"]["prepared"]
            assert c.context(side)["manualUsage"]["background"]["summary"]["output"] == 30
            assert "backgroundSummary" not in c.context(side)
    correction = "Blue Kite 蓝风筝: 37, not 42."
    heavy = chat("Spring. " * 12000, tokens=49500, cached=47000, native=True)
    with case("prepare_capacity", [heavy, chat(SUMMARY), chat("37")]) as c:
        c.ask(correction)
        assert c.manage("prepare")
        c.wait_summary("ready")
        row = c.ask("How many?")
        assert row["turnUsage"]["phases"]["prepared"]
        assert row["turnUsage"]["input"] == 112 and c.usage["compactions"] == 1
        assert correction in str(c.last) and c.last[-1]["content"] == "How many?"
    for reason in ("edit", "model", "switch", "close", "cancel", "foreground", "failed", "version"):
        plan = [long_reply, chat(SUMMARY)]
        if reason in ("cancel", "foreground", "model"):
            plan[1] = "slow_summary"
        if reason == "failed":
            plan[1] = chat("not a summary")
        if reason == "version":
            plan.append(chat(SUMMARY.replace("Keep BLUE-KITE", "Fresh summary")))
        plan.append(chat("Next"))
        with case("discard_" + reason, plan) as c:
            c.ask()
            path = next(c.book.rglob("context.json"))
            before = path.read_bytes()
            assert c.manage("prepare")
            if plan[1] == "slow_summary":
                deadline = time.monotonic() + 3
                while len(c.requests) < 2:
                    assert time.monotonic() < deadline
                    time.sleep(0.02)
            else:
                c.wait_summary("failed" if reason == "failed" else "ready")
            assert before == path.read_bytes()
            if reason == "edit":
                assert c.invoke("editMessage", c.rows[-1]["id"], "Revised", False)
            if reason == "version":
                data = json.loads(before)
                data["groups"][0]["items"][-1]["content"] = "Revised on disk. " * 500
                path.write_text(json.dumps(data), encoding="utf-8")
            if reason == "model":
                profile = dict(c.state["modelSettings"], model="deepseek-other")
                assert c.invoke("updateModelSettings", profile, "", False, "")
            if reason == "switch":
                session = c.state["activeProject"]["sessionId"]
                assert c.invoke("createSession", c.state["activeId"])
                assert c.invoke("selectSession", c.state["activeId"], session)
            if reason == "close":
                c.reopen()
            if reason == "cancel":
                assert c.manage("cancel")
            if reason not in ("foreground", "failed", "version"):
                assert "backgroundSummary" not in c.context()
            if reason == "version":
                c.compact(True)
                assert "Fresh summary" in path.read_text(encoding="utf-8")
                assert "Revised on disk" in str(c.last)
            c.ask("Next request")
            if plan[1] == "slow_summary":
                time.sleep(0.7)
            assert "backgroundSummary" not in c.context()
            assert c.usage["compactions"] == (1 if reason == "version" else 0)
            assert ("Historical context checkpoint" in str(c.last)) == (reason == "version")
            if reason == "edit":
                assert "Revised" in str(c.last)
    with case("prepare_unsupported", [long_reply], **LEGACY) as c:
        c.ask()
        assert not c.context().get("canPrepare") and not c.manage("prepare")


def service_error(code="server_error"):
    return (
        b"data: "
        + json.dumps({"error": {"code": code, "message": "diagnostic-only"}}).encode()
        + b"\n\n"
    )


def public_replies():
    early_done = b"data: [DONE]\n\n"
    with case(
        "short_public_history",
        [
            chat("Prior reply", native=True),
            chat("", "length", native=True),
            chat(TAIL),
            chat("Next"),
        ],
    ) as c:
        c.ask("Remember this")
        c.ask(QUESTION)
        assert "Prior reply" in str(c.last) and "fixture-private" not in str(c.last)
        assert "requested format" in c.last[-1]["content"]
        assert "shorter reply" not in c.last[-1]["content"]
        c.ask("Again")
        assert "no visible answer" not in str(c.last)
    for side in (False, True):
        for name, reply, status in [
            ("ok", chat(TAIL, native=True), "succeeded"),
            ("limit", stream(TAIL, "length"), "succeeded"),
            ("aborted", stream(TAIL, "aborted"), "interrupted"),
            ("eof", frame(TAIL), "failed"),
        ]:
            plan = [chat("", "length", native=True), reply]
            if name == "limit":
                plan.append(stream(" Done."))
            plan.append(chat("Next"))
            with case(f"short_reply_{name}_{side}", plan) as c:
                if side:
                    assert c.invoke("createSideChat")
                row = c.ask(QUESTION, side, status)
                assert TAIL in row["text"] and TAIL in c.export(side)
                assert len(c.requests) == len(plan) - 1 and not c.requests[1].get("tools")
                retry = c.requests[1]["messages"][-1]["content"]
                assert "every required item" in retry and "shorter" not in retry
                if name == "limit":
                    assert row["text"] == TAIL + " Done." and not c.requests[2].get("tools")
                    assert "Continue exactly" in c.last[-1]["content"]
                c.reopen()
                c.ask("Continue", side)
                assert [m["role"] for m in c.last if m["role"] != "system"] == [
                    "user",
                    "assistant",
                    "user",
                ]
                assert c.last[-3]["content"] == QUESTION
                assert c.last[-2]["content"] == (
                    row["text"] if status == "succeeded" else "Unfinished reply:\n" + TAIL
                )
                assert "no visible answer" not in str(c.last)
        mixed = chat(TAIL, "length", native=True)
        mixed["choices"][0]["message"]["tool_calls"] = [dict(id="cut-off-call")]
        plan = [chat("", "length", native=True), mixed, chat("Next")]
        with case(f"short_mixed_{side}", plan) as c:
            if side:
                assert c.invoke("createSideChat")
            row = c.ask(QUESTION, side, "interrupted")
            assert row["text"].count(TAIL) == 1 and "cut-off-call" not in row["text"]
            assert len(c.requests) == 2
            c.reopen()
            c.ask("Next", side)
            assert [m for m in c.last if m["role"] != "system"] == [
                dict(role="user", content="Next")
            ]
        for joined in (False, True):
            for name, end in [("done", early_done), ("error", service_error())]:
                plan = ([stream(DRAFT, "length")] if joined else []) + [
                    frame((HEADING if joined else "") + TAIL) + end,
                    chat("Next"),
                ]
                with case(f"cut_{name}_{joined}_{side}", plan) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask(QUESTION, side, "interrupted")
                    text = (DRAFT if joined else "") + TAIL
                    assert text in row["text"] and text in c.export(side)
                    assert len(c.requests) == len(plan) - 1
                    c.reopen()
                    c.ask("Continue", side)
                    assert c.last[-2] == dict(
                        role="assistant", content="Unfinished reply:\n" + text
                    )
                    assert "diagnostic-only" not in str(c.last)
    for code in ("content_filter", "authentication_error", "unknown"):
        with case("hard_stop_" + code, [frame(TAIL) + service_error(code), chat("Next")]) as c:
            c.ask(status="failed")
            assert len(c.requests) == 1
            c.reopen()
            c.ask("Next")
            assert TAIL not in str(c.last) and "diagnostic-only" not in str(c.last)


def optional_envelopes():
    for side in (False, True):
        for name, reply in [
            ("missing", {}),
            ("early_done", b"data: [DONE]\n\n"),
            ("server_error", service_error()),
        ]:
            with case(f"optional_{name}_{side}", capacity() + [reply, chat(TAIL)]) as c:
                if side:
                    assert c.invoke("createSideChat")
                for note in NOTES:
                    c.ask(note, side)
                assert c.ask(QUESTION, side)["text"] == TAIL
                assert not (c.side if side else c.state)["queuePaused"]
                assert c.context(side)["compactions"] == 0
                assert sum(r["messages"][-1]["content"] == QUESTION for r in c.requests) == 1
                assert "Write a short handoff" in str(c.requests[3])
                assert any(NOTES[0].rstrip() in m.get("content", "") for m in c.last)
                assert "diagnostic-only" not in str(c.last)
        plan = capacity() + [chat(SUMMARY), (401, "unauthorized"), chat("Next")]
        with case(f"denied_after_checkpoint_{side}", plan) as c:
            if side:
                assert c.invoke("createSideChat")
            for note in NOTES:
                c.ask(note, side)
            c.ask(QUESTION, side, "failed")
            assert len(c.requests) == 5 and c.context(side)["compactions"] == 1
            c.reopen()
            c.ask("Next", side)
            assert "Keep BLUE-KITE" in str(c.last)
            assert QUESTION not in str(c.last) and "unauthorized" not in str(c.last)
    for code in ("content_filter", "authentication_error", "unknown"):
        with case("summary_stop_" + code, capacity() + [service_error(code)]) as c:
            pressure(c)
            c.ask(status="failed")
            assert c.state["queuePaused"] and c.usage["compactions"] == 0
            context = next(c.book.rglob("context.json"))
            assert "diagnostic-only" not in context.read_text(encoding="utf-8")
    with case("missing_no_margin", capacity(final=59800) + [{}]) as c:
        pressure(c)
        c.ask(status="interrupted")
        assert c.state["draft"] == QUESTION and not c.state["queuePaused"]


def saved_replies():
    class Replies(list):
        def __getitem__(self, index):
            reply = super().__getitem__(index)
            if reply == "hold_text":
                # Capture the file versions before sending TAIL, even if
                # the client is slow to read the frame.
                self.before = c.conversation_versions()
            return reply

    for side in (False, True):
        for variant in (
            "first",
            "saved",
            "short",
            "continuation",
            "preflight",
            "edited",
            "other_run",
            "different",
            "committed",
            "damaged",
            "cancel",
        ):
            prior = variant not in ("first", "preflight")
            plan = [chat("Old answer.", native=True)] if prior else []
            if variant == "preflight":
                plan = capacity() + [chat(SUMMARY)]
            if variant == "short":
                plan.append(chat("", "length", native=True))
            if variant == "continuation":
                plan.append(stream(DRAFT, "length"))
            plan.append("hold_text")
            if variant != "damaged":
                plan.append(chat("OK"))
            plan = Replies(plan)
            with case(f"saved_{variant}_{side}", plan) as c:
                if side:
                    assert c.invoke("createSideChat")
                if prior:
                    c.ask("First: 提问", side)
                if variant == "preflight":
                    for note in NOTES:
                        c.ask(note, side)
                c.submit(QUESTION, side)
                rows = c.side_rows if side else c.rows
                while not rows or TAIL not in rows[-1]["text"]:
                    c.read()
                before = plan.before
                if variant == "saved":
                    before = c.conversation_versions()
                    c.invoke("side.setDraft" if side else "setDraft", RULE)
                path, saved = c.wait_saved(
                    before, text=TAIL, draft=RULE if variant == "saved" else None
                )
                assert saved["messages"][-1]["status"] == "running"
                if variant == "cancel":
                    c.invoke("side.cancel" if side else "cancelRun")
                    c.idle(side)
                c.close(crash=True)
                context = path.with_name("context.json")
                if variant == "damaged":
                    context.write_text('{"version":', encoding="utf-8")
                if variant == "edited":
                    saved["messages"][-2]["text"] = "Edited elsewhere"
                    path.write_text(json.dumps(saved), encoding="utf-8")
                if variant == "other_run":
                    saved["messages"][-1]["runId"] = saved["messages"][1]["runId"]
                    path.write_text(json.dumps(saved), encoding="utf-8")
                if variant in ("different", "committed"):
                    state = json.loads(context.read_bytes())
                    if variant == "different":
                        state["groups"][0]["answer"] = "Changed elsewhere"
                    else:
                        state["groups"].append(
                            dict(
                                prompt=QUESTION,
                                answer="Already committed",
                                plainChat=True,
                                runId=saved["messages"][-1]["runId"],
                                items=[
                                    dict(role="user", content=QUESTION),
                                    dict(role="assistant", content="Already committed"),
                                ],
                            )
                        )
                    context.write_text(json.dumps(state), encoding="utf-8")
                c.open()
                c.reopen()
                assert len(c.requests) == plan.index("hold_text") + 1
                row = (c.side_rows if side else c.rows)[-1]
                if variant in ("edited", "other_run", "different", "committed", "damaged"):
                    assert row["contextSkipped"] and TAIL in row["text"]
                else:
                    assert not row.get("contextSkipped")
                if variant == "damaged":
                    assert context.read_text(encoding="utf-8") == '{"version":'
                    continue
                if variant == "saved":
                    assert (c.side if side else c.state)["draft"] == RULE
                c.ask("Continue", side)
                if prior:
                    assert "Old answer." in str(c.last)
                if variant in ("first", "saved", "short", "continuation", "preflight"):
                    assert len(c.last) >= 3
                    assert c.last[-3] == dict(role="user", content=QUESTION)
                    assert str(c.last).count(QUESTION) == 1 and "shorter reply" not in str(c.last)
                    text = (DRAFT if variant == "continuation" else "") + TAIL
                    assert c.last[-2] == dict(
                        role="assistant", content="Unfinished reply:\n" + text
                    )
                    assert str(c.last).count(TAIL) == 1 and not c.requests[-1].get("tools")
                else:
                    assert TAIL not in str(c.last)
                if variant == "committed":
                    assert str(c.last).count("Already committed") == 1


PROTOCOLS = ("responses", "messages", "chat-completions")
MORPH_FLASH = "morph-dsv41flash-1214"
DEEPSEEK_MODELS = ("deepseek-flash", "deepseek-v4-flash", "deepseek-v4-pro")
# Normal and length-limited terminal reasons on the provider wire.
CHAT_STOPS = {
    "responses": ("completed", "max_output_tokens"),
    "messages": ("end_turn", "max_tokens"),
    "chat-completions": ("stop", "length"),
}


def length_stop(protocol, text):
    return protocol_reply(protocol, text, limited=True)


def stream_failure(protocol, text="", mode="server"):
    if protocol == "chat-completions":
        return frame(text) + service_error()
    if protocol == "messages":
        prefix = protocol_reply(protocol, text).split(b'data: {"type": "content_block_stop"')[0]
        return prefix + packet(
            type="error", error=dict(type="overloaded_error", message="diagnostic-only")
        )
    prefix = packet(type="response.output_text.delta", delta=text) if text else b""
    error = dict(code="server_error", message="diagnostic-only")
    if mode == "error":
        return prefix + packet(type="error", **error)
    if mode == "conflict":
        error["type"] = "authentication_error"
    output = []
    if mode == "terminal":
        prefix = b""
        output.append(response_item(text))
    if mode == "mixed":
        output.append(dict(type="function_call", arguments="partial-tool-args"))
    return prefix + packet(
        type="response.failed", response=dict(status="failed", error=error, output=output)
    )


def preflight_recovery():
    for side in (False, True):
        for p in PROTOCOLS:
            for kind in ("server", "margin", "payment", "auth"):
                final = 59800 if kind == "margin" else 49500
                plan = [protocol_reply(p, "Noted", tokens=n) for n in (18000, 32000, final)]
                if kind in ("payment", "auth"):
                    plan.append((402 if kind == "payment" else 401, "diagnostic-only"))
                    status = "failed"
                else:
                    plan.append(stream_failure(p))
                    status = "interrupted"
                if kind == "server":
                    plan.append(protocol_reply(p, TAIL))
                    status = "succeeded"
                with case(f"preflight_{p}_{kind}_{side}", plan, protocol=p, model=MORPH_FLASH) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    for prompt in NOTES:
                        c.ask(prompt, side)
                    row = c.ask(QUESTION, side, status)
                    assert not c.requests[3].get("tools")
                    assert c.context(side)["compactions"] == 0
                    if kind == "server":
                        assert (
                            row["text"] == TAIL and not (c.side if side else c.state)["queuePaused"]
                        )
                        assert NOTES[0].rstrip() in str(c.requests[-1])
                        assert "diagnostic-only" not in str(c.requests[-1])
                        assert row["turnUsage"]["phases"]["answer"]["requests"] == 1
                    else:
                        c.reopen()
                        state = c.side if side else c.state
                        assert state["draft"] == QUESTION and state["queuePaused"] == (
                            status == "failed"
                        )


def interrupted_drafts():
    for p, mode in [
        ("responses", k) for k in ("server", "error", "terminal", "mixed", "conflict")
    ] + [("messages", "server")]:
        for side in (False, True):
            for joined in (False, True):
                plan = ([length_stop(p, DRAFT)] if joined else []) + [
                    stream_failure(p, TAIL, mode),
                    protocol_reply(p, "OK"),
                ]
                with case(
                    f"draft_{p}_{mode}_{joined}_{side}", plan, protocol=p, model=MORPH_FLASH
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    keep = mode not in ("mixed", "conflict")
                    row = c.ask(QUESTION, side, "interrupted" if keep else "failed")
                    expected = (DRAFT if joined else "") + TAIL
                    if keep:
                        assert row["text"].startswith(expected) and expected in c.export(side)
                    c.reopen()
                    assert len(c.requests) == len(plan) - 1
                    c.ask("Continue", side)
                    v = json.dumps(
                        c.requests[-1].get("input", c.requests[-1].get("messages")),
                        ensure_ascii=False,
                    )
                    assert "diagnostic-only" not in v and "partial-tool-args" not in v
                    assert (TAIL in v) == keep
                    if keep:
                        assert json.dumps("Unfinished reply:\n" + expected, ensure_ascii=False) in v


def continued_limits():
    for p in PROTOCOLS:
        model = MORPH_FLASH if p == "responses" else "deepseek-v4-pro"
        for side in (False, True):
            for kind in ("progress", "restart", "cap", "echo", "blank"):
                pieces = ["甲，", "乙，", "丙，", "丁。"]
                plan = [length_stop(p, pieces[0]), length_stop(p, pieces[1])]
                if kind == "restart":
                    plan[1] = length_stop(p, pieces[0] + pieces[1])
                if kind in ("echo", "blank"):
                    plan.append(length_stop(p, "".join(pieces[:2]) if kind == "echo" else " "))
                else:
                    plan.append(length_stop(p, pieces[2]))
                    plan.append((length_stop if kind == "cap" else protocol_reply)(p, pieces[3]))
                complete = kind in ("progress", "restart")
                plan.append(protocol_reply(p, "Next"))
                with case(f"multi_{p}_{kind}_{side}", plan, protocol=p, model=model) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask(QUESTION, side, "succeeded" if complete else "interrupted")
                    assert len(c.requests) == len(plan) - 1
                    for i, req in enumerate(c.requests[1:], 1):
                        assert not req.get("tools") and "fixture-private" not in str(req)
                        assert "".join(pieces[:i]) in str(req)
                        assert req.get("max_output_tokens", req.get("max_tokens")) == 4096
                    expected = "".join(pieces[:2] if kind in ("echo", "blank") else pieces)
                    assert row["text"].startswith(expected) and c.export(side).count(expected) == 1
                    c.reopen()
                    assert len(c.requests) == len(plan) - 1
                    c.ask("Next?", side)
                    history = str(c.requests[-1])
                    assert (
                        history.count(expected) == 1
                        and ("Unfinished reply:" in history) != complete
                    )
                    assert "Continue exactly" not in history and "fixture-private" not in history
                    if complete:
                        assert row["text"] == expected
                        assert row["turnUsage"]["phases"]["answer"]["requests"] == 4


def recovery_edges():
    for side in (False, True):
        for p in PROTOCOLS:
            for blank in ("", " "):
                plan = [length_stop(p, ""), length_stop(p, blank)]
                with case(f"length_no_prose_{p}_{side}_{len(blank)}", plan, protocol=p) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask(QUESTION, side, "interrupted")
                    assert not c.requests[1].get("tools")
                    c.reopen()
                    assert (c.side if side else c.state)["draft"] == QUESTION

        # A hard preflight failure must never overwrite work typed while waiting.
        for queued in (False, True):
            with case(f"preflight_newer_{queued}_{side}", capacity() + ["slow_error:402"]) as c:
                if side:
                    assert c.invoke("createSideChat")
                for note in NOTES:
                    c.ask(note, side)
                c.submit(QUESTION, side)
                if queued:
                    c.submit(RULE, side)
                else:
                    c.invoke("side.setDraft" if side else "setDraft", RULE)
                c.idle(side)
                c.reopen()
                state = c.side if side else c.state
                assert state["queuePaused"] and state["draft"] == ("" if queued else RULE)
                if queued:
                    assert [i["text"] for i in state["pendingInputs"]] == [RULE]

        # The answer has its own continuation budget even after an automatic
        # checkpoint. The checkpoint survives every text-only continuation.
        p = "responses"
        plan = [protocol_reply(p, "Noted", tokens=n) for n in (18000, 32000, 49500)]
        plan += [
            protocol_reply(p, SUMMARY.replace("BLUE-KITE", "ORANGE-123")),
            length_stop(p, DRAFT),
            length_stop(p, TAIL),
            protocol_reply(p, "."),
        ]
        with case(f"post_summary_continue_{side}", plan, protocol=p, model=MORPH_FLASH) as c:
            if side:
                assert c.invoke("createSideChat")
            for note in NOTES:
                c.ask(note, side)
            assert c.ask(QUESTION, side)["text"] == DRAFT + TAIL + "."
            assert c.context(side)["compactions"] == 1
            for req in c.requests[-2:]:
                assert "ORANGE-123" in str(req["input"]) and not req.get("tools")


def queue_protocols():
    for p in PROTOCOLS:
        with case(
            f"queue_catalog_{p}",
            ["wait:" + p],
            protocol=p,
            model="catalog-alias",
            capabilities={"owned_by": "DeepSeek"},
            timeoutSeconds=1,
        ) as c:
            assert c.ask()["text"] == TAIL and len(c.requests) == 1
            assert "thinking" not in c.requests[0]
            if p == "chat-completions":
                assert "max_completion_tokens" in c.requests[0]
        with case(f"stall_after_output_{p}", ["stall:" + p], protocol=p, timeoutSeconds=1) as c:
            row = c.ask(status="interrupted")
            assert row["text"].count(TAIL) == 1 and row["turnUsage"]["incomplete"]
        for model in ("deepseek-flash", "deepseek/deepseek-v4-pro", MORPH_FLASH):
            with case(
                f"queue_{p}_{model}", ["wait:" + p], protocol=p, model=model, timeoutSeconds=1
            ) as c:
                row = c.ask()
                assert row["text"] == TAIL and len(c.requests) == 1
                usage = row["turnUsage"]
                phase = usage["phases"]["answer"]
                assert 1200 <= phase["queueMs"] <= usage["phases"]["firstTextMs"]
                assert phase["requests"] == 1 and phase["output"] == 30
                assert phase["input"] == 112 and phase["cached"] == 90 and phase["uncached"] == 22
                assert "thinking" not in c.requests[0] and "retry" not in usage["phases"]
                if model.startswith("morph-") and p == "chat-completions":
                    assert "max_completion_tokens" in c.requests[0]
        for mode, model in [("wait:" + p, "other-model"), ("wrong_comment", "deepseek-flash")]:
            # Only a recognized queue comment can establish that nothing
            # started. An arbitrary ping must not extend or replay a POST.
            unknown = mode == "wrong_comment"
            with case(
                f"ordinary_timeout_{p}_{model}",
                [mode] if unknown else [mode, protocol_reply(p, TAIL)],
                protocol=p,
                model=model,
                timeoutSeconds=1,
            ) as c:
                row = c.ask(status="failed" if unknown else "succeeded")
                if unknown:
                    assert len(c.requests) == 1 and TAIL not in row["text"]
                else:
                    assert (
                        row["text"] == TAIL and row["turnUsage"]["phases"]["retry"]["requests"] == 1
                    )


def empty_replies():
    for side in (False, True):
        for name, empty in [
            ("reasoning", chat("", native=True)),
            ("blank", stream("   \n")),
            ("stream", stream("")),
            ("choices", {"choices": []}),
            ("responses", protocol_reply("responses", "")),
            ("messages", protocol_reply("messages", "")),
        ]:
            p = name if name in PROTOCOLS else "chat-completions"
            with case(
                f"empty_{side}_{name}",
                [empty, protocol_reply(p, TAIL), protocol_reply(p, "Next")],
                protocol=p,
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                row = c.ask(QUESTION, side)
                assert row["text"] == TAIL and len(c.requests) == 2
                assert not c.requests[1].get("tools") and "fixture-private" not in str(
                    c.requests[1]
                )
                assert "no visible answer" in str(c.requests[1])
                phases = row["turnUsage"]["phases"]
                assert phases["answer"]["requests"] == phases["retry"]["requests"] == 1
                if name != "choices":
                    assert row["turnUsage"]["input"] == 224 and row["turnUsage"]["output"] == 60
                c.reopen()
                c.ask("Again", side)
                body = str(c.requests[-1])
                assert (
                    "no visible answer" not in body
                    and body.count(TAIL) == 1
                    and body.count(QUESTION) == 1
                )
        for name, plan in [
            ("twice", [chat("", native=True), stream(" ")]),
            ("short", [chat("", "length", native=True), chat("")]),
            ("transport", [BUSY, chat("")]),
        ]:
            with case(f"empty_budget_{side}_{name}", plan, timeoutSeconds=1) as c:
                if side:
                    assert c.invoke("createSideChat")
                c.ask(QUESTION, side, "interrupted")
                assert len(c.requests) == 2
                c.reopen()
                assert (c.side if side else c.state)["draft"] == QUESTION

    def with_fields(**fields):
        value = chat("")
        value["choices"][0]["message"].update(fields)
        return value

    for name, response in [
        ("filter", chat("", "content_filter")),
        ("refusal", with_fields(refusal="declined")),
        ("structured_refusal", with_fields(refusal={"reason": "declined"})),
        ("invalid_calls", with_fields(tool_calls={})),
        (
            "stream_audio",
            packet(choices=[dict(delta=dict(audio={}), finish_reason="stop")])
            + b"data: [DONE]\n\n",
        ),
        ("shape", {}),
        ("invalid", {"choices": [dict(finish_reason="stop")]}),
        ("denied", (401, "unauthorized")),
        ("error", dict(choices=[], error=dict(message="denied"))),
        ("eof", frame("")),
        ("ambiguous", {"choices": [], "refusal": "denied"}),
    ]:
        with case("empty_stop_" + name, [response]) as c:
            c.ask(status="failed")
            assert len(c.requests) == 1
    for p, response in [
        ("messages", dict(stop_reason="end_turn", content=[dict(type="text")])),
        ("responses", dict(status="completed", output=[dict(type="message", role="assistant")])),
    ]:
        with case("empty_invalid_" + p, [response], protocol=p) as c:
            c.ask(status="failed")
    with case("empty_after_visible", [stream(DRAFT, "length"), chat(""), chat("Next")]) as c:
        c.ask(status="interrupted")
        c.ask("Next")
        assert c.last[-2]["content"] == "Unfinished reply:\n" + DRAFT
    with case(
        "empty_then_length", [chat(""), stream(TAIL, "length"), chat("."), chat("Next")]
    ) as c:
        assert c.ask()["text"] == TAIL + "."
        assert "Continue exactly" in str(c.last) and "no visible answer" not in str(c.last)
        c.ask("Next")
        assert c.last[-2]["content"] == TAIL + "."


def compaction_start_ms(event):
    # Older receipts only recorded when the transcript became available.
    return event["elapsedMs"] - event.get("preflightSetupMs", 0)


def preflight_budget():
    for code in (0, 401, 403, 503):
        with case(
            f"deadline_headers_{code}", capacity() + [f"slow_error:{code}"], timeoutSeconds=1
        ) as c:
            pressure(c)
            c.submit(QUESTION)
            c.idle()
            row = c.rows[-1]
            assert len(c.requests) == 4
            if code == 503:
                assert row["status"] == "interrupted" and c.state["draft"] == QUESTION
                assert any(str(t) in row["text"] for t in range(115, 121))
            elif code == 0 or (code == 401 and row["status"] == "interrupted"):
                # Some Qt transports defer 401 headers until the body completes.
                assert row["status"] == "interrupted" and c.state["draft"] == QUESTION
            else:
                assert row["status"] == "failed" and str(code) in row["text"]
    for side in (False, True):
        for name, extra in [
            ("progress", ["busy_summary"]),
            ("queue", ["queued_summary"]),
            ("backoff", [BUSY]),
            ("correction", [chat("not JSON"), "busy_summary"]),
        ]:
            with case(
                f"deadline_{name}_{side}", capacity() + extra + [chat(TAIL)], timeoutSeconds=1
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                for note in NOTES:
                    c.ask(note, side)
                submitted = time.monotonic()
                row = c.ask(QUESTION, side)
                assert row["text"] == TAIL and c.context(side)["compactions"] == 0
                assert sum(r["messages"][-1]["content"] == QUESTION for r in c.requests) == 1
                assert NOTES[0].rstrip() in str(c.last)
                assert PREFLIGHT_REASONING not in str(c.last)
                # The preflight clock starts before the first POST. Time spent
                # preparing it or waiting for the fixture to read it is still
                # charged. Use the run's own clock, and bound user-visible wait
                # separately from submission to receipt of the answer request.
                events = c.events()
                (start,) = [e for e in events if e["kind"] == "context_compaction_started"]
                (end,) = [e for e in events if e["kind"] == "context_compaction_skipped"]
                assert start["runId"] == end["runId"] == row["runId"]
                assert end["reason"] == "preflight_deadline"
                assert 0 <= start["preflightSetupMs"] <= start["elapsedMs"]
                elapsed = end["elapsedMs"] - compaction_start_ms(start)
                assert elapsed >= 850, elapsed
                if args.check_timing:
                    assert elapsed < 3000, elapsed
                    assert server.times[-1] - submitted < 3
                assert row["turnUsage"]["phases"]["summary"]["requests"] == 1
                if name == "backoff":
                    assert c.journal("ended")["outcome"] == "expired"
        for status in (429, 503):
            with case(
                f"deadline_cooldown_{status}_{side}",
                capacity() + [(status, "120")],
                timeoutSeconds=1,
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                for note in NOTES:
                    c.ask(note, side)
                row = c.ask(QUESTION, side, "interrupted")
                assert (c.side if side else c.state)["draft"] == QUESTION and len(c.requests) == 4
                assert any(str(t) in row["text"] for t in range(115, 121))
                assert c.journal("ended")["outcome"] == "expired"
                assert c.context(side)["compactions"] == 0
        with case(
            f"deadline_margin_{side}", capacity(final=59800) + ["busy_summary"], timeoutSeconds=1
        ) as c:
            if side:
                assert c.invoke("createSideChat")
            for note in NOTES:
                c.ask(note, side)
            c.ask(QUESTION, side, "interrupted")
            assert (c.side if side else c.state)["draft"] == QUESTION
    with case("deadline_cancel", capacity() + ["queued_summary"], timeoutSeconds=1) as c:
        pressure(c)
        c.submit(QUESTION)
        while not c.usage.get("preflighting"):
            assert c.state["running"]
            c.read()
        deadline = time.monotonic() + 2
        while len(c.requests) < 4:
            assert time.monotonic() < deadline
            time.sleep(0.01)
        c.invoke("cancelRun")
        c.idle()
        assert c.rows[-1]["status"] == "cancelled" and len(c.requests) == 4
    with case("deadline_manual", capacity() + ["busy_summary"], timeoutSeconds=1) as c:
        pressure(c)
        c.compact(True)
        assert c.usage["compactions"] == 1


def prefix_experiment():
    for model in ("deepseek-flash", "deepseek-v4-pro"):
        control = None
        for mode in ("control", "reuse"):
            plan = [chat("Noted.", tokens=n, cached=n - 128) for n in (18000, 32000, 49500)]
            plan.extend([chat(SUMMARY), chat(TAIL)])
            with case(f"prefix_{model}_{mode}", plan, model=model, prefix_test=mode) as c:
                c.ask(RULE + "\n" + NOTES[0])
                for note in NOTES[1:]:
                    c.ask(note)
                c.reopen()
                row = c.ask(QUESTION)
                prior, summary, answer = c.requests[2:]
                assert row["text"] == TAIL and c.usage["compactions"] == 1
                assert not prior.get("tools") and not summary.get("tools")
                phases = row["turnUsage"]["phases"]
                sample = phases["prefixExperiment"]
                assert sample["mode"] == mode and sample["eligible"]
                n = sample["messages"]
                assert n > 1
                pair = (answer, sample["route"], sample["head"], sample["cut"], n)
                assert RULE in str(summary) and row["text"].endswith("BLUE-KITE")
                if mode == "reuse":
                    assert prior["messages"][:n] == summary["messages"][:n]
                    assert summary["messages"][-1]["role"] == "user"
                    assert "Write a short handoff" in summary["messages"][-1]["content"]
                    assert control == pair
                else:
                    assert prior["messages"][0] != summary["messages"][0]
                    control = pair
                assert NOTES[-1].rstrip() not in str(summary)
                assert NOTES[-1].rstrip() in str(answer) and "Keep BLUE-KITE" in str(answer)
                assert phases["summary"]["uncached"] == 22 and "firstTextMs" in phases
                print("PREFIX", json.dumps(dict(model=model, phases=phases, constraint=True)))
    for name in ("default", "cold", "missing", "tools", "changed", "edited", "disabled"):
        plan = [
            chat(
                "Noted.", native=name == "tools", tokens=n, cached=90 if name == "cold" else n - 128
            )
            for n in (18000, 32000, 49500)
        ]
        if name == "missing":
            del plan[-1]["usage"]["prompt_cache_hit_tokens"]
        with case(
            "prefix_skip_" + name,
            plan + [chat(SUMMARY), chat(TAIL)],
            prefix_test={"default": "", "disabled": "other"}.get(name, "reuse"),
        ) as c:
            pressure(c)
            if name in ("changed", "edited"):
                path = next(c.book.rglob("context.json"))
                data = json.loads(path.read_bytes())
                if name == "changed":
                    data["groups"][0]["items"][0]["content"] = "Changed text. " * 3200
                else:
                    data["groups"][0]["answer"] = "Changed elsewhere"
                path.write_text(json.dumps(data), encoding="utf-8")
                c.reopen()
            c.ask()
            summary = c.requests[3]
            assert not summary.get("tools") and "fixture-private" not in str(summary)
            assert "Write a short handoff" in summary["messages"][0]["content"]
            assert summary["messages"][0] != c.requests[2]["messages"][0]
    for status in ("retry", "denied", "invalid"):
        plan = [chat("Noted.", tokens=n, cached=n - 128) for n in (18000, 32000, 49500)]
        extra = {
            "retry": [chat("broken"), chat(SUMMARY), chat(TAIL)],
            "denied": [(401, "unauthorized")],
            "invalid": [chat("bad")] * 2 + [chat(TAIL)],
        }[status]
        with case("prefix_" + status, plan + extra, prefix_test="reuse") as c:
            pressure(c)
            row = c.ask(status="failed" if status == "denied" else "succeeded")
            assert row["turnUsage"]["phases"]["prefixExperiment"]["mode"] == "reuse"
            assert c.requests[3]["messages"][0] == c.requests[2]["messages"][0]
            if status != "denied":
                assert "Write a short handoff" in c.requests[4]["messages"][0]["content"]
                assert c.usage["compactions"] == (status == "retry")


def history_branches():
    for source in (False, True):
        for cut in (0, 1, 2, 3):
            with case(
                f"branch_{source}_{cut}",
                [
                    chat("ALPHA-ANSWER", native=True),
                    chat("BETA-ANSWER"),
                    chat("GAMMA-ANSWER"),
                    chat("NEW"),
                ],
            ) as c:
                if source:
                    assert c.invoke("createSideChat")
                for q in ("ALPHA-QUESTION", "BETA-QUESTION", "GAMMA-QUESTION"):
                    c.ask(q, source)
                rows = list(c.side_rows if source else c.rows)
                entry = rows[cut]["id"]
                original = c.side_id
                c.invoke("side.setDraft" if source else "setDraft", "UNSENT")
                snapshot = {p: p.read_bytes() for p in c.book.rglob("context.json")}
                view = c.invoke("previewBranch", entry, source)
                assert (
                    view["kept"] == cut + 1
                    and view["omitted"] == 5 - cut
                    and view["summarized"] == 0
                )
                assert view["through"] == entry and view["revision"]
                assert not c.side_opened
                assert c.invoke("branchFromMessage", entry, source, view["revision"])
                c.export(True)
                assert c.side_opened == 1
                assert all(p.read_bytes() == v for p, v in snapshot.items())
                assert len(c.requests) == 3 and c.side_id != original and not c.side["draft"]
                c.reopen()
                inherited = c.side["inheritedMessages"]
                assert [m["text"] for m in inherited] == [m["text"] for m in rows[: cut + 1]]
                assert all("runId" not in m and "turnUsage" not in m for m in inherited)
                c.ask("New direction", True)
                wire = str(c.requests[-1])
                assert "fixture-private" not in wire and "UNSENT" not in wire
                for i, m in enumerate(rows):
                    assert (m["text"] in wire) == (i <= cut)
                if source:
                    assert c.invoke("selectSideChat", original)
                assert (c.side if source else c.state)["draft"] == "UNSENT"
        for kind in ("stale", "unknown", "precompact", "after"):
            manual = kind in ("precompact", "after")
            plan = [chat("First answer. " * 720, native=True)]
            if manual:
                plan.extend([chat(SUMMARY), chat("After"), chat("NEW")])
            with case(f"branch_{kind}_{source}", plan) as c:
                if source:
                    assert c.invoke("createSideChat")
                row = c.ask("Original", source)
                entry = row["id"]
                if not manual:
                    assert not c.invoke("previewBranch", "", source)
                    view = c.invoke("previewBranch", entry, source)
                    if kind == "stale":
                        assert c.invoke("editMessage", entry, "Edited", source)
                    else:
                        entry = "missing"
                    assert not c.invoke("branchFromMessage", entry, source, view["revision"])
                    continue
                assert c.invoke("compactSession", source)
                c.idle(source)
                assert c.context(source)["beforeTurnId"] == row["runId"]
                c.ask("After question", source)
                c.reopen()
                marker = "" if kind == "precompact" else entry
                view = c.invoke("previewBranch", marker, source)
                assert view["through"] == entry and view["kept"] == 2 and view["omitted"] == 2
                assert c.invoke("branchFromMessage", marker, source, view["revision"])
                c.ask("New direction", True)
                wire = str(c.requests[-1])
                assert "First answer." in wire and "After question" not in wire
                assert "Keep BLUE-KITE" not in wire and "fixture-private" not in wire
    for protocol in ("responses", "messages"):
        with case(
            f"branch_wire_{protocol}",
            [protocol_reply(protocol, "Past"), protocol_reply(protocol, "NEW")],
            protocol=protocol,
        ) as c:
            mid = c.ask("Origin")["id"]
            rev = c.invoke("previewBranch", mid, False)["revision"]
            assert c.invoke("branchFromMessage", mid, False, rev)
            c.ask("Continue", True)
            assert "Origin" in str(c.requests[-1]) and "Past" in str(c.requests[-1])
    with case("branch_automatic", capacity() + [chat(SUMMARY), chat("Later")]) as c:
        pressure(c)
        prior = c.rows[-1]["id"]
        c.ask("Newer")
        view = c.invoke("previewBranch", "", False)
        assert view["through"] == prior and view["kept"] == 6
        assert c.invoke("branchFromMessage", "", False, view["revision"])
        assert len(c.side["inheritedMessages"]) == 6
    with case("branch_failed", [(401, "unauthorized"), chat("Later"), chat("NEW")]) as c:
        failed = c.ask("Old", status="failed")
        assert not c.invoke("previewBranch", failed["id"], False)
        mid = c.ask("Next")["id"]
        view = c.invoke("previewBranch", mid, False)
        assert view["omitted"] == 1 and view["kept"] == 3
        assert c.invoke("branchFromMessage", mid, False, view["revision"])
        c.ask("Continue", True)
        assert "unauthorized" not in str(c.requests[-1])
    for cut in (1, 2):
        with case(
            f"branch_inherited_{cut}",
            [chat("Early. " * 1400), chat("Not inherited"), chat(SUMMARY)],
        ) as c:
            c.ask("First")
            c.ask("Second")
            mid = c.rows[cut]["id"]
            view = c.invoke("previewBranch", mid, False)
            assert c.invoke("branchFromMessage", mid, False, view["revision"])
            assert c.invoke("compactSession", True)
            c.idle(True)
            c.reopen()
            view = c.invoke("previewBranch", "", True)
            assert view["through"] == mid and view["kept"] == cut + 1
            assert c.invoke("branchFromMessage", "", True, view["revision"])
            assert len(c.side["inheritedMessages"]) == cut + 1
            assert "Not inherited" not in str(c.side["inheritedMessages"])


def preview_charges():
    long_reply = chat("Spring. " * 1000, native=True)
    for side in (False, True):
        for kind in (
            "discard",
            "used",
            "unused",
            "failure",
            "missing",
            "cancel",
            "again",
            "switch",
            "crash",
            "changed",
        ):
            summary = chat("not a summary" if kind == "failure" else SUMMARY)
            if kind == "missing":
                del summary["usage"]
            plan = [long_reply, "slow_summary" if kind == "cancel" else summary]
            if kind == "again":
                plan.append(chat(SUMMARY))
            if kind == "unused":
                plan.append(chat("Next"))
            with case(f"charge_{side}_{kind}", plan) as c:
                if side:
                    assert c.invoke("createSideChat")
                c.ask(QUESTION, side)
                assert c.manage("prepare", side)
                if kind == "cancel":
                    deadline = time.monotonic() + 3
                    while len(c.requests) < 2:
                        assert time.monotonic() < deadline
                        time.sleep(0.01)
                    assert c.manage("cancel", side)
                    while not c.context(side).get("previewTotals", {}).get("cancelled"):
                        c.read()
                else:
                    c.wait_summary("failed" if kind == "failure" else "ready", side)
                if kind in ("discard", "again", "missing"):
                    assert c.manage("cancel", side)
                if kind == "again":
                    assert c.manage("prepare", side)
                    c.wait_summary("ready", side)
                if kind in ("used", "again"):
                    assert c.invoke("compactSession", side)
                    c.idle(side)
                    assert c.context(side)["manualUsage"]["prepared"]
                if kind == "unused":
                    row = c.ask("Next", side)
                    assert row["turnUsage"]["output"] == 30
                if kind == "switch":
                    original = c.state["activeProject"]["sessionId"]
                    project = c.state["activeId"]
                    assert c.invoke("createSession", project)
                    assert not c.context().get("previewTotals")
                    assert c.invoke("selectSession", project, original)
                if kind == "changed":
                    saved = dict(c.state["modelSettings"], model="deepseek-v4-pro")
                    assert c.invoke("updateModelSettings", saved, "", False, "")
                c.reopen(crash=kind == "crash")
                totals = c.context(side)["previewTotals"]
                assert totals["count"] == (2 if kind == "again" else 1)
                assert totals["used"] == int(kind in ("used", "again"))
                assert totals["failed"] == int(kind == "failure")
                assert totals["cancelled"] == int(kind == "cancel")
                assert totals["unused"] == int(kind not in ("cancel", "failure", "used"))
                assert totals["unknown"] == int(kind in ("cancel", "missing"))
                if totals["unknown"]:
                    assert "input" not in totals and "output" not in totals
                else:
                    n = totals["count"]
                    assert (totals["input"], totals["output"], totals["cached"]) == (
                        112 * n,
                        30 * n,
                        90 * n,
                    )
                assert (
                    not (c.state if side else c.side).get("contextUsage", {}).get("previewTotals")
                )
                c.reopen()
                assert totals == c.context(side)["previewTotals"]


def preview_routes():
    for protocol in PROTOCOLS:
        for model in (MORPH_FLASH, "catalog-alias"):
            capabilities = {"owned_by": "DeepSeek"} if model == "catalog-alias" else {}
            with case(
                f"preview_{protocol}_{model}",
                [protocol_reply(protocol, text) for text in ("Spring. " * 1000, SUMMARY)],
                protocol=protocol,
                model=model,
                capabilities=capabilities,
            ) as c:
                c.ask()
                assert c.manage("prepare")
                c.wait_summary("ready")
                assert "tools" not in c.requests[-1]
                assert "thinking" not in c.requests[-1]
                assert c.manage("cancel")
                c.reopen()
                totals = c.usage["previewTotals"]
                assert totals["unused"] == 1 and totals["unknown"] == 0
                assert (totals["input"], totals["output"], totals["cached"]) == (112, 30, 90)
    long_reply = chat("Spring. " * 1000)
    for defect in ("json", "pair", "cache"):
        with case("preview_corrupt_" + defect, [long_reply, chat(SUMMARY), chat("Next")]) as c:
            c.ask()
            assert c.manage("prepare")
            c.wait_summary("ready")
            path = next(c.book.rglob("preview-usage.json"))
            saved = json.loads(path.read_bytes())
            receipt = next(iter(saved["entries"].values()))
            if defect == "pair":
                del receipt["input"]
            if defect == "cache":
                receipt["cached"] = receipt["input"] + 1
            broken = b"{" if defect == "json" else json.dumps(saved).encode()
            path.write_bytes(broken)
            c.reopen()
            assert c.usage["previewTotals"] == {"unavailable": True}
            assert c.ask("Another")["text"] == "Next"
            assert not c.manage("prepare") and path.read_bytes() == broken
    with case("preview_crash_pending", [long_reply, "hold_text", chat("Next")]) as c:
        c.ask()
        assert c.manage("prepare")
        deadline = time.monotonic() + 5
        while len(c.requests) < 2:
            assert time.monotonic() < deadline
            time.sleep(0.01)
        c.reopen(crash=True)
        totals = c.usage["previewTotals"]
        assert totals["count"] == totals["pending"] == totals["unknown"] == 1
        assert "output" not in totals and "backgroundSummary" not in c.usage
        assert c.ask("Another")["text"] == "Next"
        assert c.usage["previewTotals"] == totals


def continuation_join():
    # Responses gateways may strip all leading whitespace on a fresh
    # message. Never guess a separator, or trim arbitrary repeated words.
    draft = " ".join(str(n) for n in range(1, 53))
    anchor = "45 46 47 48 49 50 51 52"
    for p in PROTOCOLS:
        for side in (False, True):
            for kind in ("echo", "plain", "partial", "fenced"):
                prefix = "```text\n" + draft if kind == "fenced" else draft
                overlap = "45 46" if kind == "partial" else "" if kind == "plain" else anchor
                plan = [length_stop(p, prefix), protocol_reply(p, overlap + " 53 END")]
                with case(f"join_{p}_{side}_{kind}", plan, protocol=p, model=MORPH_FLASH) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask("Copy the sequence.", side)
                    body = c.requests[-1]
                    instruction = body.get("input", body.get("messages"))[-1]["content"]
                    assert (anchor in str(instruction)) == (kind != "fenced")
                    expected = prefix + ("" if kind == "echo" else overlap) + " 53 END"
                    assert row["text"] == expected
                    c.reopen()
                    assert (c.side_rows if side else c.rows)[-1]["text"] == expected


def context_review():
    for p in PROTOCOLS:
        for side in (False, True):
            for kind in ("summary", "legacy", "edit"):
                compact = kind != "edit"
                plan = [
                    protocol_reply(p, "Spring. " * (1200 if compact else 1)),
                    protocol_reply(p, "Second"),
                ]
                if compact:
                    plan.append(protocol_reply(p, SUMMARY))
                plan.append(protocol_reply(p, "Next"))
                with case(f"review_{p}_{side}_{kind}", plan, protocol=p, model=MORPH_FLASH) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask("Remember MAPLE.", side)
                    c.ask("What next?", side)
                    if compact:
                        assert c.invoke("compactSession", side)
                        c.idle(side)
                    path = next(c.book.rglob("context.json"))
                    if kind == "legacy":
                        saved = json.loads(path.read_bytes())
                        del saved["usage"]["summaryThroughId"]
                        del saved["groups"][0]["runId"]
                        path.write_text(json.dumps(saved), encoding="utf-8")
                    c.reopen()
                    rows = list(c.side_rows if side else c.rows)
                    preview = c.invoke("previewNextContext", side)
                    assert preview["summary"] == compact
                    assert preview["through"] == (2 if kind == "summary" else 0), preview
                    assert preview["turns"] == (1 if compact else 2)
                    assert preview["requests"] == int(compact)
                    if kind == "summary":
                        assert preview["entries"] == [
                            dict(kind="request", number=1, excerpt="Remember MAPLE."),
                            dict(kind="request", number=3, excerpt="What next?"),
                        ]
                    for i, text in (
                        (0, "Correction: ORCHID."),
                        (1, "Earlier answer"),
                        (3, "Latest answer"),
                    ):
                        assert c.invoke("editMessage", rows[i]["id"], text, side)
                    c.reopen()
                    before = path.read_bytes()
                    view = c.invoke("previewNextContext", side)
                    kinds = [e["kind"] for e in view["entries"]]
                    assert kinds == [
                        "record" if kind == "legacy" else "edit",
                        "record" if compact else "edit",
                        "request",
                        "edit",
                    ], view
                    assert not view["stopReason"] and not view["manualRetry"]
                    assert "fixture-private" not in str(view) and "items" not in str(view)
                    assert view["branchId"] == rows[1 if compact else 3]["id"]
                    branch = c.invoke("previewBranch", view["branchId"], side)
                    assert branch["kept"] == (2 if compact else 4) and not c.side_opened
                    assert path.read_bytes() == before and len(c.requests) == len(plan) - 1
                    c.ask("Please confirm.", side)
                    wire = str(c.requests[-1])
                    assert wire.count("Latest answer") == 1
                    assert ("Earlier answer" in wire) != compact
                    assert ("ORCHID" in wire) == (kind != "legacy")
                    assert ("MAPLE" in wire) == (kind == "legacy")
            with case(
                f"review_empty_{p}_{side}",
                [length_stop(p, ""), length_stop(p, ""), protocol_reply(p, "Next")],
                protocol=p,
                model=MORPH_FLASH,
                outputTokens=128,
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                c.ask(QUESTION, side, "interrupted")
                c.reopen()
                view = c.invoke("previewNextContext", side)
                assert view["manualRetry"] and view["stopReason"] == "no_answer", view
                assert len(c.requests) == 2
                c.ask("Next?", side)
                latest = c.invoke("previewNextContext", side)
                assert not latest["manualRetry"] and latest["stopReason"] == "no_answer"


def memory_sources():
    # Retain IDs across repeated text, edits, compaction and public-only forks.
    for p in PROTOCOLS:
        for side in (False, True):
            for mode in ("pair", "request", "edit", "record", "legacy", "fork", "twice", "excerpt"):
                compact = mode != "pair"
                prompt = "Code MAPLE." if mode != "excerpt" else "HEAD " + "rain " * 12500 + " TAIL"
                plan = [protocol_reply(p, "Sky. " * 1600), protocol_reply(p, "OK")]
                if compact:
                    plan.append(protocol_reply(p, SUMMARY))
                if mode == "twice":
                    plan.extend([protocol_reply(p, "Lake. " * 1600), protocol_reply(p, SUMMARY)])
                if mode == "fork":
                    plan.append(protocol_reply(p, "Copy only"))
                with case(f"source_{p}_{side}_{mode}", plan, protocol=p, model=chat_model(p)) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask(prompt, side)
                    c.ask("Code MAPLE.", side)
                    rows = list(c.side_rows if side else c.rows)
                    path = next(c.book.rglob("context.json"))
                    if compact:
                        assert c.invoke("compactSession", side)
                        c.idle(side)
                    if mode == "legacy":
                        data = json.loads(path.read_bytes())
                        data["usage"].pop("summaryThroughId")
                        data["groups"][0].pop("runId")
                        path.write_text(json.dumps(data), encoding="utf-8")
                    if mode in ("edit", "record", "fork"):
                        mid = rows[int(mode == "record")]["id"]
                        assert c.invoke("editMessage", mid, "Revised ORCHID.", side)
                    if mode == "twice":
                        c.ask("Another day.", side)
                        assert c.invoke("compactSession", side)
                        c.idle(side)
                    c.reopen()
                    before = path.read_bytes()
                    used = len(c.requests)
                    view = c.invoke("previewNextContext", side)
                    assert "sources" in view and "fixture-private" not in str(view)
                    items = view["sources"]
                    assert [m["id"] for m in items[:4]] == [m["id"] for m in rows]
                    assert [m["number"] for m in items] == list(range(1, len(items) + 1))
                    assert all(m["branchable"] and len(m["excerpt"]) <= 160 for m in items)
                    assert before == path.read_bytes() and used == len(c.requests)
                    kinds = [m["kind"] for m in items]
                    if mode == "pair":
                        assert kinds == ["full"] * 4
                    elif mode == "legacy":
                        assert view["through"] == 0 and kinds[0] == "unknown"
                    elif mode == "twice":
                        assert view["summary"] and view["through"] >= 2
                        assert len(items) == 6 and view["through"] == 6, kinds
                        assert items[-1]["kind"] == "range" and items[-2]["kind"] == "request", (
                            kinds
                        )
                    elif mode == "record":
                        assert items[1]["edited"] and kinds[1] == "record"
                    elif mode == "excerpt":
                        assert kinds[0] == "excerpt" and "rain" in items[0]["excerpt"]
                    elif mode == "request":
                        assert view["through"] == 2
                        assert kinds == ["request", "range", "full", "full"]
                    else:
                        assert items[0]["edited"] and not view["summary"]
                        assert items[0]["excerpt"] == "Revised ORCHID."
                        assert kinds == ["request", "record", "full", "full"]
                    if mode == "fork":
                        end = items[1]["id"]
                        preview = c.invoke("previewBranch", end, side)
                        assert not c.side_opened
                        assert c.invoke("branchFromMessage", end, side, preview["revision"])
                        c.export(True)
                        assert c.side_opened == 1 and len(c.requests) == used
                        c.reopen()
                        copy = c.invoke("previewNextContext", True)["sources"]
                        assert len(copy) == 2 and all(x["kind"] == "full" for x in copy)
                        assert copy[0]["edited"] and copy[0]["id"] == rows[0]["id"]
                        assert c.ask("Check", True)["text"] == "Copy only"
                        wire = str(c.requests[-1])
                        assert "ORCHID" in wire and "Code MAPLE" not in wire
                        assert path.read_bytes() == before


def preview_join():
    # Gate the actual background HTTP response until the foreground has
    # decided on its cut. This does not fake the clock or a completed preview.
    for p in PROTOCOLS:
        for side in (False, True):
            for mode in (
                "hit",
                "timeout",
                "failure",
                "cancel",
                "control",
                "below",
                "cut",
                "revision",
                "edit",
                "model",
                "manual",
            ):
                due = mode not in ("below", "edit", "model")
                same = mode != "cut"
                enabled = mode != "control"
                wait = mode in ("hit", "timeout", "failure", "cancel", "manual")
                reused = mode in ("hit", "manual")
                gate = threading.Event()
                arrived = threading.Event()

                class Pending(list):
                    def __getitem__(self, i):
                        if i == 2:
                            arrived.set()
                            gate.wait(5)
                        return super().__getitem__(i)

                plan = Pending(
                    [
                        protocol_reply(p, "Spring. " * (13000 if same else 8000), tokens=22000),
                        protocol_reply(
                            p, "Autumn. " * (4700 if same else 5400), tokens=49500 if due else 44000
                        ),
                        protocol_reply(p, "not a summary" if mode == "failure" else SUMMARY),
                    ]
                )
                if due and not reused and mode != "cancel":
                    plan.append(protocol_reply(p, SUMMARY.replace("BLUE-KITE", "FRESH")))
                if mode not in ("cancel", "manual", "edit", "model"):
                    plan.append(protocol_reply(p, "37"))
                with case(
                    f"join_preview_{p}_{side}_{mode}",
                    plan,
                    protocol=p,
                    model=chat_model(p),
                    join_test=enabled,
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask("Blue Kite has 37 chairs.", side)
                    c.ask("Read the autumn story.", side)
                    path = next(c.book.rglob("context.json"))
                    before = path.read_bytes()
                    assert c.manage("prepare", side)
                    assert arrived.wait(4)
                    try:
                        if mode == "edit":
                            rows = c.side_rows if side else c.rows
                            assert c.invoke("editMessage", rows[0]["id"], "Now 38.", side)
                        elif mode == "model":
                            settings = dict(c.state["modelSettings"], model="other-model")
                            assert c.invoke("updateModelSettings", settings, "", False, "")
                        else:
                            if mode == "revision":
                                data = json.loads(before)
                                data["groups"][0]["prompt"] = "Changed source"
                                path.write_text(json.dumps(data), encoding="utf-8")
                            if mode == "manual":
                                assert c.invoke("compactSession", side)
                            else:
                                c.submit("How many chairs?", side)
                            state = c.side if side else c.state
                            while state["running"] and not c.context(side).get("joiningPreview"):
                                c.read()
                            assert bool(c.context(side).get("joiningPreview")) == wait, mode
                            if mode == "cancel":
                                c.invoke("side.cancel" if side else "cancelRun")
                            if mode in ("hit", "manual", "failure"):
                                gate.set()
                            c.idle(side)
                    finally:
                        gate.set()
                    context = c.context(side)
                    assert "backgroundSummary" not in context
                    if mode in ("edit", "model", "cancel"):
                        assert context["compactions"] == 0
                        if mode == "cancel":
                            assert (c.side_rows if side else c.rows)[-1]["status"] == "cancelled"
                        continue
                    if mode == "manual":
                        phases = context["manualUsage"]
                    else:
                        row = (c.side_rows if side else c.rows)[-1]
                        assert row["status"] == "succeeded" and row["text"] == "37"
                        phases = row["turnUsage"]["phases"]
                    assert bool(phases.get("prepared")) == reused, phases
                    assert ("previewJoinMs" in phases) == wait
                    if mode == "timeout":
                        assert phases["previewJoinMs"] >= 250, phases
                    if reused:
                        assert 0 <= phases["previewJoinMs"] < 250, phases
                        assert "summary" not in phases
                        assert phases["background"]["summary"]["requests"] == 1
                    elif due:
                        assert phases["summary"]["requests"] == 1
                    assert context["compactions"] == int(due)
                    c.reopen()
                    totals = c.context(side)["previewTotals"]
                    assert totals["count"] == 1 and totals["used"] == int(reused)


def prepared_tail():
    for p in PROTOCOLS:
        for side in (False, True):
            for reason in ("append", "prefix", "restart", "edit", "model"):
                plan = [protocol_reply(p, "Spring. " * 1200), protocol_reply(p, SUMMARY)]
                if reason != "append":
                    plan.append(
                        protocol_reply(p, SUMMARY.replace("Keep BLUE-KITE", "New checkpoint"))
                    )
                plan.append(protocol_reply(p, "Confirmed."))
                with case(
                    f"prepared_tail_{p}_{side}_{reason}", plan, protocol=p, model=MORPH_FLASH
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask("Question", side)
                    assert c.manage("prepare", side)
                    c.wait_summary("ready", side)
                    path = next(c.book.rglob("context.json"))
                    if reason in ("append", "prefix"):
                        saved = json.loads(path.read_bytes())
                        if reason == "prefix":
                            saved["groups"][0]["prompt"] = "Edited question"
                            saved["groups"][0]["items"][0]["content"] = "Edited question"
                        saved["groups"].append(
                            dict(
                                plainChat=True,
                                prompt="Late turn",
                                answer="Late answer",
                                runId="tail",
                                items=[
                                    dict(role="user", content="Late turn"),
                                    dict(role="assistant", content="Late answer"),
                                ],
                            )
                        )
                        saved.pop("chatInputHash", None)
                        path.write_text(json.dumps(saved), encoding="utf-8")
                    if reason == "restart":
                        c.reopen()
                    if reason == "edit":
                        rows = c.side_rows if side else c.rows
                        assert c.invoke("editMessage", rows[0]["id"], "Updated question", side)
                    if reason == "model":
                        profile = dict(c.state["modelSettings"], model="deepseek-v4-pro")
                        assert c.invoke("updateModelSettings", profile, "", False, "")
                    assert c.invoke("compactSession", side)
                    c.idle(side)
                    usage = c.context(side)
                    assert usage["compactions"] == 1, (reason, c.notices)
                    assert usage["manualUsage"].get("prepared", False) == (reason == "append")
                    c.ask("Latest request", side)
                    wire = str(c.requests[-1])
                    assert ("New checkpoint" in wire) != (reason == "append")
                    assert wire.count("Late answer") == int(reason in ("append", "prefix"))
                    assert wire.count("Latest request") == 1
                    if reason == "prefix":
                        assert "Edited question" in str(c.requests[-2])
                    if reason == "edit":
                        assert "Updated question" in str(c.requests[-2])


def route_policy():
    # Identical transcripts and pressure within each route. Change one knob
    # at a time; the control and aliases never acquire DeepSeek wire fields.
    routes = [
        ("responses", MORPH_FLASH),
        ("chat-completions", "deepseek-flash"),
        ("chat-completions", "deepseek-v4-pro"),
        ("responses", "text-fixture"),
    ]
    correction = "蓝风筝 Blue Kite: 37, not 42."
    tail = "Autumn. " * 6100
    for p, model in routes:
        for pressure in (44000, 49500, 50500):
            for arm in ("control", "earlier", "retention", "prepare"):
                earlier = arm == "earlier" and model != "text-fixture"
                retention = arm == "retention" and model != "text-fixture"
                due = pressure >= 49500 or earlier
                # At 50500 a shorter prefix gives the manual preview a
                # different history cut, so the foreground must replan.
                same_cut = pressure != 50500
                preview = arm == "prepare" and model != "text-fixture"
                plan = [
                    protocol_reply(p, "Spring. " * (11500 if same_cut else 9500), tokens=22000),
                    protocol_reply(p, tail, tokens=pressure),
                ]
                if preview:
                    plan.append(protocol_reply(p, SUMMARY))
                if due and not (preview and same_cut):
                    plan.append(protocol_reply(p, SUMMARY))
                plan.append(protocol_reply(p, "37"))
                with case(
                    f"policy_{p}_{model}_{pressure}_{arm}",
                    plan,
                    protocol=p,
                    model=model,
                    policy_test=arm,
                ) as c:
                    c.ask(correction)
                    c.ask("Read the autumn story.")
                    assert c.usage["trigger"] == (64000 - 4096) * (70 if earlier else 80) // 100, (
                        c.usage
                    )
                    if preview:
                        assert c.manage("prepare")
                        c.wait_summary("ready")
                    elif arm == "prepare":
                        assert not c.manage("prepare")
                    row = c.ask("How many? 请确认。")
                    wire = str(c.requests[-1])
                    assert row["text"] == "37" and wire.count(correction) == 1
                    assert c.usage["compactions"] == int(due)
                    assert ("Autumn." in wire) == (not due or not retention)
                    assert ("Spring." in wire) != due
                    if p == "responses":
                        assert "thinking" not in c.requests[-1]
                    totals = c.usage["sessionTotals"]
                    assert totals["requests"] == len(plan) and totals["unknown"] == 0
                    ready = bool(row["turnUsage"]["phases"].get("prepared"))
                    assert ready == (due and preview and same_cut)
                    if preview:
                        assert c.usage["previewTotals"]["unused"] == int(not ready)
                    print(
                        "POLICY",
                        json.dumps(
                            dict(
                                model=model,
                                protocol=p,
                                arm=arm,
                                pressure=pressure,
                                trigger=c.usage["trigger"],
                                retained=c.usage["retainedTurns"],
                                preserved=c.usage["preservedRequests"],
                                compacted=due,
                                used=ready,
                                unused=preview and not ready,
                                requests=totals["requests"],
                                input=totals["input"],
                                output=totals["output"],
                                cached=totals.get("cached"),
                                answerBytes=len(json.dumps(c.requests[-1]).encode()),
                            )
                        ),
                    )


def sequenced_responses():
    def delta(n, word):
        return packet(type="response.output_text.delta", sequence_number=n, delta=word)

    def stop(n, text, status="completed", **extra):
        final = dict(
            status=extra.get("status_override", status),
            output=[response_item(text)] if text else [],
            usage=dict(input_tokens=112, output_tokens=30),
        )
        if status == "incomplete" or extra.get("cutoff"):
            final["incomplete_details"] = dict(reason="max_output_tokens")
        if extra.get("error"):
            final["error"] = dict(message="BAD")
        return packet(type="response." + status, sequence_number=n, response=final)

    prefix = "Spring "
    first = delta(1, prefix)
    limit = stop(2, prefix, "incomplete")
    normal = stop(2, prefix)
    for side in (False, True):
        for name, wire in (
            ("duplicate_limit", first + first + limit),
            ("duplicate", first + delta(1, "BAD") + normal),
            ("gap", first + stop(3, prefix)),
            ("error_and_success", first + stop(2, prefix, error=True)),
            ("limit_and_success", first + stop(2, prefix, cutoff=True)),
            ("late_number", packet(type="response.output_text.delta", delta=prefix) + normal),
            ("backward", first + delta(0, "BAD") + normal),
            ("lost_number", first + packet(type="response.output_text.delta", delta="BAD")),
            ("string", first + delta("2", "BAD")),
            ("fraction", first + delta(2.5, "BAD")),
            ("status", first + stop(2, prefix, "incomplete", status_override="completed")),
            ("empty_final", first + stop(2, "")),
            ("conflict", first + stop(2, "BAD")),
            ("shifted_limit", first + stop(2, "BAD", "incomplete")),
        ):
            with case(
                f"sequence_{name}_{side}",
                [wire, protocol_reply("responses", "Next")],
                protocol="responses",
                model=MORPH_FLASH,
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                row = c.ask(QUESTION, side, "interrupted")
                assert len(c.requests) == 1 and row["text"].startswith(prefix)
                assert row["text"].count(prefix) == 1 and "BAD" not in row["text"]
                c.reopen()
                c.ask("Please continue.", side)
                history = str(c.requests[-1]["input"])
                preview = c.invoke("previewNextContext", side)
                assert not preview["manualRetry"] and preview["stopReason"] == "stream", preview
                assert "Unfinished reply:" in history and history.count(prefix) == 1
                assert "BAD" not in history
        for name, plan, answer in (
            ("ordered", [delta(0, "Ha") + delta(1, "Ha") + stop(2, "HaHa")], "HaHa"),
            ("terminal_only", [stop(1, "Sun")], "Sun"),
            ("terminal_suffix", [first + stop(2, prefix + "time")], prefix + "time"),
            ("length", [first + limit, stop(0, "time")], prefix + "time"),
            ("draft_only", [first + stop(2, "", "incomplete"), stop(0, "time")], prefix + "time"),
            ("unnumbered", [protocol_reply("responses", "Sun")], "Sun"),
        ):
            with case(f"sequence_{name}_{side}", plan, protocol="responses") as c:
                if side:
                    assert c.invoke("createSideChat")
                assert c.ask(QUESTION, side)["text"] == answer


def short_tail_join():
    # An SSE gateway may strip whitespace at the start of every new reply.
    # Echo only when the request actually supplies a verbatim join anchor.
    for p in PROTOCOLS:
        model = "deepseek-flash" if p == "chat-completions" else MORPH_FLASH
        for side in (False, True):
            for mode, prefix, suffix in (
                ("digits", "1 2 3 4 5", " 6 7 8 9 10"),
                ("word", "The green riv", "er ends here."),
                ("boundary", "spring and bright waters", " return"),
                ("single", "Spring", " is coming"),
                ("fenced", "~~~\nOne two", "Three"),
            ):

                class Gateway(list):
                    def __getitem__(self, i):
                        if i != 1:
                            return super().__getitem__(i)
                        request = server.requests[-1]
                        instruction = request.get("input", request.get("messages"))[-1]["content"]
                        echo = prefix if prefix in str(instruction) else ""
                        return protocol_reply(p, (echo + suffix).lstrip())

                plan = Gateway([length_stop(p, prefix), None, protocol_reply(p, "OK")])
                with case(
                    f"short_join_{p}_{side}_{mode}", plan, protocol=p, model=model, outputTokens=128
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    expected = prefix + suffix
                    row = c.ask("Continue the text exactly.", side)
                    assert row["text"] == expected, (expected, row["text"])
                    assert c.export(side).count(expected) == 1
                    retry = c.requests[1]
                    assert not retry.get("tools")
                    assert retry.get("max_output_tokens", retry.get("max_tokens")) == 128
                    instruction = retry.get("input", retry.get("messages"))[-1]["content"]
                    assert (prefix in str(instruction)) == (mode != "fenced")
                    c.reopen()
                    assert c.ask("Next?", side)["text"] == "OK"
                    wire = json.dumps(c.requests[-1])
                    assert (
                        wire.count(json.dumps(expected)[1:-1]) == 1
                        and "Continue exactly" not in wire
                    )


def response_consistency():
    public = "春天"
    bad = "CONFLICT"
    coords = dict(item_id="m1", output_index=0, content_index=0)
    for numbered in (False, True):

        def event(n, kind, **data):
            if numbered:
                data["sequence_number"] = n
            return packet(type="response." + kind, **data)

        def finish(n, text, cut=False, **item):
            status = "incomplete" if cut else "completed"
            output = [] if text is None else [dict(response_item(text), **item)]
            response = dict(
                status=status, output=output, usage=dict(input_tokens=112, output_tokens=30)
            )
            if cut:
                response["incomplete_details"] = dict(reason="max_output_tokens")
            return event(n, status, response=response)

        first = event(0, "output_text.delta", delta=public, **coords)
        done = event(1, "output_text.done", text=public, **coords)
        sealed = event(2, "content_part.done", part=dict(type="output_text", text=public), **coords)
        for side in (False, True):
            suffix = f"_{numbered}_{side}"
            for fault, tail in (
                ("replace", finish(1, bad)),
                ("cut", finish(1, bad, True)),
                ("missing", finish(1, None)),
                ("user", finish(1, public, role="user")),
                ("unfinished", finish(1, public, status="incomplete")),
                ("other_id", finish(1, public, id="m2")),
                ("done", event(1, "output_text.done", text=bad, **coords) + finish(2, public)),
                ("sealed", done + finish(2, public + bad)),
                (
                    "late_delta",
                    done
                    + event(2, "output_text.delta", delta=bad, **coords)
                    + finish(3, public + bad),
                ),
                (
                    "part",
                    event(1, "content_part.done", part=dict(type="output_text", text=bad), **coords)
                    + finish(2, public),
                ),
                (
                    "item",
                    event(
                        1,
                        "output_item.done",
                        output_index=0,
                        item=dict(response_item(bad), id="m1"),
                    )
                    + finish(2, public),
                ),
                (
                    "index",
                    event(1, "output_text.done", text=public, **dict(coords, content_index=1))
                    + finish(2, public),
                ),
            ):
                with case(
                    "response_conflict_" + fault + suffix,
                    [first + tail, protocol_reply("responses", "OK")],
                    protocol="responses",
                    model=MORPH_FLASH,
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask(QUESTION, side, "interrupted")
                    assert row["text"].startswith(public) and row["text"].count(public) == 1
                    assert len(c.requests) == 1 and INCONSISTENT_STREAM in row["text"]
                    assert bad not in c.export(side)
                    c.reopen()
                    assert c.ask("Continue", side)["text"] == "OK"
                    wire = str(c.requests[-1]["input"])
                    assert (
                        "Unfinished reply:" in wire and bad not in wire and wire.count(public) == 1
                    )
            for name, tail, answer in (
                ("done", done + sealed + finish(3, public, id="m1"), public),
                (
                    "repeat",
                    event(1, "output_text.delta", delta=public, **coords) + finish(2, public * 2),
                    public * 2,
                ),
                ("suffix", finish(1, public + "来了"), public + "来了"),
                ("draft", finish(1, None, True), public + "来了"),
            ):
                plan = [first + tail]
                if name == "draft":
                    plan.append(protocol_reply("responses", "来了"))
                with case(
                    "response_match_" + name + suffix, plan, protocol="responses", model=MORPH_FLASH
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    assert c.ask(QUESTION, side)["text"] == answer
                    assert c.export(side).count(answer) == 1
    for name, fields in (("role", dict(role="user")), ("status", dict(status="incomplete"))):
        reply = dict(status="completed", output=[dict(response_item(bad), **fields)])
        with case("response_json_" + name, [reply], protocol="responses", model=MORPH_FLASH) as c:
            c.ask(status="failed")
            assert bad not in c.export()


def response_framing():
    # The same 100k reasoning bytes and short public answer across the
    # JSON-body threshold. Don't store or display reasoning as an answer.
    for width in (100, 2, 1):
        frame = packet(
            type="response.reasoning_text.delta",
            item_id="reasoning_fixture_abad000011112222",
            output_index=0,
            content_index=0,
            delta="x" * width,
        )
        prefix = (b"event: response.reasoning_text.delta\n" + frame) * (100000 // width)
        assert (len(prefix) > 16 * 1024 * 1024) == (width == 1)
        body = prefix + protocol_reply("responses", TAIL)
        with case(
            f"response_frames_{width}",
            [body],
            protocol="responses",
            model=MORPH_FLASH,
            timeoutSeconds=45,
            contextTokens=1048576,
            outputTokens=256000,
        ) as c:
            assert c.ask()["text"] == TAIL and c.requests[0]["max_output_tokens"] == 256000
            assert "xxxx" not in c.export() and not c.state["queuePaused"]


def edited_checkpoints():
    old, new = "MAPLE-4378", "ORCHID-1567"
    for p in PROTOCOLS:
        for side in (False, True):
            for mode in ("covered", "suffix", "migrate", "again"):
                checkpoint = json.loads(SUMMARY)
                checkpoint.update(objective="Remember " + old, facts=["Name: " + old])
                plan = [
                    protocol_reply(p, t)
                    for t in ("Spring. " * 1600, "Tail answer", json.dumps(checkpoint), "OK")
                ]
                model = "deepseek-flash" if p == "chat-completions" else MORPH_FLASH
                with case(f"edited_source_{p}_{side}_{mode}", plan, protocol=p, model=model) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask("Park name: " + old, side)
                    c.ask("Keep the map.", side)
                    rows = list(c.side_rows if side else c.rows)
                    assert c.invoke("compactSession", side)
                    c.idle(side)
                    prior = c.invoke("previewNextContext", side)
                    assert prior["summary"] and prior["requests"] == 1 and prior["through"] == 2
                    audit = c.events()
                    assert old in str(audit)
                    covered = mode != "suffix"
                    mid = rows[0 if covered else 2]["id"]
                    if mode == "again":
                        assert c.invoke("editMessage", mid, "Park name: OAK-115", side)
                    assert c.invoke("editMessage", mid, "Park name: " + new, side)
                    assert c.events() == audit
                    # The idle runtime still owns the context meter until
                    # reopen. It must agree with the saved preview now.
                    assert (old in c.context(side).get("checkpointPreview", "")) != covered
                    c.reopen()
                    if mode == "migrate":
                        profile = dict(c.state["modelSettings"], model="deepseek-v4-pro")
                        assert c.invoke("updateModelSettings", profile, "", False, "")
                    preview = c.invoke("previewNextContext", side)
                    assert preview["summary"] != covered and preview["through"] == (
                        0 if covered else 2
                    )
                    assert any(
                        e["kind"] == "edit" and new in e["excerpt"] for e in preview["entries"]
                    )
                    assert (old in c.export(side)) != covered
                    assert c.ask("Which park?", side)["text"] == "OK"
                    wire = str(c.requests[-1])
                    assert wire.count(new) == 1 and (old in wire) != covered
                    assert ("Historical context checkpoint" in wire) != covered
                    assert (
                        "OAK-115" not in wire and "Tail answer" in wire and "Spring. " not in wire
                    )
                    if covered:
                        assert "supersedes" in wire and "Keep the map." in wire


def checkpoint_backoff():
    for p in PROTOCOLS:

        def answer(text, tokens=49500):
            return protocol_reply(p, text, tokens=tokens)

        for side in (False, True):
            for mode in (
                "expiry",
                "transient",
                "budget",
                "no_savings",
                "route",
                "modified",
                "growth",
                "headroom",
                "manual",
                "overflow",
                "window",
                "edit",
            ):
                plan = [answer("Noted.", n) for n in (18000, 32000, 49500)]
                invalid = [answer("Invalid checkpoint.", 22000)] * 2
                if mode == "transient":
                    invalid = [stream_failure(p)]
                elif mode == "budget":
                    invalid = [protocol_reply(p, "Partial", tokens=22000, limited=True)] * 2
                elif mode == "no_savings":
                    invalid = [answer(SUMMARY.replace("BLUE-KITE", "x" * 125000), 22000)]
                plan += invalid + [answer("First", 59800 if mode == "headroom" else 49500)]
                skips = {
                    "expiry": 2,
                    "budget": 2,
                    "no_savings": 2,
                    "overflow": 1,
                    "transient": 1,
                }.get(mode, 0)
                if mode == "overflow":
                    plan.append(OVERFLOW)
                else:
                    plan += [answer("Follow-up")] * skips
                if mode != "edit":
                    plan.append(answer(SUMMARY, 22000))
                plan.append(answer("Last", 12000))
                model = "deepseek-flash" if p == "chat-completions" else MORPH_FLASH
                with case(
                    f"checkpoint_pause_{p}_{side}_{mode}", plan, protocol=p, model=model
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    notes = NOTES.copy()
                    # After a route change the old receipt is inapplicable.
                    # Keep the local estimate above the capacity threshold too.
                    if mode == "route":
                        notes[0] += "story. " * 4000
                    for note in notes:
                        c.ask(note, side)
                    assert c.ask("Use the same notes.", side)["text"] == "First"
                    assert c.context(side)["compactions"] == 0
                    c.reopen()
                    if mode == "manual":
                        assert c.invoke("compactSession", side)
                        c.idle(side)
                        assert c.context(side)["compactions"] == 1
                    elif mode == "window":
                        profile = dict(
                            c.state["modelSettings"],
                            contextTokens=63000,
                            useModelDefaults=False,
                            followModelContext=False,
                        )
                        assert c.invoke("updateModelSettings", profile, "", False, "")
                    elif mode == "route":
                        profile = dict(c.state["modelSettings"], model="deepseek-v4-pro")
                        assert c.invoke("updateModelSettings", profile, "", False, "")
                    elif mode == "modified":
                        # A same-size external edit can't reuse the old decision.
                        path = next(c.book.rglob("context.json"))
                        saved = path.read_bytes()
                        assert b"Noted." in saved
                        path.write_bytes(saved.replace(b"Noted.", b"Saved."))
                    elif mode == "edit":
                        mid = (c.side_rows if side else c.rows)[-2]["id"]
                        assert c.invoke("editMessage", mid, "Use the revised notes.", side)
                        state = json.loads(next(c.book.rglob("context.json")).read_bytes())
                        assert "checkpointBackoff" not in state["usage"]
                    elif mode != "overflow":
                        for n in range(skips):
                            row = c.ask(f"Follow up #{n}", side)
                            assert row["text"] == "Follow-up"
                            assert "Invalid checkpoint" not in str(c.requests[-1])
                            assert NOTES[0].rstrip() in str(c.requests[-1])
                            c.reopen()
                    prompt = "Several paragraphs. " * 90 if mode == "growth" else "Last question"
                    assert c.ask(prompt, side)["text"] == "Last"
                    events = c.events()
                    paused = [
                        e
                        for e in events
                        if e["kind"] == "context_compaction_skipped"
                        and e["reason"] == "checkpoint_backoff"
                    ]
                    cause = mode if mode in ("budget", "transient", "no_savings") else "format"
                    assert len(paused) == skips and all(e["cause"] == cause for e in paused)
                    assert sum(e["kind"] == "context_summary_request" for e in events) == len(
                        invalid
                    ) + int(mode != "edit")
                    assert c.context(side)["compactions"] == int(mode != "edit")
                    if mode == "overflow":
                        assert any(e.get("trigger") == "input_overflow" for e in events)
                    if mode == "edit":
                        assert "Use the revised notes." in str(c.requests[-1])
                    assert prompt.rstrip() in str(c.requests[-1])


def small_output_windows():
    prompt = (
        "Print the integers 1 through 100 in order, separated by spaces, then END. Nothing else."
    )
    numbers = " ".join(map(str, range(1, 101))) + " END"
    head = numbers[: numbers.index(" 39 ")]
    tail = numbers[numbers.index(" 95 ") :]
    anchor = "31 32 33 34 35 36 37 38"
    middle = numbers[numbers.index(anchor) : -len(tail)]
    last_anchor = "87 88 89 90 91 92 93 94"

    def cutoff(p, text):
        # A provider can exhaust the entire allowance without a message.
        details = dict(reasoning_tokens=52 if text == head else 0 if text else 128)
        if p == "responses":
            response = dict(
                status="incomplete",
                incomplete_details=dict(reason="max_output_tokens"),
                output=[response_item(text)] if text else [],
                usage=dict(input_tokens=112, output_tokens=128, output_tokens_details=details),
            )
            return packet(type="response.incomplete", response=response)
        if p == "messages":
            return dict(
                stop_reason="max_tokens",
                content=[dict(type="text", text=text)] if text else [],
                usage=dict(input_tokens=112, output_tokens=128),
            )
        result = length_stop(p, text)
        result["usage"].update(completion_tokens=128, completion_tokens_details=details)
        return result

    for p in PROTOCOLS:
        # A loopback alias must not inherit an official service's wire fields.
        model = MORPH_FLASH if p == "responses" else "deepseek-flash"
        for side in (False, True):
            for kind in ("reasoning", "partial", "stalled", "empty"):
                visible = kind in ("partial", "stalled")
                complete = kind in ("reasoning", "partial")
                plan = [cutoff(p, head if visible else "")]
                if kind == "reasoning":
                    plan.append(cutoff(p, head))
                if complete:
                    plan.append(cutoff(p, middle))
                    plan.append(protocol_reply(p, last_anchor + tail))
                else:
                    plan.append(cutoff(p, ""))
                n = len(plan)
                if complete:
                    plan.append(protocol_reply(p, "Next"))
                with case(
                    f"small_window_{p}_{side}_{kind}",
                    plan,
                    protocol=p,
                    model=model,
                    outputTokens=128,
                    reasoningEffort="high",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask(prompt, side, "succeeded" if complete else "interrupted")
                    assert len(c.requests) == n
                    totals = c.context(side)["sessionTotals"]
                    assert totals["requests"] == n and totals["unknown"] == 0
                    assert (
                        row["turnUsage"]["output"]
                        == totals["output"]
                        == ((n - 1) * 128 + (30 if complete else 128))
                    )
                    if complete:
                        assert anchor in str(c.requests[-2]) and last_anchor in str(c.requests[-1])
                        assert row["text"] == numbers and c.export(side).count(numbers) == 1
                    elif visible:
                        assert row["text"].startswith(head)
                    c.reopen()
                    assert len(c.requests) == n
                    if complete:
                        c.ask("Next?", side)
                        history = str(c.requests[-1])
                        assert history.count(numbers) == 1 and "Continue exactly" not in history
                    elif not visible:
                        assert (c.side if side else c.state)["draft"] == prompt
                    for i, req in enumerate(c.requests):
                        assert req.get("max_output_tokens", req.get("max_tokens")) == 128
                        assert "thinking" not in req
                        effort = (
                            req.get("reasoning_effort")
                            or req.get("reasoning", req.get("output_config"))["effort"]
                        )
                        if 0 < i < n:
                            assert effort == "low" and not req.get("tools")
                            assert "fixture-private" not in str(req)
                        else:
                            assert effort == "high"


def correction_routes():
    routes = [(p, MORPH_FLASH) for p in PROTOCOLS]
    routes += [
        ("chat-completions", "deepseek-flash"),
        ("responses", "deepseek-flash"),
        ("chat-completions", "deepseek-v4-pro"),
    ]
    for p, model in routes:
        for side in (False, True):
            for manual in (False, True):
                name = f"correction_{p}_{model}_{side}_{manual}"
                # The checkpoint is valid but omits both earlier names.
                old = "Use the name MAPLE-4378."
                latest = "Correction: use ORCHID-1567 instead."
                paste = "Read this: " + "a story. " * 13800
                plan = [
                    protocol_reply(p, "Noted.", tokens=400),
                    protocol_reply(p, "Updated.", tokens=500),
                    protocol_reply(p, "I read the story.", tokens=49500),
                    protocol_reply(p, SUMMARY),
                    protocol_reply(p, "OK"),
                ]
                with case(name, plan, protocol=p, model=model, prefix_test="control") as c:
                    if side:
                        assert c.invoke("createSideChat")
                    for text in (old, latest, paste):
                        c.ask(text, side)
                    if manual:
                        assert c.invoke("compactSession", side)
                        c.idle(side)
                    c.reopen()
                    c.ask("Which name is current?", side)
                    assert c.context(side)["compactions"] == 1
                    assert latest in str(c.requests[3])
                    answer = c.requests[-1]
                    wire = str(answer.get("input", answer.get("messages")))
                    assert wire.count(latest) == 1 and paste not in wire
                    assert old not in wire or wire.index(old) < wire.index(latest)
                    if p == "chat-completions":
                        assert ("max_completion_tokens" in answer) == (model == MORPH_FLASH)
                    if model == MORPH_FLASH:
                        assert "thinking" not in answer and "reasoning_effort" not in answer


def retained_excerpts():
    # A structurally valid but stale checkpoint must not be the only
    # source of the most recent correction. No keyword search in user data.
    old, new = "Cedar-013", "海棠-291"
    previous = "Select " + old
    update = "最后确认的代号：" + new
    notes = "Monday. " * 7800
    summary = SUMMARY.replace("Keep BLUE-KITE", previous)
    for p in PROTOCOLS:
        for side in (False, True):
            for place, prompt in (
                ("head", update + "\n" + notes * 2),
                ("middle", notes + "\n" + update + "\n" + notes),
                ("tail", notes * 2 + "\n" + update),
            ):
                name = f"excerpt_{p}_{side}_{place}"
                plan = [
                    protocol_reply(p, "OK"),
                    protocol_reply(p, "OK", tokens=49500),
                    protocol_reply(p, summary),
                    length_stop(p, "Got it: "),
                    protocol_reply(p, "done."),
                    protocol_reply(p, "OK"),
                ]
                model = MORPH_FLASH if p == "responses" else "deepseek-v4-pro"
                with case(name, plan, protocol=p, model=model, policy_test="control") as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask(previous, side)
                    c.ask(prompt, side)
                    mid = (c.side_rows if side else c.rows)[-2]["id"]
                    c.ask("Which code?", side)
                    assert c.context(side)["compactions"] == 1
                    if place == "middle":
                        assert c.invoke("editMessage", mid, "New choice: Elm-973", side)
                    c.reopen()
                    if place == "tail":
                        profile = dict(c.state["modelSettings"], model="deepseek-v4-flash")
                        assert c.invoke("updateModelSettings", profile, "", False, "")
                    c.ask("Check again", side)
                    for i, w in enumerate(c.requests[3:]):
                        wire = str(w.get("messages", w.get("input")))
                        assert notes not in wire and "fixture-private" not in wire
                        if place == "middle" and i == 2:
                            assert new not in wire and "Elm-973" in wire
                            assert "partial excerpts" not in wire
                        else:
                            assert wire.count(new) == 1 and wire.rfind(old) < wire.index(new)
                            assert "partial excerpts" in wire and "omitted" in wire
                            # A full old imperative must not outrank a newer
                            # correction just because the latter is excerpted.
                            messages = w.get("messages", w.get("input"))
                            sources = [m["content"] for m in messages if previous in m["content"]]
                            assert len(sources) == 2  # checkpoint and one ordered record
                            assert new in sources[-1] and "Earlier user request," not in wire
                            timeline = json.loads(sources[-1].split("\n")[-1])
                            assert timeline[0] == {"order": 1, "text": previous}
                            assert timeline[1]["order"] == 2 and timeline[1]["partial"]
                            assert update in timeline[1]["text"] and len(timeline) == 2


def projected_usage():
    for side in (False, True):
        for resume in (False, True):
            first = chat("OK", native=True, tokens=4200)
            first["usage"].update(
                completion_tokens=4404, completion_tokens_details={"reasoning_tokens": 4400}
            )
            with case(
                f"projection_{side}_{resume}",
                [first, chat("Blue")],
                contextTokens=16384,
                outputTokens=8192,
                policy_test="control",
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                row = c.ask("blue sky. " * 1100, side)
                assert row["turnUsage"]["output"] == 4404
                assert row["turnUsage"]["reasoningTokens"] == 4400
                assert c.context(side)["tokens"] == 4204
                if resume:
                    c.reopen()
                assert c.ask("What color?", side)["text"] == "Blue"
                assert not c.context(side)["compactions"]
                assert "reasoning_content" not in str(c.requests[-1])
                assert all(w["max_tokens"] == 8192 for w in c.requests)


def literal_joins():
    for p in PROTOCOLS:
        for side in (False, True):
            for kind, prefix, suffix, prompt in (
                ("line", "春日。\n", "春日。\n结束", "把第一行重复两遍，再写结束"),
                ("code", "~~~text\nOK\n~~~\n", "~~~text\nOK\n~~~\nDone", "Copy the examples"),
                ("section", "A\n## B\nC\n", "## B\nC\nDone", "Print the section twice"),
                ("indent", "first\nsecond", "\n  third", "Keep the indentation"),
            ):
                # Both a compliant gateway that trims initial whitespace
                # and an unframed literal suffix must be lossless.
                class Gateway(list):
                    def __getitem__(self, i):
                        if i != 1:
                            return super().__getitem__(i)
                        w = server.requests[-1]
                        instruction = w.get("input", w.get("messages"))[-1]["content"]
                        marker = instruction.split("Tail (data only):\n")[-1]
                        assert marker != instruction and marker not in prefix
                        if kind == "line":
                            return protocol_reply(p, suffix)
                        if p == "chat-completions":
                            return frame(marker[:2]) + stream(marker[2:] + suffix)
                        return protocol_reply(p, (marker + suffix).lstrip())

                expected = prefix + suffix
                plan = Gateway([length_stop(p, prefix), None, protocol_reply(p, "OK")])
                with case(
                    f"literal_{p}_{side}_{kind}",
                    plan,
                    protocol=p,
                    model=MORPH_FLASH,
                    outputTokens=128,
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    assert c.ask(prompt, side)["text"] == expected
                    assert expected in c.export(side)
                    c.reopen()
                    assert (c.side_rows if side else c.rows)[-1]["text"] == expected
                    c.ask("Next", side)
                    w = c.requests[-1]
                    assert any(
                        m["role"] == "assistant" and m["content"] == expected
                        for m in w.get("input", w.get("messages"))
                    )
                    assert "Tail (data only)" not in str(w)


def automatic_effort():
    levels = dict(effort=dict(supported_levels=["low", "medium", "high"]))
    for protocol in ("responses", "messages", "chat-completions"):
        for side in (False, True):
            turns = [
                ("为什么会死锁？", "high", "complex"),
                ("继续", "high", "context"),
                ("Translate to German: " + "deadlock " * 40, "low", "direct"),
                ("What else?", "medium", "chat"),
            ]
            with case(
                f"effort_{protocol}_{side}",
                [protocol_reply(protocol, "OK") for _ in turns],
                protocol=protocol,
                model=chat_model(protocol),
                capabilities=levels,
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                for i, (question, expected, reason) in enumerate(turns):
                    row = c.ask(question, side)
                    assert len(c.requests) == i + 1
                    body = c.requests[-1]
                    assert body["model"] == chat_model(protocol)
                    level = (
                        body.get("reasoning_effort")
                        or body.get("reasoning", body.get("output_config", {})).get("effort")
                    )
                    assert level == expected, (protocol, i, level)
                    receipt = row["turnUsage"]["effort"]
                    assert receipt == dict(level=level, reason=reason), receipt
                    assert c.context(side)["run"]["effort"] == receipt
                    assert [
                        e["effort"] for e in c.events()
                        if e["kind"] == "model_request" and e["runId"] == row["runId"]
                    ] == [receipt]
                    assert not c.state["modelSettings"]["reasoningEffort"]
                    if not i:
                        c.reopen()
                        assert (c.side_rows if side else c.rows)[-1]["turnUsage"]["effort"] == receipt

    # Exercise the real file tool rather than inferring outcomes from text.
    def read(key, name):
        return key, "read_project_file", dict(path=name)

    result = dict(answer="Done", findings=[], unresolved=[])
    plan = [
        tool_reply(read("missing", "absent.txt")),
        tool_reply(read("single", "one.txt")),
        tool_reply(read("first", "one.txt"), read("second", "two.txt")),
        tool_reply(("answer", "submit_result", dict(result=result))),
    ]
    for side in (False, True):
        with case(f"effort_tools_{side}", plan, capabilities=levels) as c:
            if side:
                assert c.invoke("createSideChat")
            (c.book / "one.txt").write_text("Deadlock. Prove. Why? How?", encoding="utf-8")
            (c.book / "two.txt").write_text("Hello.", encoding="utf-8")
            row = c.ask("Read the notes", side)
            decisions = [e["effort"] for e in c.events() if e["kind"] == "model_request"]
            assert [d["reason"] for d in decisions] == ["short", "failure", "tool", "tools"]
            assert [d["level"] for d in decisions] == ["low", "high", "medium", "high"]
            assert [r["reasoning_effort"] for r in c.requests] == [d["level"] for d in decisions]
            assert len({r["model"] for r in c.requests}) == 1
            receipt = dict(decisions[-1], first=decisions[0])
            assert row["turnUsage"]["effort"] == c.context(side)["run"]["effort"] == receipt
            c.reopen()
            assert (c.side_rows if side else c.rows)[-1]["turnUsage"]["effort"] == receipt


def effort_judge():
    levels = dict(effort=dict(supported_levels=["low", "medium", "high", "xhigh"]))
    prompt = "Choose a name"
    for protocol in ("responses", "messages", "chat-completions"):
        for side in (False, True):
            plan = [protocol_reply(protocol, response) for response in ("high", "ANSWER")]
            with case(
                f"judge_{protocol}_{side}",
                plan,
                protocol=protocol,
                model=chat_model(protocol),
                capabilities=levels,
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                row = c.ask(prompt, side)
                assert row["text"] == "ANSWER"
                judge, answer = c.requests
                assert judge["model"] == answer["model"] == chat_model(protocol)
                assert not judge.get("tools")
                assert (
                    judge.get("max_output_tokens")
                    or judge.get("max_tokens")
                    or judge.get("max_completion_tokens")
                ) == 128
                assert c.context(side)["sessionTotals"]["requests"] == 2
                usage = row["turnUsage"]
                assert usage["effort"] == dict(level="high", reason="judge")
                assert usage["phases"]["judge"]["requests"] == 1
                assert usage["phases"]["answer"]["requests"] == 1
                assert usage["input"] == sum(
                    usage["phases"][part]["input"] for part in ("judge", "answer")
                )
                c.reopen()
                saved = (c.side_rows if side else c.rows)[-1]
                assert saved["text"] == "ANSWER" and saved["turnUsage"] == usage

    for name, reply in (
        ("extra", chat("xhigh")),
        ("explanation", chat("low because this is easy")),
        ("cutoff", chat("low", "length")),
        ("tool", tool_reply(("ignored", "read_project_file", dict(path="never.txt")))),
        ("busy", BUSY),
    ):
        with case(f"judge_{name}", [reply, chat("OK")], capabilities=levels) as c:
            row = c.ask(prompt)
            assert row["text"] == "OK"
            assert c.requests[-1]["reasoning_effort"] == "medium"
            assert row["turnUsage"]["effort"] == dict(level="medium", reason="fallback")
            assert "never.txt" not in json.dumps(c.requests[-1])

    plan = [chat("PRIVATE-ANSWER"), chat("low"), chat("OK")]
    with case("judge_excerpts", plan, capabilities=levels) as c:
        c.ask("Translate: " + "a" * 300 + "OLD")
        c.ask(prompt + " 🏔" * 1300 + "END")
        data = json.loads(c.requests[1]["messages"][-1]["content"])
        assert set(data) == {"task", "previousTask"}
        assert data["task"].startswith(prompt) and data["task"].endswith("END")
        assert data["previousTask"].endswith("OLD")
        assert len(data["task"].encode("utf-16-le")) <= 4096
        assert len(data["previousTask"].encode("utf-16-le")) <= 512
        assert "PRIVATE-ANSWER" not in json.dumps(c.requests[1])
        assert "PRIVATE-ANSWER" in json.dumps(c.requests[2])
        assert c.requests[2]["reasoning_effort"] == "low"

    with case("judge_answer_retry", [chat("high"), BUSY, chat("OK")], capabilities=levels) as c:
        row = c.ask(prompt)
        assert row["turnUsage"]["phases"]["judge"]["requests"] == 1
        assert [r["reasoning_effort"] for r in c.requests] == ["low", "high", "high"]
    for status in (401, 429):
        # A provider rejection or a wait outside the preflight budget stops.
        with case(f"judge_stop_{status}", [(status, "120")], capabilities=levels) as c:
            state = "failed" if status == 401 else "interrupted"
            phases = c.ask(prompt, status=state)["turnUsage"]["phases"]
            assert "answer" not in phases and phases["judge"]["requests"] == 1
            if status == 429:
                assert c.state["draft"] == prompt
    for name, settings in (
        ("fixed", dict(capabilities=levels, reasoningEffort="xhigh")),
        ("single", dict(capabilities=dict(effort=dict(supported_levels=["medium"])))),
        ("unknown", {}),
    ):
        with case(f"judge_skip_{name}", [chat("OK")], **settings) as c:
            row = c.ask(prompt)
            assert "judge" not in row["turnUsage"]["phases"]
    with case("judge_local_only", [chat("OK")], capabilities=levels) as c:
        c.close()
        c.open(env=dict(os.environ, NEVERD_HARNESS_LOCAL_EFFORT_ONLY="1"))
        row = c.ask(prompt)
        assert row["turnUsage"]["effort"] == dict(level="medium", reason="chat")

    for name, task, reason in (
        ("file", "Read notes.txt with read_project_file. Follow its pointer.", "read"),
        ("chinese", "请先用 read_project_file 读取报告，再按指示处理。", "read"),
        ("complex", "Read notes.txt with read_project_file and diagnose the failure.", "complex"),
        ("mention", "What is read_project_file used for?", "judge"),
        ("quote", "Translate: Read notes.txt with read_project_file", "direct"),
    ):
        plan = ([chat("high")] if reason == "judge" else []) + [chat("OK")]
        with case(f"judge_read_{name}", plan, capabilities=levels) as c:
            row = c.ask(task)
            assert row["turnUsage"]["effort"]["reason"] == reason
            assert not any(e["kind"] == "tool_request" for e in c.events())
    with case("judge_no_file_tool", [chat("high"), chat("OK")], capabilities=levels) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        row = c.ask("Read notes.txt with read_project_file. Follow its pointer.")
        assert row["turnUsage"]["effort"]["reason"] == "judge"
    choices = dict(effort=dict(supported_levels=["low", "high"]))
    with case("judge_read_no_middle", [chat("high"), chat("OK")], capabilities=choices) as c:
        row = c.ask("Use read_project_file on facts.txt to find the best option.")
        assert row["turnUsage"]["effort"] == dict(level="high", reason="judge")


def effort_routing():
    levels = dict(effort=dict(supported_levels=["low", "medium", "high", "xhigh", "max"]))
    for name, prompt, reason, level in (
        ("request", "请先仔细思考，再给出候选方案。", "deep", "max"),
        ("english", "Think carefully about the answer.", "deep", "max"),
        ("explicit", "ultrathink: compare both variants", "deep", "max"),
        ("translate", "翻译成英文：请仔细思考", "direct", "low"),
        ("noun", "深度学习是什么？", "judge", "medium"),
        ("negative", "不要深度思考，只给出选项。", "judge", "medium"),
        ("name", "ultrathink.md is a file", "judge", "medium"),
        ("quoted", "“仔细思考”是什么意思？", "judge", "medium"),
        ("constraints", "Give at least six samples, each at most ten bytes.", "complex", "high"),
        ("ordering", "甲大于乙，丙小于乙。选谁？", "complex", "high"),
        ("one", "Explain at least one example.", "judge", "medium"),
        ("method", "With read_project_file, inspect the log.", "read", "medium"),
        ("data", 'He said: "With read_project_file open the log."', "judge", "medium"),
    ):
        plan = ([chat("medium")] if reason == "judge" else []) + [chat("OK")]
        with case(f"route_{name}", plan, capabilities=levels) as c:
            decision = c.ask(prompt)["turnUsage"]["effort"]
            assert decision == dict(level=level, reason=reason), decision
            assert c.requests[-1]["reasoning_effort"] == level
    with case("route_manual", [chat("OK")], capabilities=levels, reasoningEffort="low") as c:
        assert c.ask("ultrathink: decide")["turnUsage"]["effort"]["reason"] == "manual"
        assert c.requests[0]["reasoning_effort"] == "low"
    read = tool_reply(("start", "read_project_file", dict(path="sample.txt")))
    with case("route_one_turn", [read, chat("Done"), chat("OK")], capabilities=levels) as c:
        (c.book / "sample.txt").write_text("A line.", encoding="utf-8")
        c.ask("Think carefully. Read sample.txt with read_project_file.")
        c.ask("Translate: example")
        assert [r["reasoning_effort"] for r in c.requests] == ["max", "max", "low"]
    for protocol in PROTOCOLS:
        model = chat_model(protocol)
        plan = [protocol_reply(protocol, r) for r in ("high", "OK", "invalid", "OK")]
        with case(f"route_advisor_{protocol}", plan, protocol=protocol, model=model,
                  capabilities=levels) as c:
            url = c.state["modelSettings"]["url"]
            assert c.invoke("configureAdvisorOptions", url, "reviewer", False, True)
            c.reopen()
            assert c.state["modelSettings"]["effortAdvisor"]
            assert not c.state["modelSettings"]["automaticAdvisor"]
            for reason, level in (("judge", "high"), ("fallback", "medium")):
                row = c.ask("Choose a name.")
                judge, answer = c.requests[-2:]
                assert judge["model"] == "reviewer" and not judge.get("tools")
                assert answer["model"] == model and row["text"] == "OK"
                assert row["turnUsage"]["effort"] == dict(
                    level=level, reason=reason, judgeModel="reviewer"
                )
            active = c.invoke("usageReport", False, {})["active"]
            tariff = {"route": active["route"], "from": "2000-01-01",
                      "hit": 1, "miss": 2, "output": 3}
            posts = c.invoke("usageReport", False, tariff)["posts"]
            assert [(p["phase"], p["model"]) for p in posts] == [
                ("judge", "reviewer"), ("answer", model)
            ] * 2
            assert all(p["route"] != active["route"] and "lowerUSD" not in p for p in posts[::2])
            assert all(p["route"] == active["route"] and "lowerUSD" in p for p in posts[1::2])
            assert c.invoke("configureAdvisor", url, "replacement", True)
            assert not c.state["modelSettings"].get("effortAdvisor")
    with case("route_legacy", [chat("medium"), chat("OK")], capabilities=levels) as c:
        assert c.invoke("configureAdvisor", c.state["modelSettings"]["url"], "reviewer", True)
        c.ask("Choose a name.")
        assert c.requests[0]["model"] == c.requests[1]["model"] != "reviewer"
    with case("route_advisor_busy", [(429, "15"), chat("OK"), chat("Done")],
              capabilities=levels) as c:
        url = c.state["modelSettings"]["url"]
        assert c.invoke("configureAdvisorOptions", url, "reviewer", False, True)
        assert c.invoke("createSideChat")
        c.ask("Choose a name.", status="interrupted")
        # A different model must not inherit the advisor's Retry-After.
        direct = c.ask("Translate: sample", True)
        assert direct["text"] == "OK"
        assert not direct["turnUsage"]["phases"].get("retryWaitMs")
        # Don't ask the busy advisor again or substitute a second paid judge.
        next_turn = c.ask("Pick an option.", True)
        assert next_turn["text"] == "Done"
        assert next_turn["turnUsage"]["effort"]["reason"] == "fallback"
        assert "judge" not in next_turn["turnUsage"]["phases"]
        assert c.requests[0]["model"] == "reviewer" != c.requests[1]["model"]


def history_budget():
    levels = dict(effort=dict(supported_levels=["low", "medium", "high", "max"]))
    prompt = "Pick a time for the meeting."

    def enable(c, policy, *, tools=False, local=False):
        if not tools:
            assert c.invoke("updateToolAccess", "chat-only")
        c.close()
        env = dict(os.environ, NEVERD_HARNESS_EFFORT_BUDGET=policy)
        env["NEVERD_HARNESS_LOCAL_EFFORT_ONLY"] = "1" if local else "0"
        c.open(env=env)

    for protocol in PROTOCOLS:
        model = chat_model(protocol)
        route = protocol.replace("-", "/")
        endpoint = f"http://127.0.0.1:{server.server_port}/{route}"
        for side, level in ((False, "high"), (True, "medium")):
            budget = dict(version=1, model=model, route=endpoint, cap=4096, level=level)
            plan = [protocol_reply(protocol, s) for s in ("OK", "low", "DONE")]
            with case(
                f"history_{protocol}_{side}",
                plan,
                capabilities=levels,
                protocol=protocol,
                model=model,
            ) as c:
                enable(c, json.dumps(budget))
                if side:
                    assert c.invoke("createSideChat")
                row = c.ask(prompt, side)
                usage = row["turnUsage"]
                assert usage["effort"] == dict(level=level, reason="history")
                assert "judge" not in usage["phases"] and len(c.requests) == 1
                assert c.requests[0]["model"] == model
                # A prior turn is outside the learned scope.
                assert c.ask(prompt, side)["turnUsage"]["effort"]["reason"] == "judge"
                c.reopen()
                assert (c.side_rows if side else c.rows)[1]["turnUsage"] == usage

    budget = dict(
        version=1,
        model=chat_model("chat-completions"),
        cap=4096,
        route=f"http://127.0.0.1:{server.server_port}/chat/completions",
        level="high",
    )
    for name, change in (
        ("invalid", None),
        ("version", dict(version=2)),
        ("grade", dict(level="max")),
        ("model", dict(model="other")),
        ("route", dict(route=budget["route"] + "/other")),
        ("cap", dict(cap=8192)),
        ("tools", {}),
        ("advisor", {}),
        ("levels", {}),
    ):
        caps = (
            levels
            if name != "levels"
            else dict(effort=dict(supported_levels=["low", "medium"]))
        )
        with case(
            f"history_skip_{name}", [chat("medium"), chat("OK")], capabilities=caps
        ) as c:
            if name == "advisor":
                url = c.state["modelSettings"]["url"]
                assert c.invoke("configureAdvisorOptions", url, "reviewer", False, True)
            enable(
                c,
                "{" if change is None else json.dumps(dict(budget, **change)),
                tools=name == "tools",
            )
            assert c.ask(prompt)["turnUsage"]["effort"]["reason"] == "judge"
            assert c.requests[0]["model"] == (
                "reviewer" if name == "advisor" else budget["model"]
            )
            assert c.requests[-1]["reasoning_effort"] == "medium"

    for name, question, reason, level in (
        ("manual", prompt, "manual", "low"),
        ("local", prompt, "chat", "medium"),
        ("deep", "Think carefully about the answer.", "deep", "max"),
        (
            "complex",
            "Give at least six samples, each at most ten bytes.",
            "complex",
            "high",
        ),
        ("retry", prompt, "history", "high"),
    ):
        plan = ([BUSY] if name == "retry" else []) + [chat("OK")]
        with case(
            f"history_{name}",
            plan,
            capabilities=levels,
            reasoningEffort="low" if name == "manual" else "",
        ) as c:
            enable(c, json.dumps(budget), local=name == "local")
            assert c.ask(question)["turnUsage"]["effort"] == dict(
                level=level, reason=reason
            )
            assert all(body["reasoning_effort"] == level for body in c.requests)


def high_budget():
    levels = dict(effort=dict(supported_levels=["low", "medium", "high", "max"]))
    prompt = "Design a fair allocation procedure."

    def enable(c, policy, *, local=False, tools=False, ordinary=False):
        if not tools:
            assert c.invoke("updateToolAccess", "chat-only")
        c.close()
        env = dict(os.environ, NEVERD_HARNESS_HIGH_BUDGET=json.dumps(policy))
        if tools or ordinary:
            env.pop("NEVERD_HARNESS_CHAT_TEXT_ONLY", None)
        else:
            env["NEVERD_HARNESS_CHAT_TEXT_ONLY"] = "1"
        env["NEVERD_HARNESS_LOCAL_EFFORT_ONLY"] = "1" if local else "0"
        c.open(env=env)

    for protocol in PROTOCOLS:
        model = chat_model(protocol)
        endpoint = f"http://127.0.0.1:{server.server_port}/{protocol.replace('-', '/')}"
        budget = dict(
            version=1, model=model, route=endpoint, cap=4096, reviewTokens=700
        )
        plan = [protocol_reply(protocol, "OK") for _ in range(2)]
        with case(
            f"high_budget_{protocol}",
            plan,
            capabilities=levels,
            protocol=protocol,
            model=model,
        ) as c:
            enable(c, budget)
            first = c.ask(prompt)["turnUsage"]["effort"]
            assert first == dict(level="high", reason="complex", reviewTokens=700), (
                first
            )
            second = c.ask(prompt)["turnUsage"]["effort"]
            assert second == dict(level="high", reason="complex"), second
            assert "700 reasoning tokens" in json.dumps(c.requests[0])
            assert "700 reasoning tokens" not in json.dumps(c.requests[1])
            c.reopen()
            assert c.rows[1]["turnUsage"]["effort"] == first

    budget = dict(
        version=1,
        model=chat_model("chat-completions"),
        cap=4096,
        route=f"http://127.0.0.1:{server.server_port}/chat/completions",
        reviewTokens=700,
    )
    for name, change in (
        ("model", dict(model="other")),
        ("route", dict(route=budget["route"] + "/other")),
        ("cap", dict(cap=8192)),
        ("zero", dict(reviewTokens=0)),
        ("ceiling", dict(reviewTokens=4096)),
        ("text", dict(reviewTokens="700")),
        ("tools", {}),
        ("ordinary", {}),
        ("local", {}),
        ("advisor", {}),
        ("manual", {}),
        ("deep", {}),
    ):
        with case(
            f"high_budget_skip_{name}",
            [chat("OK")],
            capabilities=levels,
            reasoningEffort="high" if name == "manual" else "",
        ) as c:
            if name == "advisor":
                url = c.state["modelSettings"]["url"]
                assert c.invoke("configureAdvisorOptions", url, "reviewer", False, True)
            enable(
                c,
                dict(budget, **change),
                local=name == "local",
                tools=name == "tools",
                ordinary=name == "ordinary",
            )
            text = "Think carefully. " + prompt if name == "deep" else prompt
            effort = c.ask(text)["turnUsage"]["effort"]
            assert "reviewTokens" not in effort and "reasoning tokens" not in str(
                c.requests
            )
            assert effort["reason"] == (
                name if name in ("manual", "deep") else "complex"
            )
            assert effort["level"] == ("max" if name == "deep" else "high")

    with case("high_budget_retry", [BUSY, chat("OK")], capabilities=levels) as c:
        enable(c, budget)
        assert c.ask(prompt)["turnUsage"]["effort"]["reviewTokens"] == 700
        assert c.requests[0] == c.requests[1]

    # Put the original request just below the 80% compaction threshold.
    # Guidance must not change the admission decision or displace evidence.
    question = prompt + " x" * 12000
    with case("high_budget_size", [chat("OK")], capabilities=levels) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        c.ask(question)
        original = c.requests[0]
        (size,) = (
            e["estimatedInput"] for e in c.events() if e["kind"] == "model_request"
        )
    window = budget["cap"] + (size + 4) * 5 // 4
    with case(
        "high_budget_tight", [chat("OK")], capabilities=levels, contextTokens=window
    ) as c:
        enable(c, budget)
        assert "reviewTokens" not in c.ask(question)["turnUsage"]["effort"]
        assert c.requests[0] == original


def judge_recovery():
    levels = dict(effort=dict(supported_levels=["low", "medium", "high"]))
    prompt = "Choose a name"
    for protocol in PROTOCOLS:
        settings = dict(protocol=protocol, model=chat_model(protocol), capabilities=levels)
        for side in (False, True):
            for code in (429, 503):
                plan = [(code, "1"), protocol_reply(protocol, "OK")]
                with case(f"judge_wait_{protocol}_{side}_{code}", plan, **settings) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask(prompt, side)
                    assert row["text"] == "OK" and server.times[1] - server.times[0] >= 1
                    usage = row["turnUsage"]
                    assert usage["effort"]["reason"] == "fallback"
                    phases = usage["phases"]
                    assert phases["judge"]["requests"] == phases["answer"]["requests"] == 1
                    assert "retry" not in phases and phases["retryWaitMs"] >= 950
                    stages = [e["retry"] for e in c.events() if "retry" in e]
                    assert [e["state"] for e in stages] == ["scheduled", "started", "ended"]
                    assert stages[0]["attempt"] == 0 and stages[-1]["outcome"] == "completed"
                    c.reopen()
                    assert not (c.side if side else c.state)["queuePaused"]
        refusal = {
            "responses": dict(
                status="completed",
                output=[
                    dict(
                        type="message",
                        role="assistant",
                        content=[dict(type="refusal", refusal="low")],
                    )
                ],
            ),
            "messages": dict(stop_reason="refusal", content=[dict(type="text", text="low")]),
            "chat-completions": chat("", "content_filter"),
        }
        with case(f"judge_declined_{protocol}", [refusal[protocol]], **settings) as c:
            row = c.ask(prompt, status="failed")
            if protocol == "responses":
                assert INCOMPLETE_RESPONSE in row["text"], row["text"]

    for code in (402, 403):
        with case(f"judge_stop_{code}", [(code, "denied")], capabilities=levels) as c:
            c.ask(prompt, status="failed")
    for code in (429, 503):
        with case(f"judge_overflow_{code}", [(code, "9" * 25)], capabilities=levels) as c:
            c.ask(prompt, status="interrupted")
            c.reopen()
            assert c.state["draft"] == prompt
    with case("judge_no_header", [(429, None), chat("OK")], capabilities=levels) as c:
        assert c.ask(prompt)["text"] == "OK" and server.times[1] - server.times[0] >= 2
    with case("judge_answer_budget", [(429, "1"), BUSY, chat("OK")], capabilities=levels) as c:
        phases = c.ask(prompt)["turnUsage"]["phases"]
        assert all(phases[k]["requests"] == 1 for k in ("judge", "answer", "retry"))
        assert c.requests[1] == c.requests[2]
        assert [e["attempt"] for e in c.events() if e["kind"] == "model_retry"] == [1]

    for side in (False, True):
        with case(
            f"judge_deadline_{side}", [(503, "2")], capabilities=levels, timeoutSeconds=1
        ) as c:
            if side:
                assert c.invoke("createSideChat")
            c.ask(prompt, side, "interrupted")
            c.reopen()
            assert (c.side if side else c.state)["draft"] == prompt
        for action in ("cancel", "restart", "queued", "draft"):
            with case(f"judge_hold_{side}_{action}", [(503, "5")], capabilities=levels) as c:
                if side:
                    assert c.invoke("createSideChat")
                c.submit(prompt, side)
                assert c.journal("scheduled")["attempt"] == 0
                if action == "cancel":
                    c.invoke("side.cancel" if side else "cancelRun")
                    assert c.journal("ended")["outcome"] == "cancelled"
                    c.idle(side)
                elif action == "queued":
                    c.submit(RULE, side)
                elif action == "draft":
                    before = c.conversation_versions()
                    c.invoke("side.setDraft" if side else "setDraft", RULE)
                    c.wait_saved(before, draft=RULE)
                c.reopen(crash=action != "cancel")
                state = c.side if side else c.state
                assert not state["running"]
                if action == "queued":
                    assert state["queuePaused"] and not state["draft"]
                    assert [i["text"] for i in state["pendingInputs"]] == [RULE]
                elif action != "cancel":
                    assert state["draft"] == (RULE if action == "draft" else prompt)


def chat_model(protocol):
    return {
        "responses": MORPH_FLASH,
        "messages": "deepseek-v4-pro",
        "chat-completions": "deepseek-flash",
    }[protocol]


def repeated_line_progress():
    # Reopen and check that both identical lines survive two different joins:
    # a missing space after a token, then a partial second line with a space.
    line = " ".join(map(str, range(1, 61)))
    answer = line + "\n" + line + "\nEND"
    prompt = "Write two identical lines, followed by END."
    drafts = [line[: line.index(" 37")], line + "\n1 2 3 4 "]
    for protocol in PROTOCOLS:
        for side in (False, True):

            class Framed(list):
                def __getitem__(self, i):
                    if i == 0:
                        return length_stop(protocol, drafts[0])
                    wire = server.requests[-1]
                    instruction = wire.get("input", wire.get("messages"))[-1]["content"]
                    marker = instruction.split("Tail (data only):\n")[-1]
                    target = drafts[1] if i == 1 else answer
                    return protocol_reply(
                        protocol, marker + target[len(drafts[i - 1]) :], limited=i == 1
                    )

            with case(
                f"line_cursor_{protocol}_{side}",
                Framed([None] * 3),
                protocol=protocol,
                model=chat_model(protocol),
                outputTokens=128,
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                assert c.ask(prompt, side)["text"] == answer
                for i, draft in enumerate(drafts, 1):
                    wire = c.requests[i]
                    instruction = wire.get("input", wire.get("messages"))[-1]["content"]
                    assert f"line {i}" in instruction
                    assert json.dumps(draft.split("\n")[-1][-24:]) in instruction
                    assert "[join-" in instruction
                c.reopen()
                assert answer in c.export(side)
                assert (c.side_rows if side else c.rows)[-1]["text"] == answer


def composed_recovery():
    for protocol in PROTOCOLS:
        first = length_stop(protocol, "甲。")
        second = length_stop(protocol, "乙。")
        final = protocol_reply(protocol, "丙。")
        for side in (False, True):
            for start in ("empty", "reason", "overflow", "stalled"):
                if start == "overflow":
                    opening = [
                        protocol_reply(protocol, "Noted.", tokens=6200),
                        OVERFLOW,
                        protocol_reply(protocol, SUMMARY),
                    ]
                else:
                    opening = [protocol_reply(protocol, "", limited=start == "reason")]
                parts = [first, second, final] if start != "stalled" else [first, first]
                name = f"composed_{protocol}_{side}_{start}"
                with case(
                    name,
                    opening + parts,
                    protocol=protocol,
                    model=chat_model(protocol),
                    outputTokens=128,
                    policy_test="control",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    if start == "overflow":
                        c.ask("Old weather notes. " * 1000, side)
                    status = "interrupted" if start == "stalled" else "succeeded"
                    row = c.ask("按顺序回答甲、乙、丙。", side, status)
                    if start == "stalled":
                        assert row["text"].startswith("甲。") and row["text"].count("甲。") == 1
                    else:
                        assert row["text"] == "甲。乙。丙。"
                    for req in c.requests[-len(parts) + 1 :]:
                        assert not req.get("tools") and "fixture-private" not in str(req)
                        assert "甲。" in str(req) and "Continue exactly" in str(req)
                        assert "no visible answer" not in str(req)
                        assert req.get("max_tokens", req.get("max_output_tokens")) == 128
                        if start == "overflow":
                            assert "BLUE-KITE" in str(req)
                    c.reopen()
                    assert (c.side_rows if side else c.rows)[-1]["text"] == row["text"]
                    assert c.export(side).count("甲。") == 1


def followup_retry():
    for protocol in PROTOCOLS:
        done = protocol_reply(protocol, "乙。")
        first = length_stop(protocol, "甲。")
        for side in (False, True):
            for start in ("cut", "empty", "reason", "overflow"):
                if start == "cut":
                    opening = [first]
                    rest = [(429, "3"), done]
                else:
                    opening = [protocol_reply(protocol, "", limited=start == "reason")]
                    if start == "overflow":
                        opening = [
                            protocol_reply(protocol, "Ready.", tokens=6200),
                            OVERFLOW,
                            protocol_reply(protocol, SUMMARY),
                        ]
                    rest = [(503, "1"), first, done]
                name = f"followup_{protocol}_{side}_{start}"
                with case(
                    name,
                    opening + rest,
                    protocol=protocol,
                    model=chat_model(protocol),
                    outputTokens=128,
                    policy_test="control",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    if start == "overflow":
                        c.ask("Old weather notes. " * 1000, side)
                    row = c.ask("Write two lines verbatim.", side)
                    assert row["text"] == "甲。乙。"
                    pos = len(opening)
                    assert c.requests[pos] == c.requests[pos + 1]
                    assert server.times[pos + 1] - server.times[pos] >= (
                        2.95 if start == "cut" else 1.95
                    )
                    assert not c.requests[pos].get("tools")
                    assert row["turnUsage"]["phases"]["retry"]["requests"] >= 1
                    assert row["turnUsage"]["incomplete"]
                    assert not (c.side if side else c.state).get("queuePaused")
                    c.reopen()
                    assert c.export(side).count("甲。乙。") == 1
                    assert (c.side_rows if side else c.rows)[-1]["text"] == row["text"]
    for side in (False, True):
        # Exercise both the original short response and a partial reply
        # larger than a pipe. No foreground read until the retry is durable.
        partial = "Start " * 16384 if side else "Start"
        with case(f"followup_cancel_{side}", [chat(partial, "length"), (429, "120")]) as c:
            if side:
                assert c.invoke("createSideChat")
            c.submit(QUESTION, side)
            c.journal("scheduled")
            c.invoke("side.cancel" if side else "cancelRun")
            c.idle(side)
            c.reopen()
            assert (c.side_rows if side else c.rows)[-1]["status"] == "cancelled"
    # No new retry allowance on each successive length stop.
    plan = [chat(part, "length") if part else BUSY for part in ("A.", "", "B.", "", "C.", "")]
    with case("followup_shared_budget", plan) as c:
        row = c.ask(status="failed")
        assert row["text"].startswith("A.B.C.")
        assert c.requests[1] == c.requests[2] and c.requests[3] == c.requests[4]


def stream_terminals():
    for protocol in ("chat-completions", "messages"):
        body = protocol_reply(protocol, "Draft.")
        if protocol == "chat-completions":
            prefix = frame("Draft.")
            normal, limited = frame("", "stop"), frame("", "length")
            late = frame("LATE")
            private = packet(choices=[dict(delta=dict(reasoning_content="LATE"))])
            action = packet(choices=[dict(delta=dict(tool_calls=[dict(index=0, id="LATE")]))])
            usage = packet(choices=[], usage=USAGE)
            end = b"data: [DONE]\n\n"
        else:
            prefix = body.split(b'data: {"type": "message_delta"')[0]
            normal = packet(type="message_delta", delta=dict(stop_reason="end_turn"))
            limited = packet(type="message_delta", delta=dict(stop_reason="max_tokens"))
            late = packet(
                type="content_block_delta", index=0, delta=dict(type="text_delta", text="LATE")
            )
            private = packet(
                type="content_block_delta",
                index=0,
                delta=dict(type="thinking_delta", thinking="LATE"),
            )
            action = packet(
                type="content_block_start", index=1, content_block=dict(type="tool_use", id="LATE")
            )
            usage = packet(type="message_delta", delta={}, usage=dict(output_tokens=30))
            end = packet(type="message_stop")
        for side in (False, True):
            for name, tail in [
                ("late", normal + late),
                ("private", normal + private),
                ("action", normal + action),
                ("conflict", limited + normal),
                ("reverse", normal + limited),
                ("usage", normal + usage + normal),
                ("limit_usage", limited + usage),
            ]:
                plan = [prefix + tail + end]
                if name == "limit_usage":
                    plan.append(protocol_reply(protocol, " Tail."))
                with case(
                    f"sealed_{protocol}_{side}_{name}",
                    plan,
                    protocol=protocol,
                    model=chat_model(protocol),
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    valid = name in ("usage", "limit_usage")
                    row = c.ask(QUESTION, side, "succeeded" if valid else "interrupted")
                    if valid:
                        assert row["text"] == (
                            "Draft. Tail." if name == "limit_usage" else "Draft."
                        )
                    else:
                        assert row["text"].startswith("Draft.") and "LATE" not in row["text"]
                        assert INCONSISTENT_STREAM in row["text"]
                    c.reopen()
                    assert (c.side_rows if side else c.rows)[-1]["text"] == row["text"]


def cache_receipts():
    # One fixture matrix for provider receipts in both the workspace and scorer.
    for name, detail, alias, miss, expected in (
        ("agree", 90, 90, 22, 90),
        ("alias", ..., 90, 22, 90),
        ("detail", 90, ..., ..., 90),
        ("zero", 0, 0, 112, 0),
        ("full", 112, 112, 0, 112),
        ("integral", 90.0, 90.0, 22.0, 90),
        ("bool_detail", False, 0, 112, None),
        ("missing", ..., ..., ..., None),
        ("conflict", 90, 2, 22, None),
        ("negative", -1, -1, 113, None),
        ("too_large", 113, 113, ..., None),
        ("bool", 1, True, 111, None),
        ("wrong_type", 90, "90", 22, None),
        ("wrong_detail", "90", 90, 22, None),
        ("null", None, 90, 22, None),
        ("fraction", 0.5, 0.5, ..., None),
        ("miss", 90, 90, 12, None),
        ("bad_miss", 90, 90, "22", None),
        ("only_miss", ..., ..., 22, None),
    ):
        fields = {}
        if detail is not ...:
            fields["prompt_tokens_details"] = dict(cached_tokens=detail)
        if alias is not ...:
            fields["prompt_cache_hit_tokens"] = alias
        if miss is not ...:
            fields["prompt_cache_miss_tokens"] = miss
        yield name, dict(prompt_tokens=112, completion_tokens=30, **fields), expected
    yield "bad_details", dict(USAGE, prompt_tokens_details="bad"), None


def cache_consistency():
    for name, usage, expected in cache_receipts():
        for side in (False, True):
            with case(f"accounting_{side}_{name}", [dict(chat("OK"), usage=usage)]) as c:
                if side:
                    assert c.invoke("createSideChat")
                row = c.ask("Say OK.", side)
                turn = row["turnUsage"]
                assert turn["input"] == 112 and turn["output"] == 30
                assert turn.get("cached") == turn["phases"]["answer"].get("cached") == expected
                for reopened in (False, True):
                    if reopened:
                        c.reopen()
                    context = c.context(side)
                    assert context.get("cacheReported", False) == (expected is not None)
                    if expected is not None:
                        assert context["cached"] == expected


def smaller_window():
    p = "responses"
    for side in (False, True):
        for switch in (False, True):
            for kind in ("summary", "ok", "large", "answer", "draft", "queue"):
                name = f"handoff_{switch}_{side}_{kind}"
                plan = [protocol_reply(p, "Ocean. " * 10500)]
                if kind in ("ok", "answer"):
                    plan += [protocol_reply(p, SUMMARY)] * 3
                    plan += [protocol_reply(p, TAIL) if kind == "ok" else (402, "payment")]
                elif kind == "summary":
                    plan += [OVERFLOW]
                elif kind in ("draft", "queue"):
                    plan += ["slow_error:402"]
                with case(name, plan, protocol=p, model="deepseek-v4-pro") as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask("Keep the original.", side)
                    path = next(c.book.rglob("context.json"))
                    original = path.read_bytes()
                    saved = c.state["modelSettings"]
                    model = MORPH_FLASH if switch else saved["model"]
                    profile = dict(
                        saved,
                        contextTokens=16000,
                        outputTokens=4096,
                        model=model,
                        followModelContext=False,
                        useModelDefaults=False,
                    )
                    assert c.invoke("updateModelSettings", profile, "", False, "")
                    prompt = "a" * 37000 if kind == "large" else QUESTION
                    if kind in ("draft", "queue"):
                        c.submit(prompt, side)
                        if kind == "queue":
                            c.submit(RULE, side)
                        else:
                            c.invoke("side.setDraft" if side else "setDraft", RULE)
                        c.idle(side)
                    else:
                        status = (
                            "succeeded"
                            if kind == "ok"
                            else "interrupted"
                            if kind == "large"
                            else "failed"
                        )
                        row = c.ask(prompt, side, status)
                        if kind == "ok":
                            assert row["text"] == TAIL and c.context(side)["compactions"] == 1
                    assert all(body["model"] == model for body in c.requests[1:])
                    assert sum(
                        body["input"][-1]["content"] == prompt for body in c.requests[1:]
                    ) == int(kind in ("ok", "answer"))
                    c.reopen()
                    state = c.side if side else c.state
                    if kind == "ok":
                        assert not state["draft"] and path.read_bytes() != original
                    else:
                        assert path.read_bytes() == original
                        if kind in ("draft", "queue"):
                            assert state["queuePaused"]
                            assert state["draft"] == (RULE if kind == "draft" else "")
                            assert [r["text"] for r in state["pendingInputs"]] == (
                                [prompt, RULE] if kind == "queue" else [prompt]
                            )
                        else:
                            assert state["draft"] == prompt


def calibrated_chat():
    # The retry receipt is deliberately tiny. Only the first request's
    # input describes the original full history; no output cap may grow.
    rule = "后续回复必须以 BLUE-KITE 结尾。"
    note = rule + " September October November December." * 660
    question = "Notes:" + " December" * 1440 + "\n按之前的要求继续。"
    for protocol in PROTOCOLS:
        for side in (False, True):
            for mode, prefix, suffix in (
                ("reasoning", "", "好"),
                ("text", "已", "阅"),
                ("lines", "重复\n重复\n", "重复"),
                ("table", "|月份|总数|\n|---|---|\n|十二月|", "12|"),
                ("fence", "~~~text\nhello\n", "world\n~~~"),
            ):
                plan = [
                    protocol_reply(protocol, prefix, tokens=3654, limited=True),
                    protocol_reply(protocol, suffix, tokens=144),
                    protocol_reply(protocol, "结尾：BLUE-", tokens=6163, limited=True),
                    protocol_reply(protocol, "KITE", tokens=154),
                ]
                with case(
                    f"calibrated_{protocol}_{side}_{mode}",
                    plan,
                    protocol=protocol,
                    model=MORPH_FLASH,
                    contextTokens=12288,
                    outputTokens=128,
                    policy_test="control",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    assert c.ask(note, side)["text"] == prefix + suffix
                    usage = c.context(side)
                    assert not usage["measured"] and usage["estimated"]
                    assert 3654 < usage["tokens"] < 3900
                    c.reopen()
                    assert c.ask(question, side)["text"] == "结尾：BLUE-KITE"
                    assert c.context(side)["compactions"] == 0
                    for i, req in enumerate(c.requests):
                        history = req.get("input", req.get("messages"))
                        assert note in [x["content"] for x in history]
                        if i >= 2:
                            assert question in [x["content"] for x in history]
                        if i == 3:
                            assert "exact spelling" in history[-1]["content"]
                        assert not req.get("tools") and "fixture-private" not in str(req)
                        assert (
                            next(
                                req[k]
                                for k in (
                                    "max_output_tokens",
                                    "max_tokens",
                                    "max_completion_tokens",
                                )
                                if k in req
                            )
                            == 128
                        )


def recovery_budget():
    for side in (False, True):
        # The last full prompt fit the local estimate but triggered proactive
        # compaction on measured input. Two unusable summaries must not
        # suppress the answer; no headroom still means no POST.
        for room in (True, False):
            plan = capacity()[:2] + [
                # Of 59,904 input tokens, leave 204 for the continuation:
                # enough for the join instruction but not the next turn's
                # 256-token safety margin after a failed summary.
                chat("Cut", "length", tokens=49500 if room else 59700, native=True),
                chat(" off", tokens=153, native=True),
                chat("bad checkpoint"),
                chat("bad checkpoint"),
            ]
            if room:
                plan.append(chat("Answer"))
            with case(f"retry_headroom_{side}_{room}", plan, policy_test="control") as c:
                if side:
                    assert c.invoke("createSideChat")
                c.ask("Use BLUE-KITE. " + NOTES[0], side)
                c.ask(NOTES[1], side)
                assert c.ask(NOTES[2], side)["text"] == "Cut off"
                c.reopen()
                row = c.ask(QUESTION, side, "succeeded" if room else "interrupted")
                assert sum(e["kind"] == "context_summary_request" for e in c.events()) == 2
                if room:
                    assert row["text"] == "Answer"
                    assert "BLUE-KITE" in str(c.last) and "Cut off" in str(c.last)
                else:
                    assert (c.side if side else c.state)["draft"] == QUESTION

        # If even the join would overrun the measured window, do not
        # discard the earlier question or send another request.
        with case(
            f"retry_no_join_{side}",
            capacity()[:2] + [chat("Cut", "length", tokens=59800, native=True)],
            policy_test="control",
        ) as c:
            if side:
                assert c.invoke("createSideChat")
            c.ask("Use BLUE-KITE. " + NOTES[0], side)
            c.ask(NOTES[1], side)
            row = c.ask(NOTES[2], side, "interrupted")
            assert (
                row["text"].startswith("Cut") and row["turnUsage"]["stopReason"] == "context_limit"
            )
            c.reopen()
            assert (c.side_rows if side else c.rows)[-1]["text"] == row["text"]

        # A missing cutoff receipt must not drop an old correction along
        # with a very long assistant answer. Do not replay private fields.
        cut = chat("The answer: ", "length", native=True)
        del cut["usage"]
        long_answer = " December" * 21000
        plan = [
            chat(long_answer, tokens=500, native=True),
            chat("Ready", tokens=21800, native=True),
            cut,
            chat("ORCHID", native=True),
        ]
        plan[0]["usage"]["completion_tokens"] = 21000
        with case(f"unmetered_history_{side}", plan, contextTokens=80000, outputTokens=24576) as c:
            if side:
                assert c.invoke("createSideChat")
            c.ask("Correction: ORCHID.", side)
            c.ask("Ready?", side)
            assert c.ask("Which name?", side)["text"] == "The answer: ORCHID"
            assert "ORCHID" in str(c.last) and "Ready?" in str(c.last)
            assert long_answer not in str(c.last) and "fixture-private" not in str(c.last)
            assert not c.context(side).get("prefixInput")


def migrated_chat():
    for p in PROTOCOLS:
        for side in (False, True):
            for change in ("model", "effort", "protocol", "legacy", "damaged", "type"):
                target = (
                    ("chat-completions" if p == "responses" else "responses")
                    if change == "protocol"
                    else p
                )
                plan = [protocol_reply(p, "Noted", tokens=150), protocol_reply(target, "Two")]
                valid = change not in ("damaged", "type")
                if valid:
                    plan.extend(
                        [
                            protocol_reply(target, "Three"),
                            protocol_reply(target, "Four"),
                            protocol_reply(p, "Five"),
                        ]
                    )
                with case(
                    f"migrated_{p}_{side}_{change}", plan, protocol=p, model=MORPH_FLASH
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask("Remember RIVER-413.", side)
                    original = dict(c.state["modelSettings"])
                    settings = dict(original)
                    if change == "protocol":
                        route = "responses" if target == "responses" else "chat/completions"
                        settings.update(
                            protocol=target, url=f"http://127.0.0.1:{server.server_port}/{route}"
                        )
                    elif change == "effort":
                        settings["reasoningEffort"] = "high"
                    else:
                        settings["model"] = "deepseek-v4-pro"
                    assert c.invoke("updateModelSettings", settings, "", False, "")
                    assert c.ask("Second", side)["text"] == "Two"
                    path = next(c.book.rglob("context.json"))
                    state = json.loads(path.read_bytes())
                    pair = state["groups"][0]
                    assert "requestOnly" not in pair
                    assert "fixture-private" not in str(pair)
                    backup = path.with_name(path.name + ".before-request-only-v2")
                    if change in ("legacy", "damaged", "type"):
                        pair["requestOnly"] = "false" if change == "type" else None
                        if change == "damaged":
                            pair["items"][1]["content"] = "Different"
                        path.write_text(json.dumps(state), encoding="utf-8")
                        source = path.read_bytes()
                    if not valid:
                        c.ask("Third", side, "failed")
                        assert path.read_bytes() == source and not backup.exists()
                        continue
                    assert c.ask("Third", side)["text"] == "Three"
                    c.reopen()
                    assert c.ask("Fourth", side)["text"] == "Four"
                    assert c.invoke("updateModelSettings", original, "", False, "")
                    assert c.ask("Fifth", side)["text"] == "Five"
                    assert "requestOnly" not in json.loads(path.read_bytes())["groups"][0]
                    for request in c.requests[1:]:
                        assert str(request).count("RIVER-413") == 1
                        assert "fixture-private" not in str(request)
                    if change == "legacy":
                        assert backup.read_bytes() == source
                    else:
                        assert not backup.exists()


def transcript_commit():
    for side in (False, True):
        for mode in ("failed_write", "stale_run", "stale_prompt", "no_commit", "crash"):
            # Save the real running snapshot at POST time. In the failure
            # case a directory blocks just the final transcript replacement.
            class Plan(list):
                def __getitem__(self, index):
                    if index == 0:
                        self.path = next(
                            path
                            for path in c.book.rglob("conversation.json")
                            if "Which park?" in path.read_text(encoding="utf-8")
                        )
                        self.before = json.loads(self.path.read_bytes())
                        if mode == "failed_write":
                            self.path.unlink()
                            self.path.mkdir()
                    return super().__getitem__(index)

            valid = mode in ("crash", "failed_write")
            plan = Plan([chat("SAVED-428")])
            if valid:
                plan.append(chat("Continued"))
            with case(f"commit_{side}_{mode}", plan) as c:
                if side:
                    assert c.invoke("createSideChat")
                status = "save_pending" if mode == "failed_write" else "succeeded"
                assert c.ask("Which park?", side, status)["text"] == "SAVED-428"
                if mode == "failed_write":
                    assert (c.side if side else c.state)["queuePaused"]
                c.close(crash=True)
                if mode == "failed_write":
                    plan.path.rmdir()
                prior = plan.before
                context = plan.path.with_name("context.json")
                saved = json.loads(context.read_bytes())
                assert saved["committedChat"] == prior["messages"][-1]["runId"]
                if mode == "stale_run":
                    saved["committedChat"] = prior["messages"][-2]["id"]
                if mode == "stale_prompt":
                    prior["messages"][-2]["text"] = "Changed question"
                if mode == "no_commit":
                    del saved["committedChat"]
                context.write_text(json.dumps(saved), encoding="utf-8")
                plan.path.write_text(json.dumps(prior), encoding="utf-8")
                c.open()
                c.reopen()
                row = (c.side_rows if side else c.rows)[-1]
                assert len(c.requests) == 1
                assert row["status"] == ("succeeded" if valid else "interrupted")
                assert c.export(side).count("SAVED-428") == int(valid)
                if valid:
                    assert row["text"] == "SAVED-428"
                    assert json.loads(plan.path.read_bytes())["messages"][-1]["text"] == row["text"]
                    c.ask("Again", side)
                    assert str(c.last).count("SAVED-428") == 1


def session_totals():
    for side in (False, True):
        for p in PROTOCOLS:
            for missing in (False, True):
                reply = protocol_reply(p, "River notes")
                # The title may finish before or after the answer.
                with case(
                    f"totals_title_{p}_{side}_{missing}",
                    [reply, reply],
                    protocol=p,
                    model=MORPH_FLASH,
                    automatic_titles=True,
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    if missing:

                        class TitleFailure(list):
                            def __getitem__(self, index):
                                body = c.requests[-1]
                                if 1024 in [
                                    body.get(k)
                                    for k in (
                                        "max_output_tokens",
                                        "max_completion_tokens",
                                        "max_tokens",
                                    )
                                ]:
                                    return (402, "payment")
                                return super().__getitem__(index)

                        c.server.plan = TitleFailure(c.server.plan)
                    row = c.ask("What is a river?", side)
                    assert row["turnUsage"]["output"] == 30
                    totals = c.context(side)["sessionTotals"]
                    while totals["requests"] < 2 or (totals["unknown"] and not totals["failed"]):
                        c.read()
                        totals = c.context(side)["sessionTotals"]
                    assert totals["requests"] == 2 and totals["titles"] == 1
                    assert totals["output"] == (30 if missing else 60)
                    assert totals["input"] == (112 if missing else 224)
                    assert totals["unknown"] == totals["failed"] == int(missing)
                    c.reopen()
                    assert c.context(side)["sessionTotals"] == totals
                    if side:
                        assert "sessionTotals" not in c.usage

        for kind in ("used", "discarded", "retry", "missing", "crash", "corrupt"):
            plan = [chat("Spring. " * 1000, native=True)]
            if kind in ("used", "discarded"):
                plan += [chat(SUMMARY)]
            if kind == "missing":
                plan += [dict(choices=chat("Done")["choices"])]
            if kind == "retry":
                plan += [(503, "0"), chat("Done")]
            if kind == "crash":
                plan += ["hold_text"]
            if kind == "corrupt":
                plan += [chat("Still working")]
            with case(f"totals_{kind}_{side}", plan) as c:
                if side:
                    assert c.invoke("createSideChat")
                c.ask(QUESTION, side)
                if kind in ("used", "discarded"):
                    assert c.manage("prepare", side)
                    c.wait_summary("ready", side)
                    if kind == "used":
                        assert c.invoke("compactSession", side)
                        c.idle(side)
                    else:
                        assert c.manage("cancel", side)
                elif kind == "crash":
                    c.submit(RULE, side)
                    deadline = time.monotonic() + 5
                    while len(c.requests) < 2:
                        assert time.monotonic() < deadline
                        time.sleep(0.01)
                    c.reopen(crash=True)
                elif kind == "corrupt":
                    path = next(c.book.rglob("session-usage.json"))
                    path.write_text('{"version":1,"requests":-1}', encoding="utf-8")
                    c.reopen()
                    assert c.context(side)["sessionTotals"] == {"unavailable": True}
                    c.ask("Next", side)
                    assert path.read_text(encoding="utf-8") == '{"version":1,"requests":-1}'
                    continue
                else:
                    c.ask("Next", side)
                c.reopen()
                totals = c.context(side)["sessionTotals"]
                assert totals["requests"] == len(plan)
                assert totals["output"] == (30 if kind in ("missing", "crash") else 60)
                assert totals["unknown"] == int(kind in ("missing", "retry", "crash"))


def cold_preflight():
    # A previous public turn with no counters is not proof of overflow.
    notes = "Park code: HAZEL-2859. " + "The boat passed by an island. " * 1000
    question = "What is the park code?"
    for p in PROTOCOLS:
        first = {
            "responses": dict(status="completed", output=[response_item("OK")]),
            "messages": dict(stop_reason="end_turn", content=[dict(type="text", text="OK")]),
            "chat-completions": dict(choices=chat("OK")["choices"]),
        }[p]
        for side in (False, True):
            for mode in ("cut", "format", "auth", "overflow", "other"):
                failure = length_stop(p, "") if mode == "cut" else protocol_reply(p, "not JSON")
                plan = [first] + ([(401, "unauthorized")] if mode == "auth" else [failure] * 2)
                success = mode in ("cut", "format")
                if success:
                    plan += [protocol_reply(p, "HAZEL-2859", tokens=10200), protocol_reply(p, "OK")]
                elif mode == "overflow":
                    plan.append(OVERFLOW)
                with case(
                    f"cold_summary_{p}_{side}_{mode}",
                    plan,
                    protocol=p,
                    model="text-fixture" if mode == "other" else chat_model(p),
                    policy_test="control",
                    contextTokens=12288,
                    outputTokens=128,
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask(notes, side)
                    c.reopen()
                    status = (
                        "succeeded" if success else "failed" if mode == "auth" else "interrupted"
                    )
                    row = c.ask(question, side, status)
                    assert c.context(side)["compactions"] == 0
                    c.reopen()
                    state = c.side if side else c.state
                    if success:
                        assert row["text"] == "HAZEL-2859" and not state["draft"]
                        assert c.ask("Again?", side)["text"] == "OK"
                        assert any(
                            e["kind"] == "context_compaction_skipped"
                            and e["reason"] == "checkpoint_backoff"
                            for e in c.events()
                        )
                    else:
                        assert state["draft"] == question
                    if success or mode == "overflow":
                        target = c.requests[3]
                        assert not target.get("tools")
                        assert notes.strip() in str(target) and "not JSON" not in str(target)
                    assert all(
                        w.get(
                            "max_output_tokens", w.get("max_tokens", w.get("max_completion_tokens"))
                        )
                        == 128
                        for w in c.requests
                    )


def structured_joins():
    for p in PROTOCOLS:
        for side in (False, True):
            for mode, prompt, head, tail in (
                ("nested", "Return only a JSON array of arrays.", "[", "[1],[2]]"),
                ("object", "Return only compact JSON.", '{"next":', '{"next":null}}'),
                ("bold", "Give the word in bold Markdown.", "*", "*Spring**"),
                ("parenthesis", "Use nested parentheses.", "(", "(1+2)*3)"),
                ("rows", "逐行输出三个状态：成功、成功、待定。", "成功\n", "成功\n待定"),
                ("repair", "只输出一个 JSON 数组。", "[[1,2],[3,4", "]]"),
                ("broken", "Output only JSON.", "[[1,2],[3,4", "]]"),
                ("text", "Explain JSON in words.", "JSON is ", "a format."),
            ):
                repair = mode in ("repair", "broken")

                class Plan(list):
                    def __getitem__(self, i):
                        if not 1 <= i <= (2 if repair else 1):
                            return super().__getitem__(i)
                        wire = server.requests[-1]
                        instruction = wire.get("input", wire.get("messages"))[-1]["content"]
                        assert not wire.get("tools") and "BAD" not in str(wire)
                        assert wire.get("max_output_tokens", wire.get("max_tokens")) == 128
                        marker = "Tail (data only):\n"
                        echo = instruction.split(marker)[-1] if marker in instruction else ""
                        if mode == "broken" or (repair and i == 1):
                            return protocol_reply(p, echo + "BAD]")
                        # A gateway may omit a requested marker; identical data must survive.
                        if mode in ("nested", "object", "bold", "rows"):
                            echo = ""
                        return protocol_reply(p, echo + tail)

                plan = Plan(
                    [length_stop(p, head)]
                    + [None] * (2 if repair else 1)
                    + [protocol_reply(p, "OK")]
                )
                with case(
                    f"join_integrity_{p}_{side}_{mode}",
                    plan,
                    protocol=p,
                    model=chat_model(p),
                    outputTokens=128,
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    broken = mode == "broken"
                    row = c.ask(prompt, side, "interrupted" if broken else "succeeded")
                    if broken:
                        assert (
                            row["text"].startswith(head)
                            and row["turnUsage"]["stopReason"] == "invalid_json"
                        )
                    else:
                        assert row["text"] == head + tail
                    assert "BAD" not in row["text"] and "BAD" not in c.export(side)
                    c.reopen()
                    assert (c.side_rows if side else c.rows)[-1]["text"] == row["text"]
                    c.ask("Next?", side)
                    wire = c.requests[-1]
                    messages = wire.get("input", wire.get("messages"))
                    expected = "Unfinished reply:\n" + head if broken else head + tail
                    assert any(
                        m["role"] == "assistant" and m["content"] == expected for m in messages
                    )
                    assert "BAD" not in str(wire) and "Tail (data only)" not in str(wire)


def json_limits():
    # Only the suffix may be replaced. A partial anchor isn't public text.
    head = '{"rows":[[1,2],[3,4],[5,6],'
    one, two, end = "[7,8],", "[9,10],", "[11,12]]}"
    for p in PROTOCOLS:
        for side in (False, True):
            for mode, segments, expected in (
                ("cascade", [(one, True), (two + end, False)], head + one + two + end),
                (
                    "repair",
                    [("[7,8", True), ("," + two + end, False), ("]," + two + end, False)],
                    head + one + two + end,
                ),
                # An unanchored suffix could silently turn 7 into 77 (valid JSON).
                (
                    "digits",
                    [("[7", True), ("7]," + two + end, False), (",8]," + two + end, False)],
                    head + one + two + end,
                ),
                ("limit", [(one, True), (two, True), ("[11", True)], head + one + two + "[11"),
                ("anchor", [("", True)], head),
            ):

                class Plan(list):
                    def __getitem__(self, i):
                        if not 1 <= i <= len(segments):
                            return super().__getitem__(i)
                        wire = server.requests[-1]
                        assert not wire.get("tools") and "BAD" not in str(wire)
                        assert wire.get("max_output_tokens", wire.get("max_tokens")) == 128
                        history = wire.get("input", wire.get("messages"))
                        draft = history[-2]["content"]
                        instruction = history[-1]["content"]
                        progress = "".join(part for part, cut in segments[: i - 1] if cut)
                        if mode in ("digits", "repair") and i == 3:
                            # The gateway ignored the requested tail. Regenerate
                            # the unfinished value without seeing it in the prompt.
                            assert draft == head and "Tail (data only)" not in instruction
                            text = expected[len(draft) :]
                            if mode == "repair":
                                text = "," + text
                            return protocol_reply(p, text)
                        anchor = instruction.split("Tail (data only):\n")[-1]
                        assert draft == head + progress and anchor == draft[-24:]
                        part, limited = segments[i - 1]
                        text = anchor + part if part else anchor[:2]
                        if mode == "digits" and i == 2:
                            text = part
                        return protocol_reply(p, text, limited=limited)

                plan = Plan(
                    [length_stop(p, head)] + [None] * len(segments) + [protocol_reply(p, "OK")]
                )
                with case(
                    f"json_limits_{p}_{side}_{mode}",
                    plan,
                    protocol=p,
                    model=chat_model(p),
                    outputTokens=128,
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    done = mode in ("cascade", "repair", "digits")
                    row = c.ask(
                        "Output one compact JSON object.",
                        side,
                        "succeeded" if done else "interrupted",
                    )
                    if done:
                        assert row["text"] == expected
                    else:
                        assert (
                            row["text"].startswith(expected)
                            and row["turnUsage"]["stopReason"] == "output_limit"
                        )
                    assert "BAD" not in c.export(side)
                    c.reopen()
                    assert (c.side_rows if side else c.rows)[-1]["text"] == row["text"]
                    c.ask("Next?", side)
                    wire = c.requests[-1]
                    history = wire.get("input", wire.get("messages"))
                    assert history[-2]["content"] == (
                        expected if done else "Unfinished reply:\n" + expected
                    )


def structured_recovery():
    # If reasoning consumed the first answer, don't replace the user's
    # format with a request for shorter prose before the very first byte.
    for p in PROTOCOLS:
        for side in (False, True):
            for limited in (False, True):
                for fmt, head, tail in (
                    ("JSON", "[[1,1],[2,2", "]]"),
                    ("CSV", "1,2,3\n4,", "5,6"),
                ):
                    with case(
                        f"structured_recovery_{p}_{side}_{limited}_{fmt}",
                        [
                            protocol_reply(p, "", limited=limited),
                            length_stop(p, head),
                            protocol_reply(p, tail),
                        ],
                        protocol=p,
                        model=chat_model(p),
                        outputTokens=128,
                        policy_test="control",
                    ) as c:
                        if side:
                            assert c.invoke("createSideChat")
                        row = c.ask(f"Use only the requested {fmt} format.", side)
                        assert row["text"] == head + tail
                        retry = c.requests[1]
                        instructions = retry.get("input", retry.get("messages"))[-1]["content"]
                        assert "plain text" not in instructions and fmt in instructions
                        for w in c.requests:
                            assert w.get(
                                "max_output_tokens", w.get("max_tokens")
                            ) == 128 and not w.get("tools")
                        c.reopen()
                        assert (c.side_rows if side else c.rows)[-1]["text"] == head + tail


def recovery_boundaries():
    for side in (False, True):
        for name, reply, kind in (
            ("preflight", {}, "unsent"),
            ("auth", service_error("authentication_error"), "rejected"),
            ("filter", service_error("content_filter"), "rejected"),
            ("service", service_error("unknown"), None),
        ):
            plan = capacity(final=59800) + [reply] if kind == "unsent" else [reply]
            with case(f"recovery_boundary_{name}_{side}", plan) as c:
                if side:
                    assert c.invoke("createSideChat")
                if kind == "unsent":
                    for note in NOTES:
                        c.ask(note, side)
                row = c.ask(QUESTION, side, "interrupted" if kind == "unsent" else "failed")
                assert row["turnUsage"].get("recovery") == kind, row["turnUsage"]
                c.reopen()
                assert not c.invoke("prepareReplyRecovery", row["id"], side, False)
                if kind == "unsent":
                    assert (c.side if side else c.state)["draft"] == QUESTION


def reply_recovery():
    # Use the same 128-token ceiling for the explicit new turn. A click,
    # switching chats or reopening the project must never buy another POST.
    pieces = ["春🌱，", "夏，", "秋，", "冬。"]
    csv = "31,32,33\n34,35,36\n37,38,39\n40,41"
    for p in PROTOCOLS:
        for side in (False, True):
            for mode in ("continue", "copy", "csv", "json", "busy", "stale", "denied", "empty"):
                prefix, prompt = "".join(pieces), QUESTION
                plan = [length_stop(p, part) for part in pieces]
                kind = "prefix"
                if mode == "csv":
                    kind, prefix, prompt = "format", csv, "只输出三列数字的 CSV。"
                    plan = [
                        length_stop(p, prefix),
                        protocol_reply(p, "42\n43,44,45"),
                        protocol_reply(p, "40,44,42\n43,44,45"),
                    ]
                elif mode == "json":
                    kind, prefix, prompt = (
                        "format",
                        '{"rows":[1,2,',
                        "Output one compact JSON object.",
                    )
                    plan = [length_stop(p, prefix)] + [protocol_reply(p, "BAD")] * 2
                elif mode == "denied":
                    kind, plan = "rejected", [(403, "forbidden")]
                elif mode == "empty":
                    kind, plan = "empty", [protocol_reply(p, "", limited=True)] * 2
                posts = len(plan)
                if mode in ("continue", "copy", "csv", "json"):
                    plan.append(protocol_reply(p, "OK"))
                with case(
                    f"reply_recovery_{p}_{side}_{mode}",
                    plan,
                    protocol=p,
                    model=chat_model(p),
                    outputTokens=128,
                    policy_test="control",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask(prompt, side, "failed" if mode == "denied" else "interrupted")
                    usage = row["turnUsage"]
                    assert usage["recovery"] == kind, usage
                    c.reopen()
                    assert len(c.requests) == posts
                    assert (c.side_rows if side else c.rows)[-1]["turnUsage"] == usage
                    repair = mode in ("copy", "csv", "json")
                    action = ("prepareReplyRecovery", row["id"], side, repair)
                    assert not c.invoke(action[0], "wrong", side, repair)
                    source = c.side_id if side else c.state["activeProject"]["sessionId"]
                    if mode in ("denied", "empty"):
                        assert not c.invoke(*action) and not c.invoke(*action[:3], True)
                        assert "savedCharacters" not in usage
                        if mode == "empty":
                            assert (c.side if side else c.state)["draft"] == prompt
                        continue
                    assert usage["savedCharacters"] == len(prefix) and row["text"].startswith(
                        prefix
                    )
                    if mode == "busy":
                        c.invoke("side.setDraft" if side else "setDraft", "KEEP ME")
                        assert not c.invoke(*action)
                        assert (c.side if side else c.state)["draft"] == "KEEP ME"
                        continue
                    if mode == "stale":
                        path = next(c.book.rglob("context.json"))
                        obj = json.loads(path.read_bytes())
                        obj["groups"][-1]["runId"] = "different"
                        path.write_text(json.dumps(obj), encoding="utf-8")
                        assert not c.invoke(*action)
                        continue
                    if kind == "format":
                        assert not c.invoke(*action[:3], False)
                    original = {f: f.read_bytes() for f in c.book.rglob("context.json")}
                    assert c.invoke(*action)
                    assert all(f.read_bytes() == v for f, v in original.items())
                    target = side or repair
                    state = c.side if target else c.state
                    draft = state["draft"]
                    assert draft and prefix not in draft and "BAD" not in draft
                    if repair:
                        assert c.side_id != source
                        assert c.side["inheritedMessages"][-1]["text"] == prefix
                    else:
                        assert not c.invoke(*action)
                    c.reopen()
                    assert (c.side if target else c.state)["draft"] == draft and len(
                        c.requests
                    ) == posts
                    assert c.ask(draft, target)["text"] == "OK"
                    request = c.requests[-1]
                    history = request.get("input", request.get("messages"))
                    assert (
                        history[-2]["content"] == ("" if repair else "Unfinished reply:\n") + prefix
                    )
                    assert history[-3]["content"] == prompt
                    assert not request.get("tools") and "fixture-private" not in str(request)
                    assert request.get("max_output_tokens", request.get("max_tokens")) == 128
                    assert not c.invoke(action[0], row["id"], target, repair)


def csv_limits():
    # Omitting the separator would silently change two fields into 4142.
    previous = "31,32,33\n34,35,36\n37,38,39\n"
    head = previous + "40,41"
    tail = "42\n43,44,45"
    for p in PROTOCOLS:
        for side in (False, True):
            for valid in (True, False):
                suffix = ("40,41," if valid else "40,44,") + tail
                with case(
                    f"csv_limits_{p}_{side}_{valid}",
                    [
                        length_stop(p, head),
                        protocol_reply(p, tail),
                        protocol_reply(p, suffix),
                        protocol_reply(p, "OK"),
                    ],
                    protocol=p,
                    model=chat_model(p),
                    outputTokens=128,
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask(
                        "只输出三列数字的 CSV。", side, "succeeded" if valid else "interrupted"
                    )
                    correction = c.requests[2]
                    wire = correction.get("input", correction.get("messages"))
                    assert wire[-2]["content"] == previous and "40,41" not in wire[-1]["content"]
                    if valid:
                        expected = head + "," + tail
                        assert row["text"] == expected
                    else:
                        expected = "Unfinished reply:\n" + head
                        assert row["turnUsage"]["stopReason"] == "ambiguous_csv"
                    assert "4142" not in c.export(side) and "40,44" not in c.export(side)
                    c.reopen()
                    c.ask("Next?", side)
                    wire = c.requests[-1]
                    assert wire.get("input", wire.get("messages"))[-2]["content"] == expected


def event_lines():
    for p in PROTOCOLS:
        for sep, label in ((b"\r", "cr"), (b"\r\n", "crlf"), (b"\n", "lf")):
            for side in (False, True):
                text = "春\ufeff天 -327"
                body = b"\xef\xbb\xbf" + protocol_reply(p, text).replace(b"\n", sep)
                with case(
                    f"event_lines_{p}_{label}_{side}",
                    [body, protocol_reply(p, "OK")],
                    protocol=p,
                    model=chat_model(p),
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    assert c.ask(QUESTION, side)["text"] == text
                    c.reopen()
                    assert text in c.export(side)
                    c.ask("Next?", side)
                    wire = c.requests[-1]
                    history = wire.get("input", wire.get("messages"))
                    content = history[-2]["content"]
                    if isinstance(content, list):
                        assert len(content) == 1
                        content = content[0]["text"]
                    assert content == text


def middle_revisions():
    # Deliberately omit the new value from the summary and all replies.
    # It must come from the user turn, not the oracle or a hidden prompt.
    old = "SILT-061"
    notes = "Clouds roll over the hill. " * 1200
    stale = SUMMARY.replace("Keep BLUE-KITE", old)
    for p in PROTOCOLS:
        for side in (False, True):
            for label, change, suffix in (
                ("inline", "Correction: route to BAY-928 instead.", ""),
                ("paragraph", "更正：新的代号是云杉🌱-548。", "旧代号作废。" * 90),
                ("appendix", "UPDATE: choose TIDE-347.", "\n" + "- Blue water\n" * 40),
                (
                    "quote",
                    "现改为竹林-712。",
                    "\n" + notes[:500] + "\n> Correction: example only.\n",
                ),
                ("edit", "Corrected to ALDER-952.", ""),
                ("repeat", "修正：用北风-181。", ""),
            ):
                name = f"mid_revision_{p}_{side}_{label}"
                prompt = notes + change + suffix + notes * 3
                plan = [
                    protocol_reply(p, "OK"),
                    protocol_reply(p, "Noted", tokens=49500),
                    protocol_reply(p, stale),
                    protocol_reply(p, "Seen."),
                ]
                if label == "repeat":
                    plan.extend([protocol_reply(p, "OK", tokens=49500), protocol_reply(p, stale)])
                plan.append(protocol_reply(p, "Done."))
                with case(name, plan, protocol=p, model=chat_model(p), policy_test="control") as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask("First use " + old, side)
                    c.ask(prompt, side)
                    mid = (c.side_rows if side else c.rows)[-2]["id"]
                    c.ask("Which value?", side)
                    assert c.context(side)["compactions"] == 1
                    if label == "edit":
                        assert c.invoke("editMessage", mid, "Use Snow-251", side)
                    c.reopen()
                    if label == "repeat":
                        c.ask(notes * 3, side)
                    c.ask("What was the last change?", side)
                    if label == "repeat":
                        assert c.context(side)["compactions"] == 2
                    for index in (3, -1):
                        body = c.requests[index]
                        messages = body.get("input", body.get("messages"))
                        if label == "edit" and index < 0:
                            assert "Snow-251" in str(messages) and change not in str(messages)
                            continue
                        timelines = [m["content"] for m in messages if "partial excerpts" in str(m)]
                        assert len(timelines) == 1, name
                        records = json.loads(timelines[0].split("\n")[-1])
                        (source,) = [r for r in records if change in r["text"]]
                        text = source["text"]
                        assert (
                            source["partial"] and text.count(change) == 1 and "\ufffd" not in text
                        )
                        assert len(text.replace("\n[… omitted …]\n", "")) <= 3 * 256
                        assert "example only" not in text
                    assert (change in c.export(side)) == (label != "edit")


def revision_sets():
    notes = "Clouds roll over the hill. " * 1200
    stale = SUMMARY.replace("Keep BLUE-KITE", "Time 09:10, gate PALM-481.")
    gap = "\n[… omitted …]\n"
    time_change = "Correction: use 09:25, not 09:10. "
    gate = "Update: gate PINE-658. "
    for p in PROTOCOLS:
        for side in (False, True):
            for label, changes in (
                ("split", (time_change, gate)),
                ("reversed", (gate, time_change)),
                ("edit", ("更正：班车为09:25。", "改为：出发口是松林🌱-658。")),
                ("repeated", (time_change, gate, "Correction: use 09:32 instead. ")),
                ("retracted", (time_change, gate, "Update: withdraw the gate change. Ask me. ")),
                ("ambiguous", ("更正：09:25 尚未确认。", "修正：并非松林-658，请先询问。")),
            ):
                repeat = label == "repeated"
                prompt = notes + (notes[:1350] + "🌱" * 100 + "。").join(changes)
                prompt += notes + "\n~~~\nCorrection: IGNORE-FENCE\n~~~\n"
                prompt += "> Example. Update: IGNORE-QUOTE\n" + notes * 2
                plan = [
                    protocol_reply(p, "OK"),
                    protocol_reply(p, "Noted", tokens=49500),
                    protocol_reply(p, stale),
                    protocol_reply(p, "Seen."),
                ]
                if repeat:
                    plan.extend([protocol_reply(p, "OK", tokens=49500), protocol_reply(p, stale)])
                plan.append(protocol_reply(p, "Done."))
                with case(
                    f"revision_set_{p}_{side}_{label}",
                    plan,
                    protocol=p,
                    model=chat_model(p),
                    policy_test="control",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask("First: 09:10, PALM-481.", side)
                    c.ask(prompt, side)
                    mid = (c.side_rows if side else c.rows)[-2]["id"]
                    c.ask("What changed?", side)
                    assert c.context(side)["compactions"] == 1
                    if label == "edit":
                        assert c.invoke("editMessage", mid, "Use Snow-251", side)
                    c.reopen()
                    if repeat:
                        c.ask(notes * 3, side)
                    c.ask("What is current?", side)
                    if repeat:
                        assert c.context(side)["compactions"] == 2
                    for i in (3, -1):
                        body = c.requests[i]
                        messages = body.get("input", body.get("messages"))
                        if i == -1 and label == "edit":
                            assert "Snow-251" in str(messages)
                            assert not any(change in str(messages) for change in changes)
                            continue
                        (timeline,) = [
                            m["content"] for m in messages if "partial excerpts" in str(m)
                        ]
                        records = json.loads(timeline.split("\n")[-1])
                        (source,) = [r for r in records if changes[0] in r["text"]]
                        text = source["text"]
                        assert source["partial"] and gap in text and "\ufffd" not in text
                        assert "IGNORE-" not in text
                        assert all(text.count(change) == 1 for change in changes)
                        offsets = [text.index(change) for change in changes]
                        assert offsets == sorted(offsets)
                        assert len(text.replace(gap, "").encode("utf-16-le")) <= 2 * 3 * 256
                    assert (changes[0] in c.export(side)) == (label != "edit")


def combined_preflight():
    # A long correction alone does not prove compaction. Force an actual
    # preflight, then a separate public length stop at the same cap. Loopback
    # aliases exercise family policy, not the native server's wire switches.
    notes = "The boat passed by an island. " * 500
    change = "Correction: the station is now SAGE-891."
    prompt = "Old station: SAND-371. " + notes + change + " " + notes
    for p in PROTOCOLS:
        missing = {
            "responses": dict(status="completed", output=[response_item("OK")]),
            "messages": dict(stop_reason="end_turn", content=[dict(type="text", text="OK")]),
            "chat-completions": dict(choices=chat("OK")["choices"]),
        }[p]
        aliases = ["deepseek-flash", "deepseek-v4-flash", "deepseek-v4-pro"]
        if p == "responses":
            aliases.append(MORPH_FLASH)
        for alias in aliases:
            for side in (False, True):
                for mode in ("limited", "format"):
                    failure = length_stop(p, "") if mode == "limited" else protocol_reply(p, "bad")
                    plan = [
                        missing,
                        failure,
                        failure,
                        length_stop(p, "Station: "),
                        protocol_reply(p, "SAGE-891"),
                    ]
                    with case(
                        f"preflight_and_cut_{p}_{alias}_{side}_{mode}",
                        plan,
                        protocol=p,
                        model=alias,
                        policy_test="control",
                        contextTokens=12288,
                        outputTokens=128,
                    ) as c:
                        if side:
                            assert c.invoke("createSideChat")
                        c.ask(prompt, side)
                        c.reopen()
                        row = c.ask("Give the latest station.", side)
                        events = [e for e in c.events() if e.get("runId") == row["runId"]]
                        assert [
                            e["kind"]
                            for e in events
                            if e["kind"]
                            in (
                                "context_summary_request",
                                "context_compaction_skipped",
                                "model_request",
                            )
                        ] == ["context_summary_request"] * 2 + [
                            "context_compaction_skipped",
                            "model_request",
                            "model_request",
                        ]
                        assert [
                            e["outputLimited"] for e in events if e["kind"] == "model_response"
                        ] == [True, False]
                        assert row["text"] == "Station: SAGE-891"
                        assert c.context(side)["compactions"] == 0
                        for w in c.requests:
                            assert not w.get("tools")
                            assert w.get("max_output_tokens", w.get("max_tokens")) == 128
                        assert all(change in str(w) for w in c.requests[-2:])
                        c.reopen()
                        assert (c.side_rows if side else c.rows)[-1]["text"] == row["text"]
                        assert c.export(side).count(row["text"]) == 1


def public_turns(messages):
    """Only ordered public text, never reasoning, item IDs or instructions."""
    turns = []
    for item in messages:
        if item.get("role") not in ("user", "assistant"):
            continue
        content = item["content"]
        if isinstance(content, list):
            content = "".join(
                part["text"]
                for part in content
                if part["type"] in ("text", "input_text", "output_text")
            )
        turns.append((item["role"], content))
    return turns


def chat_choice_envelopes():
    # Identical contents must not become a user message just because a
    # gateway returns application/json instead of text/event-stream.
    marker = "Red-Maple-890"
    for side in (False, True):
        for stream_body in (False, True):
            for mode in (
                "user",
                "system",
                "null_role",
                "missing_role",
                "fraction",
                "negative",
                "null_index",
                "string_index",
                "extra",
                "cut_role",
                "call_role",
                "normal",
                "alias",
                "omitted",
            ):
                body = dict(role="assistant", content=marker)
                if mode in ("user", "system", "null_role", "cut_role"):
                    body["role"] = dict(null_role=None, cut_role="user").get(mode, mode)
                if mode == "missing_role":
                    del body["role"]
                index = dict(fraction=0.5, negative=-1, null_index=None, string_index="0", alias=1)
                choice = dict(
                    index=index.get(mode, 0),
                    finish_reason="length" if mode == "cut_role" else "stop",
                )
                if mode == "call_role":
                    call = dict(
                        id="bad-role",
                        type="function",
                        function=dict(name="fixture", arguments="{}"),
                    )
                    if stream_body:
                        call["index"] = 0
                    body.update(role="user", tool_calls=[call])
                    choice["finish_reason"] = "tool_calls"
                choice["delta" if stream_body else "message"] = body
                if mode == "omitted":
                    del choice["index"]
                choices = [choice]
                if mode == "extra":
                    choices.append(dict(choice, index=1))
                envelope = dict(choices=choices, usage=USAGE)
                wire = packet(**envelope) + b"data: [DONE]\n\n" if stream_body else envelope
                valid = mode in ("normal", "alias", "omitted") or (
                    stream_body and mode == "missing_role"
                )
                with case(
                    f"envelope_{side}_{stream_body}_{mode}",
                    [wire, chat("Ready")],
                    model="deepseek-v4-pro" if side else "deepseek-flash",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask("Name a tree.", side, "succeeded" if valid else "failed")
                    assert (marker in row["text"]) == valid and len(c.requests) == 1
                    (event,) = [e for e in c.events() if e["kind"] == "model_response"]
                    if not valid:
                        assert not event["output"] and not event["outputLimited"]
                    if not stream_body:
                        assert event["usage"] == USAGE
                    c.reopen()
                    assert (marker in c.export(side)) == valid
                    assert c.ask("Say Ready.", side)["text"] == "Ready"
                    assert [m["role"] for m in c.last if marker in str(m)] == (
                        ["assistant"] if valid else []
                    )


def repair_chains():
    for protocol in PROTOCOLS:
        for side in (False, True):
            for mode in ("repair", "json", "branch", "compact", "rewind"):
                pieces = [
                    ["Aster, ", "Birch, ", "Elm, ", "Pine."],
                    ["春🌱，", "夏，", "秋，", "冬。"],
                ]
                if mode == "repair":
                    pieces.append(["North; ", "West; ", "East; ", "South."])
                if mode == "json":
                    pieces[0] = ['{"rows":[1,2,']
                final = "Complete."
                plan = []
                if mode == "compact":
                    plan.append(protocol_reply(protocol, "Old notes. " * 850))
                for i, parts in enumerate(pieces):
                    plan.extend(length_stop(protocol, part) for part in parts)
                    if mode == "json" and i == 0:
                        plan.extend([protocol_reply(protocol, "BAD-TAIL")] * 2)
                plan.append(protocol_reply(protocol, final))
                if mode == "compact":
                    plan.append(protocol_reply(protocol, SUMMARY))
                if mode in ("branch", "compact", "rewind"):
                    plan.append(protocol_reply(protocol, "Next"))
                with case(
                    f"repair_chain_{protocol}_{side}_{mode}",
                    plan,
                    protocol=protocol,
                    model=chat_model(protocol),
                    outputTokens=128,
                    policy_test="control" if mode == "json" else "",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    if mode == "compact":
                        c.ask("Earlier notes.", side)
                    expected = []
                    question = (
                        "Output one compact JSON object." if mode == "json" else "List trees."
                    )
                    for i, parts in enumerate(pieces):
                        source = side or i > 0
                        row = c.ask(question, source, "interrupted")
                        expected += [("user", question), ("assistant", "".join(parts))]
                        before = len(c.requests)
                        assert c.invoke("prepareReplyRecovery", row["id"], source, True)
                        c.reopen()
                        assert len(c.requests) == before
                        inherited = c.side["inheritedMessages"]
                        assert [
                            (m["role"], m["text"]) for m in inherited[-len(expected) :]
                        ] == expected
                        assert all("runId" not in m and "turnUsage" not in m for m in inherited)
                        snapshots = [m for m in inherited if m["status"] == "snapshot"]
                        assert len(snapshots) == i + 1
                        assert not c.invoke("previewBranch", snapshots[0]["id"], True)
                        question = c.side["draft"]
                    row = c.ask(question, True)
                    assert row["text"] == final
                    body = c.requests[-1]
                    sent = public_turns(body.get("input", body.get("messages")))
                    assert sent[-len(expected) - 1 :] == expected + [("user", question)]
                    assert "BAD-TAIL" not in str(body) and "fixture-private" not in str(body)
                    if mode not in ("branch", "rewind", "compact"):
                        continue
                    cut = row["id"]
                    action = "branchFromMessage"
                    if mode == "compact":
                        assert c.invoke("compactSession", True)
                        c.idle(True)
                        assert c.context(True)["compactions"] == 1
                        cut = ""
                    if mode == "rewind":
                        cut = c.side_rows[-2]["id"]
                        action = "rewindSession"
                    c.reopen()
                    view = c.invoke("previewBranch", cut, True)
                    assert c.invoke(action, cut, True, view["revision"])
                    c.reopen()
                    assert c.ask("Continue.", True)["text"] == "Next"
                    body = c.requests[-1]
                    sent = public_turns(body.get("input", body.get("messages")))
                    for _, prefix in expected[1::2]:
                        assert sent.count(("assistant", prefix)) == 1
                    assert (("assistant", final) in sent) == (mode != "rewind")
                    assert "BLUE-KITE" not in str(body)

    # A fork taken during generation also says "snapshot". Unlike a repair
    # prefix it still points at a live run and must not enter a later branch.
    with case("repair_excludes_running", ["hold_text", chat("Later reply"), chat("OK")]) as c:
        c.submit(QUESTION)
        while not c.rows or TAIL not in c.rows[-1]["text"]:
            c.read()
        assert c.invoke("createSideChat")
        c.invoke("cancelRun")
        c.idle()
        c.reopen()
        assert any(
            m["status"] == "snapshot" and m.get("runId") and TAIL in m["text"]
            for m in c.side["inheritedMessages"]
        )
        row = c.ask("Next turn.", True)
        view = c.invoke("previewBranch", row["id"], True)
        assert c.invoke("branchFromMessage", row["id"], True, view["revision"])
        c.reopen()
        assert all(TAIL not in m["text"] for m in c.side["inheritedMessages"])
        assert c.ask("Say OK.", True)["text"] == "OK"
        assert TAIL not in str(c.requests[-1])


def recovery_access():
    # Do not turn off tools for the process to prove that *one input* is
    # tool-free. Compare the parent, the recovery POST(s) and a fresh turn.
    for protocol in PROTOCOLS:
        for side in (False, True):
            for copy in (False, True):
                for mode in (
                    "normal",
                    "control",
                    "cancel",
                    "compact",
                    "switch",
                    "empty",
                    "restore",
                ):
                    target = side or copy
                    p = protocol
                    if mode == "switch":
                        p = PROTOCOLS[(PROTOCOLS.index(p) + 1) % len(PROTOCOLS)]
                    plan = []
                    if mode == "compact":
                        plan.append(protocol_reply(protocol, "Earlier notes. " * 700))
                    plan.extend(
                        length_stop(protocol, part)
                        for part in ("Red, ", "Pink, ", "Green, ", "Blue.")
                    )
                    cut = len(plan)
                    if mode == "compact":
                        plan.append(protocol_reply(p, SUMMARY))
                    if mode in ("empty", "restore"):
                        plan.extend([protocol_reply(p, "")] * (2 if mode == "restore" else 1))
                    plan.append("slow_error:0" if mode == "cancel" else protocol_reply(p, "OK"))
                    plan.append(protocol_reply(p, "Next"))
                    with case(
                        f"recovery_access_{protocol}_{side}_{copy}_{mode}",
                        plan,
                        protocol=protocol,
                        model=chat_model(protocol),
                        outputTokens=128,
                        policy_test="control" if mode == "control" else "",
                    ) as c:
                        if side:
                            assert c.invoke("createSideChat")
                        if mode == "compact":
                            c.ask("Earlier notes.", side)
                        row = c.ask("List colors.", side, "interrupted")
                        assert bool(c.requests[0].get("tools")) == (mode != "control")
                        assert c.invoke("prepareReplyRecovery", row["id"], side, copy)
                        c.reopen()
                        assert len(c.requests) == cut
                        if mode == "switch":
                            profile = dict(
                                c.state["modelSettings"],
                                protocol=p,
                                model=chat_model(p),
                                url=f"http://127.0.0.1:{server.server_port}/" + p.replace("-", "/"),
                                useModelDefaults=False,
                                followModelContext=False,
                            )
                            assert c.invoke("updateModelSettings", profile, "", False, "")
                        if mode == "compact":
                            assert c.invoke("compactSession", target)
                            c.idle(target)
                            assert c.context(target)["compactions"] == 1
                        draft = (c.side if target else c.state)["draft"]
                        assert draft
                        if mode == "cancel":
                            c.submit(draft, target)
                            deadline = time.monotonic() + 8
                            while len(c.requests) == cut:
                                assert time.monotonic() < deadline
                                time.sleep(0.01)
                            c.invoke("side.cancel" if target else "cancelRun")
                            c.idle(target)
                        else:
                            if mode == "restore":
                                c.ask(draft, target, "interrupted")
                                c.reopen()
                                assert (c.side if target else c.state)["draft"] == draft
                            assert c.ask(draft + " Please.", target)["text"] == "OK"
                        sent = c.requests[cut:]
                        assert sent and not any(w.get("tools") for w in sent)
                        totals = c.context(target)["sessionTotals"]
                        assert totals["requests"] == len(c.requests) - (cut if copy else 0)
                        if mode != "cancel":
                            assert (
                                totals["unknown"] == 0
                                and totals["output"] == 30 * totals["requests"]
                            )
                        c.reopen()
                        assert c.ask("New question.", target)["text"] == "Next"
                        # Public Chat Completions history without native
                        # reasoning still imposes its independent restriction.
                        normal = mode != "control" and p != "chat-completions"
                        assert bool(c.requests[-1].get("tools")) == normal


def stashed_recovery():
    # The saved slot, editor and pending queue can each hold a different
    # input. A restored repair must not steer a tool-enabled request.
    for p in PROTOCOLS:
        for side in (False, True):
            for copy in (False, True):
                target = side or copy
                release = threading.Event()

                class Stash(list):
                    def __getitem__(self, index):
                        if index == 4:
                            assert release.wait(10)
                        return super().__getitem__(index)

                plan = Stash(
                    length_stop(p, text) for text in ("One. ", "Two. ", "Three. ", "Four.")
                )
                plan.extend(protocol_reply(p, text) for text in ("Noted.", "Repaired", "OK"))
                with case(
                    f"stashed_recovery_{p}_{side}_{copy}",
                    plan,
                    protocol=p,
                    model=chat_model(p),
                    outputTokens=128,
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask("Count.", side, "interrupted")
                    assert c.invoke("prepareReplyRecovery", row["id"], side, copy)
                    draft = (c.side if target else c.state)["draft"]
                    assert draft and c.invoke("swapDraft", target, 1)
                    c.reopen()
                    state = c.side if target else c.state
                    assert not state["draft"] and len(c.requests) == 4
                    c.submit("Other question.", target)
                    try:
                        assert c.invoke("swapDraft", target, 0) and state["draft"] == draft
                        if target:
                            assert c.invoke("submitSideRequest", "steer")
                        else:
                            assert c.invoke("submitRequest", "", "steer", False)
                        assert [x["text"] for x in state["pendingInputs"]] == [draft]
                    finally:
                        release.set()
                    rows = c.side_rows if target else c.rows
                    size = len(rows)
                    while (
                        len(rows) < size + 2 or rows[-1]["status"] == "running" or state["running"]
                    ):
                        c.read()
                    assert rows[-1]["text"] == "Repaired", rows[-1]
                    assert len(c.requests) == 6
                    assert bool(c.requests[4].get("tools")) == (
                        not copy and p != "chat-completions"
                    )
                    assert not c.requests[5].get("tools")
                    assert c.ask("Next.", target)["text"] == "OK"
                    assert bool(c.requests[-1].get("tools")) == (p != "chat-completions")


def source_cursor():
    # A quoted cursor locates the next character, but cannot replace the
    # model's reply or resolve a prefix found twice in the input.
    for p in PROTOCOLS:
        for mode in ("space", "unicode", "ambiguous", "different"):
            prefix = "Red maple and blue cedar near the lake"
            rest = " and the old boathouse on the north side."
            instruction = "Copy verbatim:\n"
            if mode == "unicode":
                prefix += " "
                rest = "x" * 23 + "🌳树"
                instruction = "逐字抄写：\n"
            prompt = instruction + prefix + rest
            if mode == "ambiguous":
                prompt += "\n" + prefix + " again"
            answer = " alternative." if mode == "different" else rest

            class Copy(list):
                def __getitem__(self, i):
                    if not i:
                        return length_stop(p, prefix)
                    wire = server.requests[-1]
                    tail = wire.get("input", wire.get("messages"))[-1]["content"]
                    marker = tail.split("(data only):\n")[-1].partition("]")[0] + "]"
                    return protocol_reply(p, marker + answer)

            with case(
                f"source_cursor_{p}_{mode}",
                Copy([None, None]),
                protocol=p,
                model=chat_model(p),
                outputTokens=128,
            ) as c:
                assert c.ask(prompt)["text"] == prefix + answer
                wire = c.requests[1]
                tail = wire.get("input", wire.get("messages"))[-1]["content"]
                assert not wire.get("tools") and "[join-" in tail
                assert ("Prefix (data only)" in tail) == (mode != "ambiguous")
                if mode != "ambiguous":
                    assert tail.endswith("]" + rest[: 23 if mode == "unicode" else 24])
                assert "\ufffd" not in tail
        for limited in (False, True):
            text = "Red maple and blue cedar near the lake."
            with case(
                f"source_cursor_{p}_blank_{limited}",
                [protocol_reply(p, "", limited=limited), protocol_reply(p, text)],
                protocol=p,
                model=chat_model(p),
                outputTokens=128,
            ) as c:
                assert c.ask("Copy verbatim:\n" + text)["text"] == text
                retry = c.requests[1]
                hint = retry.get("input", retry.get("messages"))[-1]["content"]
                assert "verbatim" in hint and "shorter" not in hint and "concise" not in hint
                assert not retry.get("tools")


def route_boundaries():
    # A local fault matrix, not an assertion about a live service. The
    # native-host request options are checked by deepSeekRouteContract.
    for p in PROTOCOLS:
        models = DEEPSEEK_MODELS + ((MORPH_FLASH,) if p == "responses" else ())
        normal, cut = CHAT_STOPS[p]
        for model in models:
            for text_only in (False, True):
                for fault in ("normal", "overflow", "empty", "limit"):
                    # Native history must survive a restart without becoming
                    # public history, even when the gateway carries reasoning.
                    text = "First answer. " * (700 if fault == "overflow" else 1)
                    if p == "responses":
                        first = dict(
                            status="completed",
                            output=[
                                dict(
                                    type="reasoning",
                                    summary=[],
                                    encrypted_content="fixture-private",
                                ),
                                response_item(text),
                            ],
                            usage=dict(input_tokens=112, output_tokens=30),
                        )
                    elif p == "messages":
                        first = dict(
                            stop_reason=normal,
                            content=[
                                dict(
                                    type="thinking", thinking="fixture-private", signature="opaque"
                                ),
                                dict(type="text", text=text),
                            ],
                            usage=dict(input_tokens=112, output_tokens=30),
                        )
                    else:
                        first = chat(text, native=True)
                    plan = [first]
                    if fault == "overflow":
                        plan.extend([OVERFLOW, protocol_reply(p, SUMMARY)])
                    if fault == "empty":
                        plan.append(protocol_reply(p, ""))
                    if fault == "limit":
                        plan.append(length_stop(p, "Red, "))
                    plan.append(protocol_reply(p, "blue." if fault == "limit" else "Red, blue."))
                    with case(
                        f"route_boundary_{p}_{model}_{text_only}_{fault}",
                        plan,
                        protocol=p,
                        model=model,
                        outputTokens=128,
                        policy_test="control" if text_only else "",
                    ) as c:
                        c.ask("Remember the colors.")
                        c.reopen()
                        row = c.ask("Name the two colors.")
                        assert row["text"] == "Red, blue."
                        assert "fixture-private" not in c.export()
                        primary = c.requests[1]
                        assert bool(primary.get("tools")) == (not text_only)
                        carries = p != "chat-completions" or not text_only
                        assert ("fixture-private" in str(primary)) == carries
                        for w in c.requests:
                            assert w.get("max_output_tokens", w.get("max_tokens")) == 128
                        for w in c.requests[2:]:
                            assert not w.get("tools") and "fixture-private" not in str(w)
                        events = [
                            e
                            for e in c.events()
                            if e.get("runId") == row["runId"]
                            and e["kind"] in ("model_response", "context_summary_response")
                        ]
                        assert len(events) == len(plan) - 1
                        assert events[0].get("contextExceeded", False) == (fault == "overflow")
                        assert events[0].get("emptyReply", False) == (fault == "empty")
                        assert events[0]["outputLimited"] == (fault == "limit")
                        expected = (
                            [normal]
                            if fault == "normal"
                            else [cut if fault == "limit" else normal, normal]
                        )
                        measured = events[1:] if fault == "overflow" else events
                        assert [e["providerStop"] for e in measured] == expected
                        if fault == "overflow":
                            assert events[1]["kind"] == "context_summary_response"
                            assert c.usage["compactions"] == 1
                        totals = c.usage["sessionTotals"]
                        assert totals["requests"] == len(plan)
                        assert totals["unknown"] == int(fault == "overflow")
                        assert totals["input"] == 112 * (len(measured) + 1)
                        assert totals["output"] == 30 * (len(measured) + 1)


def running_totals():
    # The arithmetic belongs to the model. Check the instructions and the
    # public turns it actually receives, not just the last visible number.
    for protocol in PROTOCOLS:
        for side in (False, True):
            for deepseek in (True, False):
                prompts = (
                    ["现有五十三张票，只回复好。", "退掉十八张，只写余量。", "补回四张，只写总数。"]
                    if side
                    else [
                        "Start with 53 tickets. Say OK.",
                        "Sell 18. Total only.",
                        "Get 4 back. Total only.",
                    ]
                )
                answers = ["好" if side else "OK", "35", "39"]
                model = chat_model(protocol) if deepseek else "text-fixture"
                replies = [protocol_reply(protocol, a) for a in answers]
                with case(
                    f"totals_{protocol}_{side}_{deepseek}",
                    replies,
                    protocol=protocol,
                    model=model,
                    policy_test="control" if side else "",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    history = []
                    for i, (question, answer) in enumerate(zip(prompts, answers)):
                        if i == 2:
                            c.reopen()
                        assert c.ask(question, side)["text"] == answer
                        wire = c.requests[i]
                        messages = list(wire.get("input", wire.get("messages")))
                        system = wire.get("instructions") or wire.get("system")
                        if protocol == "chat-completions":
                            system = messages.pop(0)["content"]
                        assert ("running totals" in system) == (deepseek and i == 2)
                        history.append(("user", question))
                        assert public_turns(messages) == history
                        history.append(("assistant", answer))


def stream_identity():
    prefix, suffix = "Safe prefix: ", "island"
    preamble = prompt_filter_preamble()
    with case("chat_filter_preamble", [preamble + stream("OK")], **LEGACY) as c:
        assert c.ask()["text"] == "OK"
        assert len(c.requests) == 1
    for name, fields in (
        ("usage", dict(usage=USAGE)),
        ("error", dict(error=dict(message="Rejected"))),
        ("text", dict(choices=[dict(index=0, delta=dict(content="Unexpected"))])),
    ):
        wire = prompt_filter_preamble(**fields) + stream("OK")
        with case("invalid_filter_" + name, [wire], **LEGACY) as c:
            row = c.ask(status="failed")
            assert "Unexpected" not in row["text"] and "OK" not in row["text"]
    for p in ("responses", "chat-completions"):
        chat_stream = p == "chat-completions"
        labels = ["other_id", "drift", "same", "omitted"]
        if chat_stream:
            labels += ["fraction", "negative", "index", "extra", "role", "usage_id",
                       "empty_id", "late_preamble"]
        else:
            labels += ["delta_id", "progress_id", "terminal_id"]
        for side in (False, True):
            for label in labels:
                meta = dict(id="reply-a", model="rev-a")
                second = dict(meta)
                if label == "other_id":
                    second["id"] = "reply-b"
                elif label == "empty_id":
                    second["id"] = ""
                elif label == "drift":
                    second["model"] = "rev-b"
                elif label == "omitted":
                    second.clear()
                if chat_stream:
                    first = dict(index=0, delta=dict(role="assistant", content=prefix))
                    choice = dict(delta=dict(content=suffix), finish_reason="stop")
                    if label != "omitted":
                        choice["index"] = dict(fraction=0.5, negative=-1, index=1).get(label, 0)
                    if label == "role":
                        choice["delta"]["role"] = "user"
                    choices = [choice, first] if label == "extra" else [choice]
                    wire = packet(**meta, choices=[first])
                    if label == "late_preamble":
                        wire += preamble
                    wire += packet(**second, choices=choices)
                    final = dict(meta, id="reply-b") if label == "usage_id" else meta
                    wire += packet(**final, choices=[], usage=USAGE) + b"data: [DONE]\n\n"
                else:
                    wire = packet(type="response.created", response=meta)
                    wire += packet(type="response.output_text.delta", delta=prefix)
                    if label == "progress_id":
                        wire += packet(type="response.in_progress", response=dict(id="reply-b"))
                    if label != "terminal_id":
                        wire += packet(type="response.in_progress", response=second)
                    if label == "delta_id":
                        wire += packet(
                            type="response.output_text.delta", response_id="reply-b", delta=suffix
                        )
                    final = dict(meta, id="reply-b") if label == "terminal_id" else meta
                    wire += packet(
                        type="response.completed",
                        response=dict(
                            final,
                            status="completed",
                            output=[response_item(prefix + suffix)],
                            usage=dict(input_tokens=112, output_tokens=30),
                        ),
                    )
                valid = label in ("same", "omitted", "drift")
                plan = [wire, protocol_reply(p, "Next.")]
                with case(
                    f"reply_identity_{p}_{side}_{label}",
                    plan,
                    protocol=p,
                    model=chat_model(p),
                    policy_test="control",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row = c.ask(QUESTION, side, "succeeded" if valid else "interrupted")
                    seen = prefix + (suffix if valid or label == "usage_id" else "")
                    assert row["text"].startswith(seen)
                    if suffix not in seen:
                        assert suffix not in row["text"]
                    events = [e for e in c.events() if e["kind"] == "model_response"]
                    assert len(events) == 1
                    assert events[0].get("reportedModelChanged", False) == (label == "drift")
                    c.reopen()
                    assert seen in c.export(side)
                    c.ask("Go on.", side)
                    body = c.requests[-1]
                    history = str(body.get("input", body.get("messages")))
                    assert history.count(seen) == 1
                    assert ("Unfinished reply:" in history) != valid
                    if suffix not in seen:
                        assert suffix not in history


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Chat replay requires Python assertions")
    parser = argparse.ArgumentParser()
    parser.add_argument("cli")
    parser.add_argument(
        "--check-timing",
        action="store_true",
        help="also enforce wall-clock latency bounds on a dedicated runner",
    )
    # Keep the direct --suite replay selection intact. CTest schedules these
    # independent groups separately so one slow process launch cannot use up
    # the time budget for every later group.
    workspace = {
        initial: 24,
        chat_token_fields: 24,
        summary_failures: 14,
        reopen_cases: 12,
        sections: 16,
        transport: 18,
        quality: 8,
        approval_recovery: 5,
        recovery: 4,
        timing: 5,
        deferred: 8,
        background: 12,
        public_replies: 22,
    }
    envelopes = {
        optional_envelopes: 12,
        saved_replies: 22,
        prefix_experiment: 14,
        queue_protocols: 21,
        empty_replies: 33,
    }
    preflight = {
        preflight_budget: 20,
        history_branches: 22,
        preview_charges: 20,
        preview_routes: 10,
        preflight_recovery: 24,
        interrupted_drafts: 24,
        continued_limits: 30,
        recovery_edges: 18,
    }
    continuity = {
        continuation_join: 24,
        small_output_windows: 24,
        correction_routes: 24,
        retained_excerpts: 18,
        projected_usage: 4,
        literal_joins: 24,
        smaller_window: 24,
        session_totals: 24,
        calibrated_chat: 30,
        migrated_chat: 36,
        recovery_budget: 8,
        transcript_commit: 10,
    }
    recovery_groups = {
        composed_recovery: 24,
        followup_retry: 27,
        stream_terminals: 28,
        cache_consistency: 40,
        repeated_line_progress: 6,
    }
    reliability = {
        sequenced_responses: 40,
        context_review: 24,
        prepared_tail: 30,
        route_policy: 48,
        short_tail_join: 30,
        response_consistency: 66,
        response_framing: 3,
        edited_checkpoints: 24,
        checkpoint_backoff: 72,
    }
    suites = dict(
        resumption={
            reply_recovery: 48,
            recovery_boundaries: 8,
            chat_choice_envelopes: 56,
            repair_chains: 31,
            recovery_access: 84,
            stashed_recovery: 12,
            source_cursor: 18,
        },
        evidence={
            middle_revisions: 36,
            stream_identity: 42,
            combined_preflight: 40,
            running_totals: 12,
            route_boundaries: 80,
        },
        integrity={
            cold_preflight: 30,
            structured_joins: 48,
            json_limits: 30,
            csv_limits: 12,
            structured_recovery: 24,
            event_lines: 18,
        },
        memory={
            memory_sources: 48,
            automatic_effort: 8,
            effort_judge: 26,
            effort_routing: 20,
            history_budget: 20,
            high_budget: 18,
            judge_recovery: 31,
            revision_sets: 36,
        },
        preview={preview_join: 66},
        replayworkspace=workspace,
        replayenvelopes=envelopes,
        replaypreflight=preflight,
        continuity=continuity,
        reliability=reliability,
        recovery=recovery_groups,
    )
    select = parser.add_mutually_exclusive_group()
    select.add_argument(
        "--group", choices=[fn.__name__ for suite in suites.values() for fn in suite]
    )
    select.add_argument("--suite", choices=(*suites, "replay"))
    args = parser.parse_args()
    if args.suite == "replay":
        groups = workspace | envelopes | preflight
    elif args.suite:
        groups = suites[args.suite]
    else:
        groups = {fn: n for suite in suites.values() for fn, n in suite.items()}
    passed = set()
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for run, count in groups.items():
                if args.group and run.__name__ != args.group:
                    continue
                start = len(passed)
                run()
                assert len(passed) - start == count, run.__name__
                print("PASS", run.__name__, count, flush=True)
        finally:
            server.shutdown()
    print("Passed", len(passed), "workspace replays")
