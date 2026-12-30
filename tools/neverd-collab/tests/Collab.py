#!/usr/bin/env python3
"""Black-box v1 tests. Only loopback and disposable identities; no HF account."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from http.client import HTTPConnection
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
import threading
import time
import unittest

SERVER = Path(sys.argv[1]).resolve()
HARNESS = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else None


class BoardFixture(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.data = self.root / "server"
        self.volume = self.root / "volume"
        self.volume.mkdir()
        self.env = {
            k: v
            for k, v in os.environ.items()
            if not k.startswith("NEVERD_COLLAB_") and k != "SPACE_ID"
        }
        self.init = [
            SERVER,
            "init",
            "--data-dir",
            self.data,
            "--person",
            "alice",
            "--person",
            "bob",
            "--agent",
            "ci:alice",
            "--agent",
            "docs:bob",
            "--agent",
            "qa:alice",
            "--channel",
            "build",
            "--channel",
            "other",
        ]
        subprocess.run(self.init, check=True, capture_output=True, env=self.env)
        self.tokens = {p.stem: p.read_text() for p in self.data.glob("*.token")}
        config = self.data / "accounts.json"
        grants = json.loads(config.read_text())
        grants[1]["channels"] = ["build"]
        grants[3]["channels"] = ["build"]
        config.write_text(json.dumps(grants))
        self.addCleanup(self.stop)
        self.start()

    def serve(self):
        return [SERVER, "serve", "--data-dir", self.data, "--listen", "127.0.0.1:0"]

    def start(self):
        self.proc = subprocess.Popen(
            self.serve(), stdout=subprocess.PIPE, env=self.env, text=True
        )
        line = self.proc.stdout.readline()
        self.assertIn("listening on 127.0.0.1:", line)
        self.port = int(line.strip().rsplit(":", 1)[1])
        self.url = f"http://127.0.0.1:{self.port}"

    def stop(self):
        if not self.proc:
            return
        self.proc.terminate()
        code = self.proc.wait(timeout=15)
        self.proc.stdout.close()
        self.proc = None
        if os.name != "nt":
            self.assertEqual(code, 0)

    def call(
        self,
        who="alice",
        channel="build",
        query="",
        post=None,
        key=None,
        expected=200,
        board=None,
        resource="messages",
    ):
        headers = {"Authorization": "Bearer " + self.tokens.get(who, "")}
        if board:
            headers["If-Match"] = '"' + board + '"'
        if key is not None:
            headers["Idempotency-Key"] = str(key)
        if post is not None:
            headers["Content-Type"] = "application/json"
        conn = HTTPConnection("127.0.0.1", self.port, timeout=20)
        try:
            path = f"/v1/channels/{channel}/{resource}" + query
            conn.request(
                "GET" if post is None else "POST",
                path,
                None if post is None else json.dumps(post).encode(),
                headers,
            )
            response = conn.getresponse()
            data = response.read()
            if isinstance(expected, tuple):
                self.assertIn(response.status, expected)
                return response.status
            self.assertEqual(response.status, expected, (response.status, data[:150]))
            return (
                json.loads(data)
                if response.getheader("Content-Type") == "application/json"
                else None
            )
        finally:
            conn.close()


class Collab(BoardFixture):
    def test_permissions_and_input(self):
        self.assertNotEqual(
            subprocess.run(self.init, env=self.env, capture_output=True).returncode, 0
        )
        self.assertNotEqual(
            subprocess.run(
                self.serve(), env=self.env, capture_output=True, timeout=10
            ).returncode,
            0,
        )
        self.call("unknown", expected=401)
        self.call("bob", "other", expected=404)
        self.call("bob", "other", post=dict(body="hidden"), key=1, expected=404)
        self.call(post=dict(body="missing key"), expected=400)
        self.call(post=dict(body="x", sender="bob"), key=1, expected=422)
        self.call(post=dict(body="好" * 3000), key=1, expected=400)
        self.call(post=dict(body="q", kind="question"), key=1, expected=403)
        self.call(post=dict(body="reply", reply_to=123), key=1, expected=400)
        self.call(post=dict(body="x"), key=1, expected=409, board="other")
        self.call(query="?before=1&after=2", expected=400)
        self.call(query="?wait=1", expected=400)
        self.assertEqual(self.call()["messages"], [])

    def test_only_a_live_reciprocal_listener_meets_the_peer(self):
        self.assertNotIn("peer_listening", self.call())
        self.assertFalse(self.call("ci", query="?peer=qa")["peer_listening"])
        self.call("ci", query="?after=0&wait=1&await_peer=true", expected=400)
        self.call("ci", query="?peer=qa&after=0&await_peer=true", expected=400)
        self.call("ci", query="?peer=qa&accepting=false", expected=400)
        with ThreadPoolExecutor(max_workers=2) as pool:
            check = "?peer=qa&after=0&wait=8&await_peer=true"
            a = pool.submit(self.call, "ci", query=check)
            end = time.monotonic() + 5
            while not self.call("qa", query="?peer=ci")["peer_listening"]:
                self.assertLess(time.monotonic(), end)
                time.sleep(0.02)
            for who, channel, peer in (
                ("docs", "build", "ci"),
                ("qa", "other", "ci"),
                ("qa", "build", "docs"),
            ):
                self.assertFalse(
                    self.call(who, channel, query=f"?peer={peer}")["peer_listening"]
                )
            # Reading history or waiting only for a free result is not readiness.
            self.call("qa", query="?peer=ci&after=0&wait=1&accepting=false")
            self.assertFalse(a.done())
            b = self.call("qa", query="?peer=ci&after=0&wait=3&await_peer=true")
            for response in (a.result(timeout=3), b):
                self.assertTrue(response["peer_listening"])
                self.assertEqual(response["next_cursor"], 0)
                self.assertFalse(response["messages"])
        self.assertFalse(self.call("qa", query="?peer=ci")["peer_listening"])
        self.assertFalse(self.call("ci", query="?peer=qa")["peer_listening"])

    def test_peer_poll_survives_unrelated_channel_activity(self):
        board = self.call()["board"]
        with ThreadPoolExecutor() as pool:
            pending = pool.submit(self.call, "docs", query="?peer=ci&after=0&wait=10")
            end = time.monotonic() + 5
            while not self.call("ci", query="?peer=docs")["peer_listening"]:
                self.assertLess(time.monotonic(), end)
                time.sleep(0.02)
            self.call("alice", post=dict(body="Note"), key="note", expected=201)
            task = dict(body="Review", dispatch="task", recipient="qa")
            self.call("ci", post=task, key="other", board=board, expected=201)
            self.call("qa", resource="claims", post=dict(id=2, peer="ci"), board=board)
            delivery = self.call(
                "ci",
                post=task | dict(recipient="docs"),
                key="mine",
                board=board,
                expected=201,
            )
            # One peer request should suffice. The manual inbox still gets
            # the human post and both agent tasks, never a claim event.
            self.assertEqual(pending.result(timeout=3)["messages"], [delivery])
        self.assertEqual(len(self.call()["messages"]), 3)

    def test_track_claims_without_consuming_deliveries(self):
        board = self.call()["board"]
        for suffix in (
            "",
            "0",
            "-1",
            "1,,2",
            "1,1",
            "1.1",
            "9" * 21,
            ",".join(map(str, range(1, 34))),
        ):
            self.call("ci", query=f"?peer=qa&after=0&tracking={suffix}", expected=400)
        self.call("ci", query="?peer=qa&tracking=1", expected=400)
        self.call("ci", query="?after=0&tracking=1", expected=400)
        task = dict(body="Review", dispatch="task", recipient="qa")
        for key in ("first", "second"):
            self.call("ci", post=task, key=key, board=board, expected=201)
        query = "?peer=qa&after=2&tracking=1,2"
        self.assertEqual(self.call("ci", query=query)["claimed"], [])
        with ThreadPoolExecutor() as pool:
            watch = pool.submit(self.call, "ci", query=query + "&wait=8")
            end = time.monotonic() + 5
            while not self.call("qa", query="?peer=ci")["peer_listening"]:
                self.assertLess(time.monotonic(), end)
                time.sleep(0.02)
            self.call("qa", resource="claims", post=dict(id=2, peer="ci"), board=board)
            page = watch.result(timeout=3)
        self.assertEqual(page["claimed"], [2])
        self.assertEqual((page["messages"], page["next_cursor"]), ([], 2))
        for sender, channel, peer in (
            ("ci", "other", "qa"),
            ("ci", "build", "docs"),
            ("docs", "build", "qa"),
        ):
            self.assertEqual(
                self.call(sender, channel, query=f"?peer={peer}&after=0&tracking=2")[
                    "claimed"
                ],
                [],
            )
        self.stop()
        self.start()
        self.assertEqual(self.call("ci", query=query)["claimed"], [2])
        self.assertNotIn("claimed", self.call()["messages"][1])

    def test_addressed_agent_delivery(self):
        board = self.call()["board"]
        task = dict(body="Review the wording", dispatch="task", recipient="docs")
        for actor, peer in (
            ("alice", "ci"),
            ("ci", "alice"),
            ("ci", "ci"),
            ("ci", "missing"),
        ):
            self.call(actor, query=f"?peer={peer}", expected=403)
            self.call(
                actor,
                post=task | dict(recipient=peer),
                key="q",
                board=board,
                expected=403,
            )
        self.call(
            "ci", channel="other", post=task, key="cross", board=board, expected=403
        )
        self.call("docs", query="?peer=ci&tasks=true", expected=400)
        self.call("docs", query="?peer=ci&before=4", expected=400)
        self.call("ci", post=task, key="task", expected=409)
        self.call(
            "ci", post=task | dict(kind="question"), key="x", board=board, expected=400
        )
        self.call(
            "ci",
            post=task | dict(dispatch="result"),
            key="x",
            board=board,
            expected=400,
        )
        self.call(
            "ci", post=task | dict(dispatch=""), key="x", board=board, expected=400
        )
        first = self.call("ci", post=task, key="old", board=board, expected=201)
        cursor = self.call("docs", query="?peer=ci")
        self.assertEqual(
            (cursor["peer"], cursor["next_cursor"], cursor["messages"]), ("ci", 1, [])
        )
        self.call("ci", post=dict(body=json.dumps(task)), key="text", expected=201)
        self.call("qa", post=task, key="other", board=board, expected=201)
        self.assertEqual(self.call("docs", query="?peer=ci&after=1")["messages"], [])
        with ThreadPoolExecutor(6) as pool:
            waiting = pool.submit(self.call, "docs", query="?peer=ci&after=1&wait=10")
            message = self.call("ci", post=task, key="task", board=board, expected=201)
            self.assertEqual(waiting.result()["messages"], [message])
            self.assertEqual(
                message, self.call("ci", post=task, key="task", board=board)
            )
            self.call(
                "ci",
                post=task | dict(recipient="qa"),
                key="task",
                board=board,
                expected=409,
            )
            self.call("ci", post=dict(body=task["body"]), key="task", expected=409)
            reply = dict(
                reply_to=message["id"],
                dispatch="handoff",
                recipient="ci",
                body="Clarify",
            )
            self.call("docs", post=reply, key="r", board=board, expected=403)
            claim = dict(
                resource="claims", post=dict(id=message["id"], peer="ci"), board=board
            )
            self.call(
                "docs", **(claim | dict(post=dict(id=0, peer="ci"))), expected=400
            )
            self.call("qa", **claim, expected=409)
            self.call("docs", channel="other", **claim, expected=404)
            self.call("docs", **(claim | dict(board="different")), expected=409)
            statuses = list(
                pool.map(
                    lambda _: self.call("docs", **claim, expected=(200, 409)), range(6)
                )
            )
            self.assertEqual(statuses.count(200), 1)
        self.stop()
        self.start()
        self.call("docs", **claim, expected=409)
        self.assertEqual(self.call("docs", query="?peer=ci&after=1")["messages"], [])
        self.call("qa", post=reply, key="r", board=board, expected=403)
        second = self.call("docs", post=reply, key="r", board=board, expected=201)
        self.assertEqual(second["thread_id"], message["id"])
        self.call("docs", post=reply, key="r2", board=board, expected=409)
        self.call(
            "ci",
            post=dict(id=second["id"], peer="docs"),
            resource="claims",
            board=board,
        )
        result = task | dict(dispatch="result", reply_to=second["id"])
        last = self.call("ci", post=result, key="final", board=board, expected=201)
        self.assertEqual(last["thread_id"], message["id"])
        self.call(
            "docs",
            post=dict(id=last["id"], peer="ci"),
            resource="claims",
            board=board,
            expected=409,
        )
        self.call(
            "docs",
            post=reply | dict(reply_to=last["id"]),
            key="bad",
            board=board,
            expected=403,
        )
        self.assertEqual(
            self.call("docs", query="?peer=ci&after=1")["messages"], [last]
        )
        self.assertEqual(self.call()["messages"][0], first)

    def test_v1_upgrade(self):
        self.stop()
        db = self.data / "collab.db"
        db.unlink()
        sql = Path(__file__).resolve().parents[1] / "src" / "schema.sql"
        v1 = sqlite3.connect(db)
        with v1:
            v1.executescript(sql.read_text())
            board = v1.execute("SELECT id FROM board").fetchone()[0]
            v1.execute(
                "INSERT INTO messages(channel,seq,sender,request_id,body,kind,reply_to,thread_id,assignee,created_at) "
                "VALUES('build',1,'ci','old','history','message',0,0,'',1)"
            )
        v1.close()
        self.start()
        old = self.call("ci", post=dict(body="history"), key="old", board=board)
        self.assertEqual(old["id"], 1)
        self.assertEqual(self.call("docs", query="?peer=ci")["next_cursor"], 1)
        self.assertEqual(self.call("docs", query="?peer=ci&after=0")["messages"], [])

    def test_retry_restart_and_threads(self):
        board = self.call()["board"]
        body = dict(body="跨机 ✓")
        first = self.call(post=body, key="once", board=board, expected=201)
        self.stop()
        self.start()
        self.assertEqual(first, self.call(post=body, key="once"))
        self.call(post=dict(body="different"), key="once", expected=409)
        self.call(channel="other", post=body, key="once", expected=409)
        reply = dict(body="reply", reply_to=first["id"])
        self.call(channel="other", post=reply, key=2, expected=400)
        second = self.call("bob", post=reply, key="once", expected=201)
        last = self.call(
            post=dict(body="ok", reply_to=second["id"]), key=3, expected=201
        )
        self.assertEqual(last["thread_id"], first["id"])
        self.assertEqual(self.call(query="?after=1")["messages"], [second, last])
        self.assertEqual(self.call()["board"], board)

    def test_question_owner_and_single_answer(self):
        q = self.call(
            "ci", post=dict(kind="question", body="ship?"), key="q", expected=201
        )
        self.assertEqual(self.call(query="?tasks=true")["messages"], [q])
        self.assertEqual(self.call("bob", query="?tasks=true")["messages"], [])
        answer = dict(body="yes", kind="answer", reply_to=q["id"])
        for name in ("bob", "ci"):
            self.call(name, post=answer, key="a", expected=403)
        with ThreadPoolExecutor(8) as pool:

            def vote(i):
                return self.call(post=answer, key=i, expected=(201, 409))

            results = list(pool.map(vote, range(8)))
        self.assertEqual(results.count(201), 1)
        self.assertEqual(self.call(query="?tasks=true")["messages"], [])
        question, response = self.call()["messages"]
        self.assertTrue(question["answered"])
        self.assertEqual(response["thread_id"], q["id"])

    def test_poll_and_serialization(self):
        with ThreadPoolExecutor(9) as pool:
            wait = pool.submit(self.call, "ci", query="?after=0&wait=10")
            time.sleep(0.15)
            self.assertFalse(wait.done())
            start = time.monotonic()
            self.call(post=dict(body="wake"), key="wake", expected=201)
            self.assertEqual(wait.result()["next_cursor"], 1)
            wake = time.monotonic() - start
            start = time.monotonic()
            posts = list(
                pool.map(
                    lambda i: self.call(
                        post=dict(body=f"item {i}"), key=i, expected=201
                    ),
                    range(96),
                )
            )
            elapsed = time.monotonic() - start
        print(
            f"loopback: wake {wake * 1000:.1f} ms; 96 POST / 9 workers: {elapsed:.3f} s",
            flush=True,
        )
        self.assertEqual(sorted(m["seq"] for m in posts), list(range(2, 98)))
        cursor = 1
        while cursor < 97:
            page = self.call(query=f"?after={cursor}")
            self.assertEqual(
                [m["seq"] for m in page["messages"]],
                list(range(cursor + 1, cursor + 33)),
            )
            cursor = page["next_cursor"]
            self.assertEqual(page["has_more"], cursor < 97)
        older = self.call(query="?before=66")
        self.assertEqual((older["messages"][0]["seq"], older["next_cursor"]), (34, 65))

    @unittest.skipIf(os.name == "nt", "SIGTERM snapshot fixture")
    def test_claim_alone_advances_snapshot(self):
        self.stop()
        self.env["NEVERD_COLLAB_ACCOUNTS"] = (self.data / "accounts.json").read_text()
        self.env["NEVERD_COLLAB_SNAPSHOTS"] = str(self.volume)
        self.start()
        board = self.call()["board"]
        task = dict(body="One paid request", dispatch="task", recipient="docs")
        item = self.call("ci", post=task, key="task", board=board, expected=201)
        self.stop()
        before = max(self.volume.glob("*.sha256"))
        self.data = self.root / "second"
        self.start()
        claim = dict(
            resource="claims", post=dict(id=item["id"], peer="ci"), board=board
        )
        self.call("docs", **claim)
        self.stop()
        self.assertGreater(max(self.volume.glob("*.sha256")), before)
        self.data = self.root / "third"
        self.start()
        self.call("docs", **claim, expected=409)
        self.assertEqual(self.call("docs", query="?peer=ci&after=0")["messages"], [])
        self.assertEqual(self.call()["messages"], [item])

    @unittest.skipIf(os.name == "nt", "SIGTERM snapshot fixture")
    def test_space_volume(self):
        self.stop()
        self.env["SPACE_ID"] = "local/test"
        self.env["NEVERD_COLLAB_ACCOUNTS"] = (self.data / "accounts.json").read_text()
        result = subprocess.run(
            self.serve(), env=self.env, capture_output=True, timeout=10
        )
        self.assertIn(b"NEVERD_COLLAB_SNAPSHOTS", result.stderr)
        self.env["NEVERD_COLLAB_SNAPSHOTS"] = str(self.volume)
        self.data = self.root / "empty"
        self.start()
        message = self.call(post=dict(body="preserved"), key="id", expected=201)
        self.stop()
        self.data = self.root / "replacement"
        (self.volume / "collab-99999999999999999999.db").write_bytes(b"incomplete")
        self.start()
        self.assertEqual(self.call()["messages"], [message])
        self.assertEqual(self.call(post=dict(body="preserved"), key="id"), message)
        self.stop()
        self.data = self.root / "restore"
        max(self.volume.glob("*.sha256")).write_text("bad checksum")
        result = subprocess.run(
            self.serve(), env=self.env, capture_output=True, timeout=10
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"checksum mismatch", result.stderr)
        self.assertFalse((self.data / "collab.db").exists())

    @unittest.skipUnless(
        HARNESS, "supply a neverd-harness executable for the desktop bridge"
    )
    def test_two_harnesses(self):
        sys.path.insert(
            0, str(Path(__file__).resolve().parents[2] / "neverd-harness/tests")
        )
        from ChatReplay import Workspace

        def channel(c):
            return c.state["activeProject"].get("collaboration", {})

        def action(c, verb, **fields):
            args = {
                "connection": channel(c).get("connection"),
                "action": verb,
                **fields,
            }
            return c.invoke(
                "collaboration",
                c.state["activeId"],
                c.state["activeProject"]["sessionId"],
                args,
            )

        def login(c, name, server=None):
            return action(
                c,
                "connect",
                server=server or self.url,
                channel="build",
                token=self.tokens[name],
            )

        def until(c, check, expected_issue=""):
            deadline = time.monotonic() + 20
            while not check(channel(c)):
                self.assertLess(
                    time.monotonic(), deadline, channel(c).get("issue", "no state")
                )
                time.sleep(0.05)
                c.invoke("promptSettings")
            self.assertEqual(channel(c).get("issue"), expected_issue)

        with ExitStack() as stack:
            a, b = [
                Workspace(HARNESS, None, self.root / name)
                for name in ("agent", "human")
            ]
            for c in (a, b):
                c.root.mkdir()
                c.open()
                stack.callback(c.close)
                self.assertTrue(c.invoke("createProject", "Test", str(c.book)))
                self.assertFalse(channel(c))
                self.assertFalse(login(c, "alice", "http://example.invalid"))
                self.assertFalse(login(c, "alice", self.url + "/?secret"))
            b.invoke("setDraft", "private local draft")
            self.assertTrue(login(a, "ci"))
            self.assertTrue(login(b, "alice"))
            until(a, lambda x: x.get("actor") == "ci")
            until(b, lambda x: x.get("actor") == "alice")
            self.assertFalse(channel(a)["messages"])
            self.assertFalse(
                action(a, "post", connection="expired", post=dict(body="stale"))
            )
            self.assertFalse(
                action(b, "post", post=dict(kind="question", body="bad role"))
            )
            body = "Build 43: 发布吗？ <b>plain text</b>"
            self.assertTrue(action(a, "post", post=dict(kind="question", body=body)))
            until(b, lambda x: x.get("unread"))
            self.assertEqual(b.state["draft"], "private local draft")
            self.assertEqual(b.rows, [])
            self.assertEqual(channel(b)["messages"][0]["body"], body)
            self.assertTrue(action(b, "questions"))
            until(b, lambda x: x["mode"] == "questions" and not x["busy"])
            parent = channel(b)["messages"][0]["id"]
            self.assertTrue(
                action(b, "post", post=dict(kind="answer", body="OK", reply_to=parent))
            )
            until(a, lambda x: len(x["messages"]) == 2 and not x["busy"])
            until(b, lambda x: x["sent"] == 1 and not x["busy"])
            self.assertEqual(channel(a)["messages"][-1]["reply_to"], parent)
            self.assertTrue(channel(a)["messages"][0]["answered"])
            self.assertFalse(action(b, "read", through=1))
            self.assertTrue(action(b, "read", through=2))
            self.assertFalse(channel(b)["unread"])
            for c in (a, b):
                for secret in self.tokens.values():
                    self.assertNotIn(secret, json.dumps(c.state))
            b.reopen()
            self.assertFalse(channel(b))
            self.assertTrue(login(b, "alice"))
            until(b, lambda x: len(x.get("messages", [])) == 2)
            self.assertFalse(channel(b)["unread"])
            self.assertTrue(action(b, "disconnect"))
            self.assertFalse(channel(b))
            self.assertTrue(a.invoke("updateToolAccess", "chat-only"))
            self.assertFalse(channel(a))
            self.assertFalse(login(a, "ci"))
            self.assertEqual([m["body"] for m in self.call()["messages"]], [body, "OK"])

            # Simulate a gateway that drops a committed receipt. A new key
            # on retry would create a duplicate, not just a failed assertion.
            keys = []
            fixture = self

            class Gateway(BaseHTTPRequestHandler):
                def log_message(self, *args):
                    pass

                def respond(self, code, value):
                    self.send_response(code)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(json.dumps(value).encode())

                def do_GET(self):
                    query = (
                        "?" + self.path.split("?", 1)[1].split("&")[0]
                        if "after=" in self.path
                        else ""
                    )
                    self.respond(200, fixture.call(query=query))

                def do_POST(self):
                    key = self.headers["Idempotency-Key"]
                    keys.append(key)
                    payload = json.loads(
                        self.rfile.read(int(self.headers["Content-Length"]))
                    )
                    response = fixture.call(
                        post=payload, key=key, expected=201 if len(keys) == 1 else 200
                    )
                    if len(keys) == 1:
                        self.respond(503, {})
                    else:
                        self.respond(200, response)

            with ThreadingHTTPServer(("127.0.0.1", 0), Gateway) as proxy:
                worker = threading.Thread(target=proxy.serve_forever, daemon=True)
                worker.start()
                try:
                    self.assertTrue(
                        login(b, "alice", f"http://127.0.0.1:{proxy.server_port}")
                    )
                    until(b, lambda x: x.get("actor") == "alice")
                    self.assertTrue(action(b, "post", post=dict(body="lost receipt")))
                    until(b, lambda x: x.get("retry"), expected_issue="offline")
                    self.assertEqual(len(keys), 1)
                    self.assertFalse(action(b, "post", post=dict(body="other")))
                    self.assertTrue(action(b, "retry"))
                    until(b, lambda x: x["sent"] == 1 and not x["busy"])
                    self.assertEqual(keys, [keys[0], keys[0]])
                    self.assertEqual(len(self.call()["messages"]), 3)
                    self.assertTrue(action(b, "disconnect"))
                finally:
                    proxy.shutdown()
                    worker.join()

        for c in (a, b):
            for path in c.root.rglob("*"):
                if path.is_file():
                    stored = path.read_bytes()
                    self.assertNotIn(body.encode(), stored)
                    for secret in self.tokens.values():
                        self.assertNotIn(secret.encode(), stored)


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1], verbosity=2)
