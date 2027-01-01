#!/usr/bin/env python3
"""Two independent ND Harness processes, two local models and a real board."""

from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import sys
import threading
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "neverd-harness/tests"))
import ChatReplay as replay  # noqa: E402
from Collab import BoardFixture, HARNESS  # noqa: E402


def answer(action, body):
    return replay.chat(json.dumps(dict(action=action, body=body)))


def room(c):
    return c.state["activeProject"].get("collaboration", {})


def lane(c):
    return room(c).get("agent", {})


def action(c, verb, **fields):
    request = dict(
        action=verb, connection=room(c).get("connection"), grant=lane(c).get("grant")
    )
    request.update(fields)
    return c.invoke(
        "collaboration",
        c.state["activeId"],
        c.state["activeProject"]["sessionId"],
        request,
    )


def wait(c, predicate):
    deadline = time.monotonic() + 30
    while not predicate():
        if time.monotonic() >= deadline:
            raise AssertionError(
                (lane(c), room(c).get("issue"), len(c.requests), c.notices[-1:])
            )
        time.sleep(0.04)
        c.invoke("promptSettings")


def enable(c, peer, **limits):
    settings = dict(peer=peer, maxRounds=4, rateUsd="2.5", budgetUsd="0.5")
    return action(c, "agentEnable", **(settings | limits))


def ready(c):
    wait(c, lambda: lane(c).get("phase") == "listening")


class HarnessFixture(BoardFixture):
    def client(self, who, plan, directory=None, channel_url=None, **settings):
        server = ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler)
        server.requests, server.times, server.plan = [], [], plan
        worker = threading.Thread(
            target=server.serve_forever, args=(0.05,), daemon=True
        )
        worker.start()
        self.addCleanup(server.server_close)
        self.addCleanup(worker.join)
        self.addCleanup(server.shutdown)
        root = self.root / (directory or who)
        root.mkdir()
        client = replay.Workspace(str(HARNESS), server, root)
        self.addCleanup(client.close)
        if settings.get("protocol") in ("messages", "responses"):
            settings["url"] = (
                f"http://127.0.0.1:{server.server_port}/{settings['protocol']}"
            )
        client.create(dict(replay.LEGACY, timeoutSeconds=60) | settings)
        self.assertFalse(room(client))
        self.assertTrue(
            action(
                client,
                "connect",
                server=channel_url or self.url,
                channel="build",
                token=self.tokens[who],
            )
        )
        wait(client, lambda: room(client).get("actor") == who)
        self.assertFalse(lane(client).get("enabled"))
        return client


