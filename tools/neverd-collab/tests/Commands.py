#!/usr/bin/env python3
"""Exercise the public CLI, not the stdin protocol used by GUI clients."""

import json
from pathlib import Path
import subprocess
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from Agents import HARNESS, HarnessFixture, answer, replay  # noqa: E402


class CommandFixture(HarnessFixture):
    def configured(self, who, plan, *, protocol="chat-completions", **options):
        client = self.client(who, plan, protocol=protocol)
        client.close()
        profile = client.root / "collab.json"
        profile.write_text(
            json.dumps(
                dict(
                    server=self.url,
                    channel="build",
                    tokenFile=f"../server/{who}.token",
                    peer="docs" if who == "ci" else "ci",
                )
                | options
            )
        )
        return client, profile

    def command(self, c, profile, *args):
        return [
            HARNESS,
            *args,
            "--project",
            c.book,
            "--data-dir",
            c.root / "home",
            "--language",
            "en",
            "--collab",
            profile,
        ]

    def execute(self, c, profile, *args):
        result = subprocess.run(
            self.command(c, profile, *args),
            capture_output=True,
            text=True,
            timeout=45,
            env=self.env,
        )
        for token in self.tokens.values():
            self.assertNotIn(token, result.stdout + result.stderr)
        return result


class Commands(CommandFixture):
    def start_listener(self, c, profile, *, once=True):
        command = self.command(c, profile, "collab", "listen")
        if once:
            command.append("--once")
        process = subprocess.Popen(
            command,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=self.env,
        )

        def close():
            if process.poll() is None:
                process.kill()
            process.communicate(timeout=10)

        self.addCleanup(close)
        return process

    def result(self, text, *, limited=False, message_id=2):
        for token in self.tokens.values():
            self.assertNotIn(token, text)
        rows = [json.loads(line) for line in text.splitlines()]
        self.assertEqual(rows[0]["event"], "listening")
        self.assertIs(rows[0]["limited"], limited)
        self.assertNotIn("grant", text)
        self.assertEqual(rows[-1]["event"], "result")
        self.assertEqual(rows[-1]["untrusted_peer_text"], "Local guide")
        self.assertEqual(rows[-1]["thread_id"], 1)
        self.assertEqual(rows[-1]["message_id"], message_id)
        return rows

    def test_cli_listen_and_divide(self):
        a, ap = self.configured("ci", [answer("handoff", "Shorten the heading.")])
        b, bp = self.configured("docs", [answer("result", "Local guide")])
        listener = self.start_listener(b, bp)
        start = self.execute(a, ap, "collab", "divide", "--prompt", "LOCAL-OBJECTIVE")
        self.assertEqual(start.returncode, 0, start.stderr[:300])
        rows = self.result(start.stdout)
        self.assertEqual(rows[0]["maxRounds"], 4)
        output, errors = listener.communicate(timeout=20)
        self.assertEqual(listener.returncode, 0, errors[:300])
        self.result(output)
        self.assertEqual((len(a.requests), len(b.requests)), (1, 1))
        self.assertNotIn(
            "LOCAL-OBJECTIVE", json.dumps(b.requests) + output + start.stdout
        )

    def test_mixed_providers_keep_separate_limits_across_a_handoff(self):
        # A has no token receipts. B can afford just one Messages call,
        # then must still collect A's final answer without another call.
        plan = [answer("handoff", "Pick a title."), answer("result", "Local guide")]
        for response in plan:
            del response["usage"]
        a, ap = self.configured("ci", plan)
        reply = json.dumps(dict(action="handoff", body="Use local. Please combine."))
        b, bp = self.configured(
            "docs",
            [replay.protocol_reply("messages", reply)],
            protocol="messages",
            budgetUsd="0.162560",
            rateUsd="2.50",
        )
        listener = self.start_listener(b, bp)
        start = self.execute(a, ap, "collab", "divide", "--prompt", "Draft a guide")
        self.assertEqual(start.returncode, 0, start.stderr[:300])
        output, errors = listener.communicate(timeout=20)
        self.assertEqual(listener.returncode, 0, errors[:300])
        for stream, limited, rounds in ((start.stdout, False, 2), (output, True, 1)):
            rows = self.result(stream, limited=limited, message_id=3)
            self.assertEqual(rows[-1]["rounds"], rounds)
        self.assertEqual((len(a.requests), len(b.requests)), (2, 1))
        self.assertIn("Pick a title.", json.dumps(b.requests[0]))
        self.assertIn("Use local.", json.dumps(a.requests[1]))

    def test_cli_assign_does_not_plan_locally(self):
        a, ap = self.configured("ci", [], maxRounds=1)
        b, bp = self.configured("docs", [answer("result", "Local guide")], maxRounds=1)
        listener = self.start_listener(b, bp)
        brief = "  Find a heading.\n    Keep the indentation."
        start = self.execute(a, ap, "collab", "assign", "--prompt", brief)
        self.assertEqual(start.returncode, 0, start.stderr[:300])
        self.result(start.stdout)
        output, errors = listener.communicate(timeout=20)
        self.assertEqual(listener.returncode, 0, errors[:300])
        self.result(output)
        self.assertEqual((len(a.requests), len(b.requests)), (0, 1))
        self.assertEqual(self.call()["messages"][0]["body"], brief)

    def test_listener_serves_multiple_tasks_then_exits_at_its_limit(self):
        a, ap = self.configured("ci", [])
        b, bp = self.configured(
            "docs",
            [answer("result", "First"), answer("result", "Second")],
            maxRounds=2,
            budgetUsd="1.00",
            rateUsd="2.50",
            structured=True,
        )
        listener = self.start_listener(b, bp, once=False)
        for task in ("Check the introduction", "Check the conclusion"):
            result = self.execute(a, ap, "collab", "assign", "--prompt", task)
            self.assertEqual(result.returncode, 0, result.stderr[:300])
        output, errors = listener.communicate(timeout=20)
        self.assertEqual(listener.returncode, 0, errors[:300])
        rows = [json.loads(line) for line in output.splitlines()]
        self.assertTrue(rows[0]["limited"])
        self.assertEqual(rows[0]["maxRounds"], 2)
        self.assertEqual(
            [
                (r["thread_id"], r["untrusted_peer_text"])
                for r in rows
                if r["event"] == "result"
            ],
            [(1, "First"), (3, "Second")],
        )
        self.assertEqual((len(a.requests), len(b.requests)), (0, 2))
        self.assertEqual(b.requests[-1]["response_format"]["type"], "json_schema")
        self.assertNotIn("introduction", json.dumps(b.requests[-1]))
        self.assertEqual(len(self.call()["messages"]), 4)

    def test_run_can_delegate_but_keeps_stdout_for_the_answer(self):
        tool = replay.tool_reply(
            ("d1", "delegate_to_peer", dict(task="Pick a heading"))
        )
        a, ap = self.configured("ci", [tool, replay.chat("Final answer.")])
        b, bp = self.configured("docs", [answer("result", "Local guide")])
        listener = self.start_listener(b, bp)
        start = self.execute(a, ap, "run", "--prompt", "Delegate the title.")
        self.assertEqual(start.returncode, 0, start.stderr[:300])
        self.assertEqual(start.stdout.strip(), "Final answer.")
        output, errors = listener.communicate(timeout=20)
        self.assertEqual(listener.returncode, 0, errors[:300])
        self.result(output)
        self.assertIn("Local guide", json.dumps(a.requests[-1]["messages"]))
        self.assertEqual(len(b.requests), 1)

    def test_legacy_peer_pages_require_explicit_immediate_mode(self):
        from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
        import threading

        a, ap = self.configured("ci", [replay.chat("Local answer.")])
        inbox = self.call("ci")
        peer = self.call("ci", query="?peer=docs")
        del peer["peer_listening"]

        class Legacy(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                body = json.dumps(peer if "peer=docs" in self.path else inbox).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        server = ThreadingHTTPServer(("127.0.0.1", 0), Legacy)
        worker = threading.Thread(
            target=server.serve_forever, args=(0.05,), daemon=True
        )
        worker.start()
        self.addCleanup(server.server_close)
        self.addCleanup(worker.join)
        self.addCleanup(server.shutdown)
        profile = json.loads(ap.read_text())
        profile["server"] = f"http://127.0.0.1:{server.server_port}"
        ap.write_text(json.dumps(profile))
        refused = self.execute(a, ap, "collab", "divide", "--prompt", "Do not send.")
        self.assertNotEqual(refused.returncode, 0)
        self.assertEqual(
            json.loads(refused.stderr.splitlines()[-1])["issue"], "upgrade"
        )
        self.assertFalse(a.requests)
        ap.write_text(json.dumps(profile | dict(waitForPeer=False)))
        local = self.execute(a, ap, "run", "--prompt", "Answer locally.")
        self.assertEqual(local.returncode, 0, local.stderr[:300])
        self.assertEqual(local.stdout.strip(), "Local answer.")
        self.assertEqual(len(a.requests), 1)

    def test_invalid_profiles_fail_before_model_or_dispatch(self):
        a, ap = self.configured("ci", [])
        good = json.loads(ap.read_text())
        for bad in (
            dict(budgetUds="10"),
            dict(budgetUsd="10"),
            dict(budgetUsd="", rateUsd=""),
            dict(budgetUsd=None, rateUsd=None),
            dict(budgetUsd=5, rateUsd=2),
            dict(rateUsd="0"),
            dict(waitForPeer="true"),
            dict(structured=None),
            dict(maxRounds=1.25),
            dict(maxRounds=100),
            dict(tokenFile="missing"),
            dict(token=self.tokens["ci"]),
            dict(channel="not-a-channel"),
            dict(peer="ci"),
        ):
            ap.write_text(json.dumps(good | bad))
            out = self.execute(a, ap, "run", "--prompt", "Must not run")
            self.assertNotEqual(out.returncode, 0)
            self.assertFalse(out.stdout)
        ap.write_text(json.dumps(good))
        for args in (
            ("serve", "--stdio"),
            ("collab", "divide"),
            ("collab", "listen", "--prompt", "No"),
            ("run", "--once", "--prompt", "No"),
            ("run", "--output-schema", str(ap), "--prompt", "No"),
            ("collab", "assign", "--prompt", "No", "--once"),
        ):
            self.assertNotEqual(self.execute(a, ap, *args).returncode, 0)
        self.assertFalse(a.requests)
        self.assertFalse(self.call()["messages"])


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0], *sys.argv[3:]], verbosity=2)