class Agents(HarnessFixture):
    def test_autonomous_exchange(self):
        a = self.client(
            "ci",
            [
                answer(
                    "handoff",
                    "I will draft the guide. Please check the sample wording.",
                ),
                answer("result", "Final guide: start with the local example."),
            ],
        )
        b = self.client(
            "docs", [answer("handoff", "The local example reads well. Please combine.")]
        )
        a.invoke("setDraft", "private draft A")
        b.invoke("setDraft", "private draft B")
        self.assertTrue(enable(a, "docs"))
        self.assertTrue(enable(b, "ci"))
        ready(a)
        ready(b)
        self.assertTrue(action(b, "questions"))
        wait(b, lambda: room(b)["mode"] == "questions" and not room(b)["busy"])
        self.assertTrue(
            action(a, "agentStart", objective="Split the work on a short guide.")
        )
        wait(a, lambda: lane(a)["sent"] == 2)
        wait(b, lambda: lane(b)["completed"] == 1)
        self.assertEqual((len(a.requests), len(b.requests)), (2, 1))
        self.assertEqual(lane(a)["usedMicros"], 710)
        self.assertEqual(lane(b)["usedMicros"], 355)
        self.assertEqual(lane(a)["rounds"], 2)
        self.assertEqual(room(b)["mode"], "questions")
        self.assertEqual(a.state["draft"], "private draft A")
        self.assertEqual(b.state["draft"], "private draft B")
        self.assertEqual((a.rows, b.rows), ([], []))
        events = self.call()["messages"]
        self.assertEqual([m["dispatch"] for m in events], ["task", "handoff", "result"])
        self.assertEqual([m["recipient"] for m in events], ["docs", "ci", "docs"])
        self.assertEqual(
            [m["reply_to"] for m in events], [0, events[0]["id"], events[1]["id"]]
        )
        self.assertIn(events[0]["body"], json.dumps(b.requests[0]))
        self.assertIn(events[1]["body"], json.dumps(a.requests[1]))
        self.assertNotIn("Split the work", json.dumps(b.requests))
        for c in (a, b):
            for body in c.requests:
                self.assertNotIn("response_format", body)
                self.assertFalse(body.get("tools"))
                self.assertLessEqual(body["max_tokens"], 1024)
                self.assertNotIn("private draft", json.dumps(body))
                for token in self.tokens.values():
                    self.assertNotIn(token, json.dumps(body))
            self.assertTrue(action(c, "agentStop"))
            self.assertFalse(lane(c)["enabled"])

    def test_late_peer_claim_and_visible_result(self):
        from PeerWork import HeldReply

        brief = "My part: 18 out of 20. Combine with your 22 out of 30."
        result = "<b>Total</b>: 40 / 50"
        a = self.client("ci", [answer("handoff", brief)])
        self.assertFalse(enable(a, "docs", waitForPeer="true"))
        self.assertTrue(enable(a, "docs", waitForPeer=True, maxRounds=1))
        ready(a)
        self.assertTrue(action(a, "agentStart", objective="PRIVATE-LOCAL-BRIEF"))
        self.assertTrue(lane(a)["waitingForPeer"])
        self.assertFalse(lane(a)["canStart"])
        self.assertFalse(action(a, "agentStart", objective="Duplicate"))
        self.assertNotIn("PRIVATE-LOCAL-BRIEF", json.dumps(lane(a)))
        # Neither the manual inbox nor an agent listening to someone else qualifies.
        plan = HeldReply(answer("result", result))
        b = self.client("docs", plan)
        self.addCleanup(plan.release.set)
        self.assertTrue(enable(b, "qa", waitForPeer=True))
        ready(b)
        self.assertEqual(self.call()["messages"], [])
        self.assertEqual(len(a.requests), 0)
        self.assertEqual(lane(a)["heldMicros"], 0)
        self.assertEqual(lane(a)["rounds"], 0)
        self.assertTrue(action(b, "agentStop"))
        self.assertTrue(enable(b, "ci", waitForPeer=True, maxRounds=1))
        self.assertTrue(plan.sent.wait(15))
        for c, state in ((a, "accepted"), (b, "working")):
            wait(c, lambda: lane(c)["tasks"] and lane(c)["tasks"][0]["state"] == state)
        self.assertEqual(lane(a)["tasks"][0]["brief"], brief)
        self.assertNotIn("PRIVATE-LOCAL-BRIEF", json.dumps(b.requests))
        self.assertNotIn("PRIVATE-LOCAL-BRIEF", json.dumps(lane(a)))
        self.assertFalse(lane(a)["waitingForPeer"])
        self.assertFalse(self.call("docs", query="?peer=ci")["peer_listening"])
        plan.release.set()
        for c in (a, b):
            wait(c, lambda: not lane(c)["enabled"])
            self.assertEqual(lane(c)["issue"], "rounds")
            self.assertEqual(len(c.requests), 1)
            (task,) = lane(c)["tasks"]
            self.assertEqual((task["root"], task["messageId"]), (1, 2))
            self.assertEqual((task["from"], task["author"]), ("ci", "docs"))
            self.assertEqual((task["state"], task["result"]), ("completed", result))
        self.assertTrue(enable(a, "docs", waitForPeer=True))
        ready(a)
        self.assertEqual(lane(a)["tasks"], [])

    def test_direct_assignment_and_out_of_order_results(self):
        a = self.client("ci", [])
        self.assertTrue(enable(a, "docs", maxRounds=2))
        ready(a)
        self.assertFalse(action(a, "agentStart", objective="No", direct="true"))
        self.assertFalse(
            action(a, "agentStart", objective="/home/user/key", direct=True)
        )
        for i in (1, 2):
            self.assertTrue(
                action(a, "agentStart", objective=f"Brief {i}", direct=True)
            )
            wait(a, lambda: lane(a)["waiting"] == i)
        self.assertEqual((lane(a)["rounds"], lane(a)["usedMicros"]), (2, 0))
        self.assertFalse(a.requests)
        board = self.call()
        self.assertEqual([m["body"] for m in board["messages"]], ["Brief 1", "Brief 2"])
        for item in reversed(board["messages"]):
            parent = item["id"]
            self.call(
                "docs",
                resource="claims",
                post=dict(id=parent, peer="ci"),
                board=board["board"],
            )
            wait(
                a,
                lambda: any(
                    t["root"] == parent and t["state"] == "accepted"
                    for t in lane(a)["tasks"]
                ),
            )
            self.call(
                "docs",
                post=dict(
                    dispatch="result",
                    body=f"Reply {parent}",
                    recipient="ci",
                    reply_to=parent,
                ),
                key=f"result-{parent}",
                board=board["board"],
                expected=201,
            )
        wait(a, lambda: not lane(a)["enabled"])
        self.assertEqual(lane(a)["completed"], 2)
        self.assertFalse(a.requests)
        for t in lane(a)["tasks"]:
            self.assertEqual(t["brief"], f"Brief {t['root']}")
            self.assertEqual(t["result"], f"Reply {t['root']}")

    def test_receiving_the_first_result_does_not_displace_the_next_brief(self):
        from PeerWork import HeldReply

        plan = HeldReply(
            answer("result", "First result"), answer("result", "Second result")
        )
        a = self.client("ci", [])
        b = self.client("docs", plan)
        self.addCleanup(plan.release.set)
        for c, name in ((a, "docs"), (b, "ci")):
            self.assertTrue(
                action(c, "agentEnable", peer=name, maxRounds=2, waitForPeer=True)
            )
            ready(c)
        self.assertTrue(action(a, "agentStart", objective="First brief", direct=True))
        self.assertTrue(plan.sent.wait(15))
        wait(
            a,
            lambda: lane(a)["canStart"] and lane(a)["tasks"][0]["state"] == "accepted",
        )
        self.assertTrue(action(a, "agentStart", objective="Second brief", direct=True))
        self.assertTrue(lane(a)["waitingForPeer"])
        self.assertEqual(lane(a)["rounds"], 1)
        self.assertEqual(len(self.call()["messages"]), 1)
        plan.release.set()
        for c in (a, b):
            wait(c, lambda: not lane(c)["enabled"])
            self.assertEqual(lane(c)["completed"], 2)
            self.assertEqual(
                [(t["root"], t["brief"], t["result"]) for t in lane(c)["tasks"]],
                [
                    (1, "First brief", "First result"),
                    (3, "Second brief", "Second result"),
                ],
            )
        self.assertEqual((len(a.requests), len(b.requests)), (0, 2))
        self.assertNotIn("First", json.dumps(b.requests[1]["messages"]))

    def test_stop_while_waiting_does_not_send_on_later_contact(self):
        a = self.client("ci", [])
        self.assertTrue(enable(a, "docs", waitForPeer=True))
        ready(a)
        self.assertTrue(action(a, "agentStart", objective="Never send", direct=True))
        self.assertTrue(lane(a)["waitingForPeer"])
        self.assertTrue(action(a, "agentStop"))
        self.assertFalse(lane(a)["waitingForPeer"])
        b = self.client("docs", [])
        self.assertTrue(enable(b, "ci", waitForPeer=True))
        ready(b)
        self.assertTrue(enable(a, "docs", waitForPeer=True))
        ready(a)
        self.assertEqual(self.call()["messages"], [])
        self.assertFalse(a.requests or b.requests)

    def test_main_chat_delegation_waits_for_a_late_listener(self):
        a = self.client(
            "ci",
            [
                replay.tool_reply(
                    ("t1", "delegate_to_peer", dict(task="Review the public title"))
                ),
                replay.chat("Combined."),
            ],
        )
        self.assertTrue(enable(a, "docs", waitForPeer=True, maxRounds=1))
        ready(a)
        a.submit("Delegate only the public part.")
        wait(a, lambda: lane(a)["waitingForPeer"])
        self.assertEqual(lane(a)["rounds"], 0)
        self.assertEqual(self.call()["messages"], [])
        b = self.client("docs", [answer("result", "Title approved as wording.")])
        self.assertTrue(enable(b, "ci", waitForPeer=True))
        wait(a, lambda: not a.state["running"])
        self.assertEqual(a.rows[-1]["text"], "Combined.")
        self.assertEqual(lane(a)["completed"], 1)
        self.assertEqual(
            (lane(a)["usedMicros"], len(a.requests), len(b.requests)), (0, 2, 1)
        )
        result = [m for m in a.requests[-1]["messages"] if m["role"] == "tool"]
        self.assertEqual(
            json.loads(result[0]["content"])["untrusted_peer_text"],
            "Title approved as wording.",
        )

    def test_earlier_public_contributions_follow_only_their_own_thread(self):
        a = self.client(
            "ci",
            [
                answer("handoff", "First contribution A"),
                answer("handoff", "Second contribution A"),
                answer("result", "Final answer A"),
            ],
        )
        b = self.client(
            "docs",
            [
                answer("handoff", "First contribution B"),
                answer("handoff", "Second contribution B"),
            ],
        )
        for c, peer in ((a, "docs"), (b, "ci")):
            self.assertTrue(enable(c, peer, waitForPeer=True))
            ready(c)
        self.assertTrue(action(a, "agentStart", objective="Keep this objective local"))
        wait(b, lambda: lane(b)["completed"] == 1)
        self.assertEqual((len(a.requests), len(b.requests)), (3, 2))
        self.assertNotIn("Keep this objective local", json.dumps(b.requests))
        latest = json.loads(a.requests[2]["messages"][-1]["content"])
        self.assertEqual(
            latest["earlier_exchanges"],
            [{"local": "First contribution A", "peer": "First contribution B"}],
        )
        self.assertEqual(latest["previous_contribution"], "Second contribution A")
        self.assertEqual(latest["peer_message"], "Second contribution B")
        for c in (a, b):
            wait(c, lambda: lane(c)["completed"] == 1)
            (task,) = lane(c)["tasks"]
            self.assertEqual(task["result"], "Final answer A")
            self.assertEqual((task["root"], task["messageId"]), (1, 5))

    def test_a_long_direct_brief_only_occupies_the_context_once(self):
        # The brief fits in the local model window, but copying it into
        # both the objective and contribution would strand the handoff.
        brief = "BRIEF-187: " + "word " * 760
        a = self.client(
            "ci",
            [answer("handoff", "For new contributors."), answer("result", "Done.")],
            contextTokens=8192,
        )
        b = self.client(
            "docs",
            [
                answer("handoff", "Who is the audience?"),
                answer("handoff", "Add a title?"),
            ],
        )
        for c, name in ((a, "docs"), (b, "ci")):
            self.assertTrue(
                action(c, "agentEnable", peer=name, waitForPeer=True, maxRounds=3)
            )
            ready(c)
        self.assertTrue(action(a, "agentStart", objective=brief, direct=True))
        wait(a, lambda: not lane(a)["enabled"])
        self.assertEqual(lane(a)["issue"], "rounds")
        self.assertEqual(lane(a)["completed"], 1)
        self.assertEqual((len(a.requests), len(b.requests)), (2, 2))
        turns = [json.loads(r["messages"][-1]["content"]) for r in a.requests]
        for turn in turns:
            self.assertEqual(turn["objective"], brief)
            self.assertEqual(json.dumps(turn).count("BRIEF-187:"), 1)
        self.assertEqual(turns[0]["peer_message"], "Who is the audience?")
        self.assertEqual(
            turns[1]["earlier_exchanges"][0]["peer"], "Who is the audience?"
        )
        self.assertEqual(turns[1]["previous_contribution"], "For new contributors.")
        self.assertEqual(turns[1]["peer_message"], "Add a title?")

    def test_small_context_retains_the_newest_complete_public_pairs(self):
        def contributions(side):
            return [f"{side}{i}: " + "word " * n for i, n in enumerate((490, 215, 215))]

        local, peer = contributions("A"), contributions("B")
        a = self.client(
            "ci",
            [answer("handoff", body) for body in local] + [answer("result", "Done")],
            contextTokens=8192,
        )
        b = self.client("docs", [answer("handoff", body) for body in peer])
        for c, name in ((a, "docs"), (b, "ci")):
            self.assertTrue(action(c, "agentEnable", peer=name, waitForPeer=True))
            ready(c)
        self.assertTrue(action(a, "agentStart", objective="Local title"))
        wait(a, lambda: not lane(a)["enabled"])
        self.assertEqual(lane(a)["completed"], 1)
        self.assertEqual((len(a.requests), len(b.requests)), (4, 3))
        last = json.loads(a.requests[-1]["messages"][-1]["content"])
        self.assertEqual(last["objective"], "Local title")
        self.assertEqual(
            last["earlier_exchanges"], [{"local": local[1], "peer": peer[1]}]
        )
        self.assertEqual(last["previous_contribution"], local[2])
        self.assertEqual(last["peer_message"], peer[2])
        self.assertNotIn("Local title", json.dumps(b.requests))

    def task(
        self, body="Wording", sender="ci", destination="docs", key="task", expected=201
    ):
        return self.call(
            sender,
            post=dict(body=body, dispatch="task", recipient=destination),
            board=self.call()["board"],
            key=key,
            expected=expected,
        )

    def test_delegation_from_real_main_chat(self):
        task = "Independently review the title."
        tool = replay.tool_reply(("id1", "delegate_to_peer", dict(task=task)))
        a = self.client(
            "ci",
            [
                replay.chat("Independent."),
                tool,
                answer("handoff", "Use the shorter title."),
                replay.chat("Combined report."),
            ],
        )
        b = self.client(
            "docs",
            [
                answer("handoff", "Long title or short?"),
                answer("result", "Title recommendation: Local Guide"),
            ],
        )
        a.ask("A local-only conversation")
        self.assertNotIn("delegate_to_peer", json.dumps(a.requests[0]))
        self.assertTrue(enable(a, "docs"))
        self.assertTrue(enable(b, "ci"))
        ready(a)
        ready(b)
        row = a.ask("Delegate one part to my peer. Private note: BLUE-711.")
        self.assertEqual(row["text"], "Combined report.")
        self.assertEqual(
            [m["dispatch"] for m in self.call()["messages"]],
            ["task", "handoff", "handoff", "result"],
        )
        self.assertEqual((len(a.requests), len(b.requests)), (4, 2))
        self.assertIn(
            "delegate_to_peer", [t["function"]["name"] for t in a.requests[1]["tools"]]
        )
        self.assertFalse(a.requests[2].get("tools"))
        result = [m for m in a.requests[3]["messages"] if m["role"] == "tool"]
        self.assertIn("untrusted_peer_text", json.dumps(result))
        self.assertIn("Local Guide", json.dumps(result))
        self.assertEqual(json.loads(result[0]["content"])["sender"], "docs")
        self.assertIn(task, json.dumps(b.requests[0]))
        for private in ("BLUE-711", "local-only conversation"):
            for data in (self.call(), b.requests, a.requests[2]):
                self.assertNotIn(private, json.dumps(data))
        self.assertEqual(lane(a)["rounds"], 2)
        self.assertEqual(lane(a)["usedMicros"], 355)
        for c, total, automatic in ((a, 4, 1), (b, 2, 2)):
            usage = json.loads(next(c.book.rglob("session-usage.json")).read_text())
            self.assertEqual((usage["requests"], usage["unknown"]), (total, 0))
            journal = next(c.book.rglob("usage-receipts.jsonl")).read_text()
            self.assertEqual(journal.count('"purpose":"collaboration"'), automatic)

    def test_parallel_delegation_joins_once_without_model_polling(self):
        from PeerWork import HeldReply

        # The peer cannot reply until the original model has moved on to
        # its own work. A serial implementation would deadlock here.
        held = HeldReply(answer("result", "Remote total: 30."))
        a = self.client(
            "ci",
            [
                replay.tool_reply(
                    (
                        "a1",
                        "delegate_to_peer",
                        dict(task="Add 22 and 8", background=True),
                    )
                ),
                replay.tool_reply(("a2", "list_subagents", {})),
                replay.tool_reply(("a3", "collect_peer_result", {})),
                replay.chat("Both groups: 40/50."),
            ],
            maxAgents=2,
            maxDepth=1,
        )
        b = self.client("docs", held)
        self.addCleanup(held.release.set)
        for c, peer in ((a, "docs"), (b, "ci")):
            self.assertTrue(enable(c, peer, waitForPeer=True, maxRounds=1))
            ready(c)
        a.submit("Split the addition and combine. LOCAL-ONLY-711")
        wait(a, lambda: bool(a.requests))

        def tools(index):
            return {
                t["function"]["name"]: t["function"] for t in a.requests[index]["tools"]
            }

        self.assertIn(
            "background", tools(0)["delegate_to_peer"]["parameters"]["properties"]
        )
        self.assertNotIn("collect_peer_result", tools(0))
        self.assertTrue(held.sent.wait(15))
        wait(a, lambda: len(a.requests) >= 3)
        self.assertTrue(a.state["running"])
        self.assertEqual(len(a.requests), 3)
        self.assertNotIn("delegate_to_peer", tools(1))
        self.assertIn("collect_peer_result", tools(1))
        self.assertIn("collect_peer_result", tools(2))
        local = [m for m in a.requests[2]["messages"] if m["role"] == "tool"]
        self.assertTrue(json.loads(local[0]["content"])["queued"])
        self.assertIn("task_names", json.loads(local[1]["content"]))
        self.assertNotIn("Remote total", json.dumps(local))
        self.assertNotIn("LOCAL-ONLY-711", json.dumps(b.requests))
        held.release.set()
        wait(a, lambda: not a.state["running"])
        self.assertEqual(a.rows[-1]["text"], "Both groups: 40/50.")
        self.assertEqual((len(a.requests), len(b.requests)), (4, 1))
        self.assertNotIn("collect_peer_result", tools(3))
        joined = [m for m in a.requests[3]["messages"] if m["role"] == "tool"]
        result = json.loads(joined[-1]["content"])
        self.assertEqual(result["untrusted_peer_text"], "Remote total: 30.")
        self.assertEqual((result["thread_id"], result["message_id"]), (1, 2))
        self.assertEqual(lane(a)["issue"], "rounds")
        self.assertEqual(lane(a)["usedMicros"], 0)
        self.assertEqual(len(self.call()["messages"]), 2)

    def test_parallel_result_ready_before_collection_never_wakes_an_idle_chat(self):
        class HoldLocal(list):
            gate = threading.Event()

            def __getitem__(self, index):
                if index == 1:
                    assert self.gate.wait(30)
                return super().__getitem__(index)

        plan = HoldLocal(
            [
                replay.tool_reply(
                    (
                        "bg",
                        "delegate_to_peer",
                        dict(task="Suggest a heading", background=True),
                    )
                ),
                replay.tool_reply(("collect", "collect_peer_result", {})),
                replay.chat("Finished."),
                replay.chat("Next turn."),
            ]
        )
        a = self.client("ci", plan)
        self.addCleanup(plan.gate.set)
        b = self.client("docs", [answer("result", "Shared heading")])
        for c, peer in ((a, "docs"), (b, "ci")):
            self.assertTrue(enable(c, peer, waitForPeer=True))
            ready(c)
        a.submit("Choose a heading.")
        wait(a, lambda: lane(a)["completed"] == 1 and len(a.requests) >= 2)
        self.assertEqual(len(a.requests), 2)
        plan.gate.set()
        wait(a, lambda: not a.state["running"])
        self.assertEqual(a.rows[-1]["text"], "Finished.")
        self.assertEqual(len(a.requests), 3)
        self.assertIn("Shared heading", json.dumps(a.requests[2]["messages"]))
        a.ask("Continue on a new subject")
        self.assertNotIn(
            "collect_peer_result",
            [t["function"]["name"] for t in a.requests[-1]["tools"]],
        )
        self.assertEqual(len(self.call()["messages"]), 2)

    def test_stop_a_background_join_before_peer_arrives(self):
        a = self.client(
            "ci",
            [
                replay.tool_reply(
                    (
                        "start",
                        "delegate_to_peer",
                        dict(task="Review title", background=True),
                    )
                ),
                replay.tool_reply(("join", "collect_peer_result", {})),
                replay.chat("Continuing locally."),
            ],
        )
        self.assertTrue(action(a, "agentEnable", peer="docs", waitForPeer=True))
        ready(a)
        a.submit("Review together.")
        wait(a, lambda: lane(a)["waitingForPeer"] and len(a.requests) == 2)
        self.assertTrue(action(a, "agentStop"))
        wait(a, lambda: not a.state["running"])
        self.assertEqual(a.rows[-1]["text"], "Continuing locally.")
        self.assertEqual(len(a.requests), 3)
        tools = [m for m in a.requests[-1]["messages"] if m["role"] == "tool"]
        self.assertEqual(tools[-1]["tool_call_id"], "join")
        self.assertIn("stopped", json.loads(tools[-1]["content"])["error"])
        self.assertFalse(lane(a)["enabled"])
        self.assertEqual(lane(a)["rounds"], 0)
        self.assertEqual(self.call()["messages"], [])

    def test_finishing_without_a_join_does_not_leave_a_hidden_assignment(self):
        a = self.client(
            "ci",
            [
                replay.tool_reply(
                    (
                        "start",
                        "delegate_to_peer",
                        dict(task="Not sent", background=True),
                    )
                ),
                replay.chat("Local answer."),
                replay.chat("Next turn."),
            ],
        )
        self.assertTrue(action(a, "agentEnable", peer="docs", waitForPeer=True))
        ready(a)
        a.ask("Consider asking for help.")
        wait(a, lambda: not lane(a)["enabled"])
        self.assertFalse(lane(a)["waitingForPeer"])
        self.assertEqual(lane(a)["issue"], "stopped")
        b = self.client("docs", [])
        self.assertTrue(action(b, "agentEnable", peer="ci", waitForPeer=True))
        ready(b)
        a.ask("Unrelated local question.")
        names = {t["function"]["name"] for t in a.requests[-1].get("tools", [])}
        self.assertTrue(names.isdisjoint({"delegate_to_peer", "collect_peer_result"}))
        self.assertEqual((len(a.requests), len(b.requests)), (3, 0))
        self.assertEqual(self.call()["messages"], [])

    def test_local_subagent_and_remote_task_share_one_parallel_batch(self):
        from PeerWork import HeldReply

        held = HeldReply(answer("result", "Peer contribution."))
        a = self.client(
            "ci",
            [
                replay.tool_reply(
                    ("peer", "delegate_to_peer", dict(task="Check the headline.")),
                    ("local", "spawn_subagent", dict(task="Check the local wording.")),
                ),
                replay.chat("Local contribution."),
                replay.chat("Combined text."),
            ],
            maxAgents=2,
            maxDepth=1,
        )
        b = self.client("docs", held)
        self.addCleanup(held.release.set)
        for c, peer in ((a, "docs"), (b, "ci")):
            self.assertTrue(enable(c, peer, waitForPeer=True))
            ready(c)
        a.submit("Please combine local wording and the peer's headline.")
        self.assertTrue(held.sent.wait(15))
        wait(a, lambda: len(a.requests) >= 2)
        self.assertIn("Check the local wording.", json.dumps(a.requests[1]))
        self.assertEqual(len(a.requests), 2)
        self.assertNotIn(
            "delegate_to_peer",
            [t["function"]["name"] for t in a.requests[1].get("tools", [])],
        )
        held.release.set()
        wait(a, lambda: not a.state["running"])
        self.assertEqual((len(a.requests), len(b.requests)), (3, 1))
        self.assertEqual(a.rows[-1]["text"], "Combined text.")
        replies = [m for m in a.requests[2]["messages"] if m["role"] == "tool"]
        self.assertEqual([m["tool_call_id"] for m in replies], ["peer", "local"])
        self.assertIn("Peer contribution", replies[0]["content"])
        self.assertIn("Local contribution", replies[1]["content"])

    def test_main_chat_can_receive_a_locally_combined_result(self):
        a = self.client(
            "ci",
            [
                replay.tool_reply(
                    ("id1", "delegate_to_peer", dict(task="Pick a title"))
                ),
                answer("result", "Joint title: Local Guide"),
                replay.chat("Joint recommendation."),
            ],
        )
        b = self.client("docs", [answer("handoff", "Guide. Please add an adjective.")])
        for c, peer in ((a, "docs"), (b, "ci")):
            self.assertTrue(enable(c, peer, maxRounds=2))
            ready(c)
        self.assertEqual(
            a.ask("Get a second opinion.")["text"], "Joint recommendation."
        )
        wait(b, lambda: lane(b)["completed"] == 1)
        self.assertEqual((len(a.requests), len(b.requests)), (3, 1))
        self.assertEqual(lane(a)["issue"], "rounds")
        result = [m for m in a.requests[-1]["messages"] if m["role"] == "tool"]
        info = json.loads(result[0]["content"])
        self.assertEqual(info["sender"], "ci")
        self.assertEqual(info["peer"], "docs")
        self.assertEqual(info["untrusted_peer_text"], "Joint title: Local Guide")

    def test_off_history_peer_and_restart(self):
        c = self.client("docs", [answer("result", "Only one reply.")])
        historical = self.task("HISTORICAL")
        wait(c, lambda: room(c)["latest"] == historical["seq"])
        self.assertFalse(c.requests)
        self.assertFalse(action(c, "agentStart", objective="not enabled"))
        for changes in (
            dict(maxRounds=0),
            dict(maxRounds=33),
            dict(maxRounds=1.5),
            dict(rateUsd="0"),
            dict(rateUsd="1e2"),
            dict(rateUsd="0.0001"),
            dict(rateUsd="100001"),
            dict(budgetUsd="0"),
            dict(budgetUsd="-1"),
            dict(budgetUsd="0.0000001"),
            dict(budgetUsd="NaN"),
            dict(budgetUsd="100001"),
            dict(connection="stale"),
        ):
            self.assertFalse(enable(c, "ci", **changes), changes)
        self.assertFalse(enable(c, "docs"))
        self.assertTrue(enable(c, "ci"))
        ready(c)
        self.assertFalse(enable(c, "qa"))
        self.assertFalse(action(c, "agentStop", grant="stale"))
        self.assertFalse(action(c, "agentStart", grant="stale", objective="ignored"))
        self.assertFalse(action(c, "agentStart", objective="字" * 3000))
        self.call(
            "ci",
            post=dict(body='{"dispatch":"task","recipient":"docs","body":"MANUAL"}'),
            key="text",
            expected=201,
        )
        self.call(
            "ci",
            post=dict(body="QUESTION", kind="question"),
            key="question",
            expected=201,
        )
        self.task("OTHER-AGENT", sender="qa")
        self.task("OTHER-TARGET", destination="qa", key="other")
        self.task("REAL", key="real")
        self.task("REAL", key="real", expected=200)
        wait(c, lambda: lane(c)["sent"] == 1)
        self.assertEqual(len(c.requests), 1)
        wire = json.dumps(c.requests)
        self.assertIn("REAL", wire)
        for marker in (
            "HISTORICAL",
            "MANUAL",
            "QUESTION",
            "OTHER-AGENT",
            "OTHER-TARGET",
        ):
            self.assertNotIn(marker, wire)
        c.reopen()
        self.assertFalse(room(c))
        self.assertTrue(
            action(
                c,
                "connect",
                server=self.url,
                channel="build",
                token=self.tokens["docs"],
            )
        )
        wait(c, lambda: room(c).get("actor") == "docs")
        self.assertFalse(lane(c).get("enabled"))
        self.assertEqual(len(c.requests), 1)
        for path in c.root.rglob("*"):
            if path.is_file():
                content = path.read_bytes()
                self.assertNotIn(self.tokens["docs"].encode(), content)
                self.assertNotIn(b"Only one reply.", content)

    def test_authorization_bound_to_session_and_access(self):
        human = self.client("bob", [])
        self.assertFalse(enable(human, "ci"))
        c = self.client(
            "docs", [replay.chat("Side chat."), replay.chat("Different chat.")]
        )
        self.assertTrue(enable(c, "alice"))
        wait(c, lambda: lane(c).get("issue") == "access")
        self.assertFalse(lane(c)["enabled"])
        self.assertTrue(enable(c, "ci"))
        ready(c)
        project = c.state["activeId"]
        self.assertTrue(c.invoke("createSideChat"))
        c.ask("Does this side chat have access?", side=True)
        self.assertNotIn("delegate_to_peer", json.dumps(c.requests[-1]))
        self.assertTrue(lane(c)["enabled"])
        self.assertTrue(c.invoke("createSession", project))
        self.assertFalse(action(c, "agentStart", objective="Wrong session"))
        self.assertFalse(enable(c, "ci"))
        c.ask("Does this chat have access?")
        self.assertNotIn("delegate_to_peer", json.dumps(c.requests[-1]))
        self.assertTrue(c.invoke("archiveSession", project, ""))
        self.assertFalse(lane(c)["enabled"])
        self.assertTrue(enable(c, "ci"))
        ready(c)
        session = c.state["activeProject"]["sessionId"]
        self.assertTrue(
            c.invoke(
                "updateSessionModel",
                dict(
                    projectId=project,
                    sessionId=session,
                    side=False,
                    overrides=dict(model="other-notes"),
                ),
            )
        )
        self.assertFalse(lane(c)["enabled"])
        self.assertTrue(enable(c, "ci"))
        ready(c)
        self.assertEqual(lane(c)["model"], "other-notes")
        self.assertTrue(c.invoke("updateToolAccess", "chat-only"))
        self.assertFalse(room(c))
        self.assertFalse(enable(c, "ci"))

    def test_no_repeated_billing_across_duplicate_listeners(self):
        a = self.client("docs", [answer("result", "First")])
        b = self.client("docs", [answer("result", "Second")], "another")
        for c in (a, b):
            self.assertTrue(enable(c, "ci"))
            ready(c)
        self.task()
        for c in (a, b):
            wait(c, lambda: room(c).get("latest") == 2)
        self.assertEqual(len(a.requests) + len(b.requests), 1)
        self.assertEqual(self.call()["messages"][-1]["dispatch"], "result")

    def test_round_limit_stops_a_handoff_loop(self):
        a = self.client("ci", [answer("handoff", "A1"), answer("handoff", "A2")])
        b = self.client("docs", [answer("handoff", "B1"), answer("handoff", "B2")])
        for c, peer in ((a, "docs"), (b, "ci")):
            self.assertTrue(enable(c, peer, maxRounds=2))
            ready(c)
        self.assertTrue(action(a, "agentStart", objective="Loop fixture"))
        wait(a, lambda: lane(a)["issue"] == "rounds")
        self.assertFalse(lane(a)["enabled"])
        self.assertEqual((len(a.requests), len(b.requests)), (2, 2))
        self.assertEqual(len(self.call()["messages"]), 4)
        self.assertFalse(action(a, "agentStart", objective="unauthorized retry"))
        self.assertTrue(action(b, "agentStop"))

    def test_default_has_no_money_cap_but_still_stops_at_the_round_limit(self):
        response = answer("result", "Word count checked")
        del response["usage"]
        c = self.client("docs", [response, answer("result", "Do not run")])
        # An incomplete or malformed opt-in must not silently remove a cap.
        for invalid in (
            dict(rateUsd="1"),
            dict(budgetUsd="1"),
            dict(rateUsd="", budgetUsd=""),
            dict(rateUsd="0", budgetUsd="0"),
            dict(maxRounds=0),
        ):
            self.assertFalse(action(c, "agentEnable", peer="ci", **invalid))
        self.assertTrue(action(c, "agentEnable", peer="ci", maxRounds=1))
        ready(c)
        self.assertFalse(lane(c)["limited"])
        self.assertEqual(lane(c)["reserveMicros"], 0)
        self.task(key="first")
        self.task(key="second")
        wait(c, lambda: not lane(c)["enabled"])
        self.assertEqual(lane(c)["issue"], "rounds")
        self.assertEqual((lane(c)["completed"], len(c.requests)), (1, 1))
        self.assertEqual(lane(c)["tasks"][0]["result"], "Word count checked")
        self.assertEqual(lane(c)["heldMicros"], 0)
        usage = json.loads(next(c.book.rglob("session-usage.json")).read_text())
        self.assertEqual((usage["requests"], usage["unknown"]), (1, 1))
        journal = next(c.book.rglob("usage-receipts.jsonl")).read_text()
        self.assertIn('"purpose":"collaboration"', journal)
        self.assertTrue(action(c, "agentEnable", peer="ci"))
        ready(c)
        self.assertEqual(lane(c)["maxRounds"], 4)
        self.assertFalse(lane(c)["limited"])

    def test_preflight_and_exact_cost_boundary(self):
        c = self.client("docs", [answer("result", "One"), answer("result", "Two")])
        # 64,000 input ceiling + 1,024 output at USD 2.50/M = 162,560 microdollars.
        self.assertTrue(enable(c, "ci", budgetUsd="0.162559"))
        wait(c, lambda: lane(c).get("issue") == "budget")
        self.assertEqual(lane(c)["reserveMicros"], 162560)
        self.assertTrue(lane(c)["limited"])
        self.assertFalse(c.requests)
        # First receipt: (112 + 30) * 2.50 = 355. Exactly enough remains to reserve again.
        self.assertTrue(enable(c, "ci", budgetUsd="0.162915"))
        ready(c)
        self.task(key="one")
        self.task(key="two")
        self.task(key="three")
        wait(c, lambda: lane(c)["issue"] == "budget")
        self.assertEqual((lane(c)["rounds"], lane(c)["sent"]), (2, 2))
        self.assertEqual(lane(c)["usedMicros"], 710)
        self.assertEqual(lane(c)["heldMicros"], 0)
        self.assertEqual(len(c.requests), 2)

    def test_burst_beyond_one_page_and_the_maximum_grant(self):
        from PeerWork import HeldReply

        plan = HeldReply(*(answer("result", f"Done {i}") for i in range(33)))
        c = self.client("docs", plan)
        self.addCleanup(plan.release.set)
        self.assertTrue(enable(c, "ci", maxRounds=32))
        ready(c)
        first = self.task("Item 0", key="0")
        self.assertTrue(plan.sent.wait(15))
        # Queue more than one page while the first model request is held.
        tasks = [first] + [self.task(f"Item {i}", key=str(i)) for i in range(1, 48)]
        plan.release.set()
        wait(c, lambda: not lane(c)["enabled"])
        self.assertEqual(lane(c)["issue"], "rounds")
        self.assertEqual((lane(c)["rounds"], len(c.requests)), (32, 32))
        self.assertEqual(lane(c)["usedMicros"], 32 * 355)
        after = tasks[-1]["seq"]
        replies = self.call("ci", query=f"?peer=docs&after={after}")["messages"]
        self.assertEqual(
            [r["reply_to"] for r in replies], [t["id"] for t in tasks[:32]]
        )
        remaining = self.call("docs", query="?peer=ci&after=0")["messages"]
        self.assertEqual(remaining, tasks[32:])
        self.assertTrue(enable(c, "ci", maxRounds=1))
        ready(c)
        fresh = self.task("Fresh", key="fresh")
        wait(c, lambda: not lane(c)["enabled"])
        self.assertEqual(len(c.requests), 33)
        self.assertEqual(self.call()["messages"][-1]["reply_to"], fresh["id"])

    def test_pending_result_is_still_delivered_at_local_limit(self):
        # Receiving a result is free. An unrelated assignment addressed to
        # this same agent must not consume or discard an outstanding result.
        for cap, reason in (
            (dict(maxRounds=1), "rounds"),
            (dict(budgetUsd="0.16256"), "budget"),
        ):
            with self.subTest(reason=reason):
                c = self.client("docs", [answer("handoff", "Review.")], reason)
                self.assertTrue(enable(c, "ci", **cap))
                ready(c)
                self.assertTrue(action(c, "agentStart", objective="Draft."))
                wait(c, lambda: lane(c)["sent"] == 1)
                board = self.call()
                task = board["messages"][-1]
                self.call(
                    "ci",
                    resource="claims",
                    post=dict(id=task["id"], peer="docs"),
                    board=board["board"],
                )
                self.task("Extra work", key=reason)
                self.call(
                    "ci",
                    post=dict(
                        dispatch="result",
                        body="Reviewed.",
                        recipient="docs",
                        reply_to=task["id"],
                    ),
                    board=board["board"],
                    key=f"finish-{reason}",
                    expected=201,
                )
                wait(c, lambda: not lane(c)["enabled"])
                self.assertEqual(lane(c)["issue"], reason)
                self.assertEqual(lane(c)["completed"], 1)
                self.assertEqual(len(c.requests), 1)
                self.assertTrue(action(c, "disconnect"))

    def test_simultaneous_objectives_do_not_mix_threads(self):
        from PeerWork import HeldReply

        clients = []
        for actor, peer in (("ci", "docs"), ("docs", "ci")):
            plan = HeldReply(
                answer("handoff", f"From {actor}"), answer("result", f"For {peer}")
            )
            c = self.client(actor, plan)
            self.addCleanup(plan.release.set)
            self.assertTrue(enable(c, peer, maxRounds=2))
            ready(c)
            self.assertTrue(action(c, "agentStart", objective=f"Local {actor}"))
            self.assertTrue(plan.sent.wait(15))
            clients.append((c, plan, peer))
        for _, plan, _ in clients:
            plan.release.set()
        for c, _, peer in clients:
            wait(c, lambda: not lane(c)["enabled"])
            self.assertEqual(lane(c)["issue"], "rounds")
            self.assertEqual(lane(c)["completed"], 2)
            self.assertEqual(len(c.requests), 2)
            self.assertIn(f"From {peer}", json.dumps(c.requests[1]))
            self.assertNotIn("Local ", json.dumps(c.requests[1]))
        rows = self.call()["messages"]
        self.assertEqual(len(rows), 4)
        for m in rows:
            if m["dispatch"] == "result":
                parent = next(p for p in rows if p["id"] == m["reply_to"])
                self.assertEqual(m["body"], "For " + parent["sender"])
                self.assertEqual(m["thread_id"], parent["id"])

    def test_no_usage_no_retry_or_post(self):
        missing = answer("result", "Never publish this.")
        del missing["usage"]
        oversized = answer("result", "Not within allowance.")
        oversized["usage"]["completion_tokens"] = 12345
        c = self.client(
            "docs",
            [
                missing,
                oversized,
                (503, "busy"),
                replay.chat("not JSON"),
                answer("result", "Good"),
            ],
        )
        for i, issue in enumerate(("usage", "usage", "usage", "format", "rounds")):
            self.assertTrue(enable(c, "ci", maxRounds=1))
            ready(c)
            self.task(key=str(i))
            wait(c, lambda: lane(c).get("issue") == issue)
            self.assertEqual(lane(c)["heldMicros"], 162560 if issue == "usage" else 0)
            self.assertFalse(lane(c)["enabled"])
            self.assertEqual(len(c.requests), i + 1)
        self.assertEqual(
            [m["body"] for m in self.call()["messages"] if m["sender"] == "docs"],
            ["Good"],
        )

    def test_lost_claim_and_send_receipts_do_not_restart_work(self):
        # The gateway discards two successful replies: first the claim,
        # then the next task's result. No POST or model invocation may repeat.
        from http.client import HTTPConnection
        from http.server import BaseHTTPRequestHandler

        target = self.port
        writes = []
        fail_poll = threading.Event()

        class Gateway(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def forward(self):
                path = self.path
                if "peer=ci" in path and "after=" in path and not fail_poll.is_set():
                    fail_poll.set()
                    self.send_error(503)
                    return
                headers = {
                    k: self.headers[k]
                    for k in (
                        "Authorization",
                        "Content-Type",
                        "If-Match",
                        "Idempotency-Key",
                    )
                    if k in self.headers
                }
                payload = self.rfile.read(int(self.headers.get("Content-Length", "0")))
                conn = HTTPConnection("127.0.0.1", target, timeout=25)
                try:
                    conn.request(self.command, path, payload, headers)
                    response = conn.getresponse()
                    data = response.read()
                    if self.command == "POST":
                        writes.append((path.rsplit("/", 1)[-1], response.status))
                        if len(writes) in (1, 3):
                            self.send_error(503)
                            return
                    self.send_response(response.status)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(data)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                finally:
                    conn.close()

            do_GET = do_POST = forward

        gateway = ThreadingHTTPServer(("127.0.0.1", 0), Gateway)
        worker = threading.Thread(
            target=gateway.serve_forever, args=(0.05,), daemon=True
        )
        worker.start()
        self.addCleanup(gateway.server_close)
        self.addCleanup(worker.join)
        self.addCleanup(gateway.shutdown)
        c = self.client(
            "docs",
            [answer("result", "Committed")],
            channel_url=f"http://127.0.0.1:{gateway.server_port}",
        )
        self.assertTrue(enable(c, "ci"))
        ready(c)
        self.assertTrue(fail_poll.wait(10))
        self.task(key="first")
        wait(c, lambda: lane(c)["issue"] == "receipt")
        self.assertEqual(lane(c)["rounds"], 0)
        self.assertFalse(c.requests)
        self.assertTrue(enable(c, "ci"))
        ready(c)
        self.task(key="second")
        wait(c, lambda: lane(c)["issue"] == "receipt")
        self.assertEqual(lane(c)["usedMicros"], 355)
        self.assertEqual(len(c.requests), 1)
        self.assertEqual(writes, [("claims", 200), ("claims", 200), ("messages", 201)])
        self.assertEqual(
            [m["body"] for m in self.call()["messages"] if m["sender"] == "docs"],
            ["Committed"],
        )

    def test_text_only_scope_and_rounding(self):
        c = self.client(
            "docs",
            [
                answer("result", "Read /Users/example/private.txt"),
                replay.chat(
                    json.dumps(dict(action="handoff", body="No", recipient="qa"))
                ),
                replay.tool_reply(
                    ("attempt", "delegate_to_peer", {"task": "Do not route this."})
                ),
                answer("result", "One microdollar"),
            ],
        )
        for i, issue in enumerate(("private", "format", "model", "rounds")):
            self.assertTrue(
                enable(c, "ci", maxRounds=1, rateUsd="0.001", budgetUsd="0.000066")
            )
            ready(c)
            self.assertFalse(action(c, "agentStart", objective=self.tokens["docs"]))
            self.assertFalse(action(c, "agentStart", objective="/home/test/secret.txt"))
            self.task(key=str(i))
            wait(c, lambda: not lane(c)["enabled"])
            self.assertEqual(lane(c)["issue"], issue)
            self.assertEqual(lane(c)["reserveMicros"], 66)
            self.assertEqual(lane(c)["usedMicros"], 1)
        self.assertEqual(
            [m["body"] for m in self.call()["messages"] if m["sender"] == "docs"],
            ["One microdollar"],
        )

    def test_stale_followup_cannot_cross_a_new_grant(self):
        c = self.client(
            "docs",
            [answer("handoff", "Check the example."), answer("result", "Current")],
        )
        self.assertTrue(enable(c, "ci"))
        ready(c)
        self.assertTrue(action(c, "agentStart", objective="Start the guide"))
        wait(c, lambda: lane(c)["sent"] == 1)
        original = self.call()
        first = original["messages"][0]
        self.call(
            "ci",
            resource="claims",
            post=dict(id=first["id"], peer="docs"),
            board=original["board"],
        )
        old_grant = lane(c)["grant"]
        self.assertTrue(action(c, "agentStop"))
        self.assertFalse(enable(c, "ci", grant="stale"))
        self.assertTrue(enable(c, "ci"))
        ready(c)
        self.assertNotEqual(old_grant, lane(c)["grant"])
        self.assertFalse(action(c, "agentStop", grant=old_grant))
        self.call(
            "ci",
            post=dict(
                dispatch="handoff", body="STALE", recipient="docs", reply_to=first["id"]
            ),
            key="late",
            board=original["board"],
            expected=201,
        )
        self.task("FRESH")
        wait(c, lambda: lane(c)["sent"] == 1)
        self.assertEqual(len(c.requests), 2)
        self.assertIn("FRESH", json.dumps(c.requests[1]))
        self.assertNotIn("STALE", json.dumps(c.requests[1]))

    def test_stop_during_model_request(self):
        from PeerWork import HeldReply

        plan = HeldReply(answer("result", "Should not be sent"))
        c = self.client("docs", plan)
        self.addCleanup(plan.release.set)
        self.assertTrue(enable(c, "ci"))
        ready(c)
        self.task()
        self.assertTrue(plan.sent.wait(20))
        self.assertTrue(action(c, "agentStop"))
        self.assertFalse(lane(c)["enabled"])
        self.assertEqual(lane(c)["heldMicros"], 162560)
        plan.release.set()
        final = self.task(key="after-stop")
        wait(c, lambda: room(c)["latest"] == final["seq"])
        self.assertEqual(len(c.requests), 1)
        self.assertEqual(len(self.call()["messages"]), 2)

    def test_cancel_waiting_foreground_delegation(self):
        tool = replay.tool_reply(("id1", "delegate_to_peer", dict(task="Review.")))
        c = self.client("ci", [tool])
        self.assertTrue(enable(c, "docs"))
        ready(c)
        c.submit("Share a public brief.")
        wait(c, lambda: lane(c)["waiting"] == 1)
        c.invoke("cancelRun")
        wait(c, lambda: not c.state["running"])
        self.assertFalse(lane(c)["enabled"])
        self.assertEqual(lane(c)["waiting"], 0)
        later = self.task(sender="docs", destination="ci")
        wait(c, lambda: room(c)["latest"] == later["seq"])
        self.assertEqual(len(c.requests), 1)

    def test_disconnect_during_delegation_completes_the_original_tool(self):
        tool = replay.tool_reply(("id1", "delegate_to_peer", dict(task="Review.")))
        c = self.client("ci", [tool, replay.chat("Continuing locally.")])
        self.assertTrue(enable(c, "docs"))
        ready(c)
        c.submit("Share a public brief.")
        wait(c, lambda: lane(c)["waiting"] == 1)
        self.assertTrue(action(c, "disconnect"))
        wait(c, lambda: not c.state["running"])
        self.assertFalse(room(c))
        self.assertEqual(len(c.requests), 2)
        result = [m for m in c.requests[-1]["messages"] if m["role"] == "tool"]
        self.assertIn("disconnected", json.loads(result[0]["content"])["error"])
        self.assertEqual(c.rows[-1]["text"], "Continuing locally.")
        self.assertEqual(len(self.call()["messages"]), 1)

    def test_opt_in_structured_replies(self):
        a = self.client("ci", [answer("handoff", "Suggest one title.")])
        b = self.client("docs", [answer("result", "Local guide")])
        for c, peer in ((a, "docs"), (b, "ci")):
            self.assertTrue(enable(c, peer, structured=True, maxRounds=1))
            ready(c)
        self.assertTrue(action(a, "agentStart", objective="Share writing duties"))
        wait(a, lambda: lane(a)["completed"] == 1)
        for c, expected in ((a, "handoff"), (b, "result")):
            (request,) = c.requests
            fmt = request["response_format"]
            self.assertEqual(fmt["type"], "json_schema")
            schema = fmt["json_schema"]["schema"]
            self.assertEqual(schema["properties"]["action"]["enum"], [expected])
            self.assertEqual(set(schema["required"]), {"action", "body"})
            self.assertFalse(schema["additionalProperties"])
            self.assertFalse(request.get("tools"))

    def test_truncated_or_out_of_schema_replies_are_not_forwarded(self):
        # A compatible gateway may still ignore response_format. Count
        # Unicode scalar values for maxLength, not UTF-16 storage units.
        cutoff = answer("result", "Complete JSON but truncated by the provider")
        cutoff["choices"][0]["finish_reason"] = "length"
        boundary = "word " * 409 + "ab🍐"
        self.assertEqual(len(boundary), 2048)
        c = self.client(
            "docs",
            [cutoff, answer("result", boundary + "!"), answer("result", boundary)],
        )
        for index, reason in enumerate(("model", "format", "rounds")):
            self.assertTrue(enable(c, "ci", maxRounds=1, structured=True))
            ready(c)
            self.task(key=str(index))
            wait(c, lambda: not lane(c)["enabled"])
            self.assertEqual(lane(c)["issue"], reason)
            self.assertEqual(lane(c)["usedMicros"], 355)
            self.assertEqual(lane(c)["sent"], int(reason == "rounds"))
            schema = c.requests[index]["response_format"]["json_schema"]["schema"]
            self.assertEqual(schema["properties"]["body"]["maxLength"], 2048)
        self.assertEqual(len(c.requests), 3)
        self.assertEqual(self.call()["messages"][-1]["body"], boundary)

    def test_streamed_handoff_with_separate_usage_receipt(self):
        # Offline fixture using observed token counts, not credentials,
        # provider reasoning or network calls to a paid model.
        def stream(action, body, sent, received):
            def chunk(delta, stop=None):
                return replay.packet(
                    choices=[dict(index=0, delta=delta, finish_reason=stop)]
                )

            text = json.dumps(dict(action=action, body=body))
            usage = dict(prompt_tokens=sent, completion_tokens=received)
            return (
                chunk(dict(reasoning_content="private-fixture-marker"))
                + chunk(dict(content=text[:10]))
                + chunk(dict(content=text[10:]))
                + chunk({}, "stop")
                + replay.packet(choices=[], usage=usage)
                + b"data: [DONE]\n\n"
            )

        a = self.client(
            "ci", [stream("handoff", "A:18/20; B:22+8", 419, 230)], contextTokens=8192
        )
        b = self.client(
            "docs",
            [stream("result", "B:30; 40/50 = 80%", 353, 126)],
            contextTokens=8192,
        )
        for c, peer in ((a, "docs"), (b, "ci")):
            self.assertTrue(
                enable(
                    c,
                    peer,
                    structured=True,
                    maxRounds=1,
                    rateUsd="0.27",
                    budgetUsd="0.003",
                )
            )
            ready(c)
            self.assertEqual(lane(c)["reserveMicros"], 2489)
        self.assertTrue(action(a, "agentStart", objective="Combine the test reports."))
        for c, debit in ((a, 176), (b, 130)):
            wait(c, lambda: not lane(c)["enabled"])
            self.assertEqual(lane(c)["completed"], 1)
            self.assertEqual(lane(c)["usedMicros"], debit)
            self.assertEqual(lane(c)["heldMicros"], 0)
        self.assertNotIn("private-fixture-marker", json.dumps(b.requests))
        rows = self.call()["messages"]
        self.assertEqual(
            [r["body"] for r in rows], ["A:18/20; B:22+8", "B:30; 40/50 = 80%"]
        )

    def test_provider_receipts_and_no_tools(self):
        for protocol in ("messages", "responses"):
            with self.subTest(protocol=protocol):
                payload = json.dumps(dict(action="result", body="Done."))
                c = self.client(
                    "docs",
                    [replay.protocol_reply(protocol, payload)],
                    protocol,
                    protocol=protocol,
                )
                self.assertFalse(enable(c, "ci", structured=True))
                self.assertTrue(enable(c, "ci", maxRounds=1))
                ready(c)
                self.task(key=protocol)
                wait(c, lambda: not lane(c)["enabled"])
                self.assertEqual(lane(c)["issue"], "rounds", lane(c))
                self.assertEqual(lane(c)["sent"], 1)
                self.assertEqual(lane(c)["usedMicros"], 355)
                self.assertFalse(c.requests[0].get("tools"))
                self.assertTrue(action(c, "disconnect"))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0], *sys.argv[3:]], verbosity=2)
