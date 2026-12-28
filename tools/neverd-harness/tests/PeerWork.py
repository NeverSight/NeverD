"""Two independent main chats in one real workspace, no live model or secrets."""

from base64 import b64encode
from hashlib import sha256
import json
from pathlib import Path
import sys
from threading import Event

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatReplay as replay
import ChatStudies as studies
import expert_batch
from ImageInput import png


class HeldReply(list):
    """Hold A after its first request is on the wire. B must run independently."""

    def __init__(self, *plan):
        super().__init__(plan)
        self.sent, self.release = Event(), Event()

    def __getitem__(self, index):
        if index == 0:
            self.sent.set()
            assert self.release.wait(30)
        return super().__getitem__(index)


def tool(name, **params):
    return replay.tool_reply((name, name, params))


def state(c):
    return c.state["activeProject"]["coordination"]


def join(c, mode="collaborate", topic="codec review"):
    return c.invoke(
        "updateCoordination",
        c.state["activeId"],
        c.state["activeProject"]["sessionId"],
        mode,
        topic,
    )


def wire(request):
    return json.dumps(request["messages"], ensure_ascii=False)


def names(request):
    return {item["function"]["name"] for item in request.get("tools", [])}


def live_peers():
    plan = HeldReply(
        tool("write_report", title="Shared", content="Result"),
        tool("list_peer_work"),
        None,  # Signal targets the live peer and its exact attempt.
        replay.chat("I will verify."),
        replay.chat("I will wait."),
        replay.chat("Separate."),
    )
    with replay.case("peer_live", plan, timeoutSeconds=60, **replay.LEGACY) as c:
        project = c.state["activeId"]
        assert state(c)["mode"] == "off"
        assert not join(c, "invented")
        assert not join(c, topic="private\ninstruction")
        assert not join(c, topic="x" * (state(c)["topicLimit"] + 1))
        assert join(c)
        assert c.state["activeProject"]["sessionId"] == ""
        try:
            c.submit("Private A question 75E4")
            assert plan.sent.wait(15)
            assert not join(c, "off", "")
            assert c.invoke("createSession", project)
            assert not state(c)["peers"]
            assert not c.invoke(
                "updateCoordination", project, "", "verify", "stale target"
            )
            assert join(c, "verify")
            second = c.state["activeProject"]["sessionId"]
            (peer,) = state(c)["peers"]
            assert peer["phase"] == "running" and peer["topic"] == "codec review"
            plan[2] = tool(
                "signal_peer", peer=peer["peer"], run=peer["run"], intent="verifying"
            )
            c.ask("Private B question 17C3")
            assert {"list_peer_work", "signal_peer"} <= names(c.requests[1])
            assert "Project coordination (" not in wire(c.requests[0])
            assert "Project coordination" in wire(c.requests[1])
            assert "codec review" in wire(c.requests[1])
            assert "codec review" not in str(c.requests[1].get("system", ""))
            assert peer["peer"] in wire(c.requests[2])
            assert all("75E4" not in wire(r) for r in c.requests[1:])
            assert c.invoke("selectSession", project, "")
            assert state(c)["peers"][0]["phase"] == "succeeded", state(c)
            assert state(c)["peers"][0]["signal"] == "verifying"
        finally:
            plan.release.set()
        c.idle()
        # B began *after* A's snapshot. Do not silently run a stale write.
        assert "peer_work_changed" in wire(c.requests[4])
        assert "17C3" not in wire(c.requests[4])
        assert not list(c.book.glob("reports/*.md"))
        contexts = list((c.book / ".nd-harness").rglob("context.json"))
        assert len(contexts) >= 2
        for path in contexts:
            saved = path.read_text(encoding="utf-8")
            assert "Project coordination (" not in saved and "codec review" not in saved
        assert join(c, "off", "")
        c.ask("An independent review")
        assert "Project coordination (" not in wire(c.requests[5])
        assert "codec review" not in wire(c.requests[5])
        assert "list_peer_work" not in names(c.requests[5])
        assert "signal_peer" not in names(c.requests[5])
        c.reopen()
        assert state(c)["mode"] == "off"
        assert c.invoke("selectSession", project, second)
        assert state(c)["mode"] == "off" and not state(c)["peers"]


def protocol_cards():
    # The live observation must stay below the system role and before the
    # user's request in each provider envelope, including merged user blocks.
    for protocol in ("responses", "messages"):
        plan = [replay.protocol_reply(protocol, "Seen.") for _ in range(2)]
        with replay.case(
            f"peer_{protocol}",
            plan,
            protocol=protocol,
            model=replay.chat_model(protocol),
        ) as c:
            label = "review-package-45F7"
            assert join(c, topic=label)
            c.ask("First private request D71D")
            assert c.invoke("createSession", c.state["activeId"])
            assert join(c, "verify", label)
            question = "Check the output now"
            c.ask(question)
            req = c.requests[1]
            assert label not in str(req.get("system")) + str(req.get("instructions"))
            body = json.dumps(req["input" if protocol == "responses" else "messages"])
            assert "D71D" not in body
            assert body.index(label) < body.index(question)


def image_cards():
    # The same shared label must not make either chat's image a peer resource.
    for protocol in ("chat-completions", "responses", "messages"):
        plan = [replay.protocol_reply(protocol, "Seen.") for _ in range(3)]
        with replay.case(
            f"peer_images_{protocol}", plan, protocol=protocol, model="test-vision"
        ) as c:
            project = c.state["activeId"]
            label = "diagram-review-185A"
            images = [png(19), png(207)]
            for index, image in enumerate(images):
                if index:
                    assert c.invoke("createSession", project)
                assert join(c, topic=label)
                session = c.state["activeProject"]["sessionId"]
                assert c.invoke(
                    "attachImage",
                    project,
                    session,
                    False,
                    f"private-{index}.png",
                    b64encode(image).decode(),
                )
                c.ask("")
            assert c.invoke("selectSession", project, "")
            c.ask("Check my original diagram again.")
            for step, request in enumerate(c.requests):
                own = step % 2
                body = json.dumps(request)
                assert body.count(b64encode(images[own]).decode()) == 1
                assert b64encode(images[1 - own]).decode() not in body
                assert sha256(images[1 - own]).hexdigest() not in body
                assert f"private-{1 - own}.png" not in body
                if step:
                    assert label in body


def queued():
    plan = HeldReply(
        replay.chat("Initial."), replay.chat("Checked."), replay.chat("Noted.")
    )
    with replay.case("peer_queued", plan, timeoutSeconds=60, **replay.LEGACY) as c:
        project = c.state["activeId"]
        assert join(c)
        try:
            c.submit("First")
            assert plan.sent.wait(15)
            c.submit("Queued before B started")
            assert c.state["pendingInputs"]
            assert c.invoke("createSession", project)
            assert join(c)
            peer = state(c)["peer"]
            c.ask("B queued test 76B3")
            assert c.invoke("selectSession", project, "")
        finally:
            plan.release.set()
        while len(c.rows) < 4 or c.rows[-1]["status"] == "running":
            c.read()
        c.idle()
        assert "Project coordination (" not in wire(c.requests[0])
        assert peer in wire(c.requests[2]) and "succeeded" in wire(c.requests[2])
        assert "76B3" not in wire(c.requests[2])


def compaction():
    # Size candidate histories without dropping prior turns or folding the
    # one-request observation into a saved summary.
    plan = [
        replay.chat("Ready."),
        replay.chat("BLUE-KITE. " * 800, native=True),
        replay.chat(replay.SUMMARY),
        replay.chat("Checked."),
    ]
    with replay.case("peer_compaction", plan, model="fixture") as c:
        label = "packaging-check-7D20"
        assert join(c, topic=label)
        c.ask("Check the packaging")
        assert c.invoke("createSession", c.state["activeId"])
        assert join(c, topic=label)
        c.ask("Keep the project code.")
        assert label in wire(c.requests[1])
        notices = len(c.notices)
        assert c.invoke("compactSession", False)
        while c.state["running"] or len(c.notices) == notices:
            c.read()
        assert len(c.requests) == 3, len(c.requests)
        assert label not in wire(c.requests[2])
        assert "Project coordination (" not in wire(c.requests[2])
        c.ask("Now verify the result")
        assert label in wire(c.requests[3])


def memory():
    # Exercise the separate learner. Its source is the actual exchange, not
    # the live coordination projection sent with the foreground task.
    plan = [
        replay.chat("OK"),
        replay.chat("Verified"),
        tool("record_memories", memories=[]),
    ]
    with replay.case("peer_memory", plan, **replay.LEGACY) as c:
        assert c.invoke("updateMemorySettings", True, False)
        label = "audit-scope-8D17"
        assert join(c, topic=label)
        c.ask("Private background notes")
        assert c.invoke("createSession", c.state["activeId"])
        assert c.invoke("updateMemorySettings", True, True)
        assert join(c, topic=label)
        c.ask("Review the result")
        assert label in wire(c.requests[1])
        c.invoke("organizeMemory", False)
        while c.state["memoryWorking"]:
            c.read()
        assert names(c.requests[2]) == {"record_memories"}
        source = wire(c.requests[2])
        assert "Review the result" in source and "Verified" in source
        assert "Project coordination (" not in source
        assert label not in source and "Private background notes" not in source


def objects():
    done = tool("submit_result", result=dict(answer="Done", findings=[], unresolved=[]))
    plan = [done, None, done]
    with replay.case("peer_object", plan, **replay.LEGACY) as c:
        path = c.root / "sample.dat"
        path.write_bytes(b"client data")
        c.invoke("addObject", str(path))
        while not c.state["selectedObjectId"]:
            c.read()
        selected = c.state["selectedObjectId"]

        def ask(prompt):
            c.invoke("setDraft", prompt)
            assert c.invoke("sendRequest", selected)
            c.idle()
            assert c.rows[-1]["status"] == "succeeded", c.rows[-1]

        assert join(c, topic="check packing")
        ask("First object task A0E1")
        assert c.invoke("createSession", c.state["activeId"])
        assert join(c, topic="other area")
        (peer,) = state(c)["peers"]
        assert peer["objectId"] == selected
        plan[1] = tool(
            "signal_peer",
            peer=peer["peer"],
            run=peer["run"],
            intent="offer_evidence",
            evidence_id="not-an-observed-read",
        )
        ask("Review the same file independently")
        assert "check packing" in wire(c.requests[1])
        assert "A0E1" not in wire(c.requests[1])
        assert "Expected a successful, complete read" in wire(c.requests[2])
        assert c.invoke("selectSession", c.state["activeId"], "")
        assert "signal" not in state(c)["peers"][0]


def reports():
    save = tool("write_report", title="Test", content="Same bytes")
    plan = [
        save,
        replay.chat("Saved."),
        save,
        replay.chat("Reused."),
        save,
        replay.chat("New."),
    ]
    with replay.case("peer_receipts", plan, **replay.LEGACY) as c:
        assert join(c)
        c.ask("Make a report")
        (path,) = c.book.glob("reports/*.md")
        assert c.invoke("createSession", c.state["activeId"])
        assert join(c)
        (peer,) = state(c)["peers"]

        def preview():
            return c.invoke(
                "previewPeerReport",
                c.state["activeId"],
                c.state["activeProject"]["sessionId"],
                peer["peer"],
                peer["report"],
            )

        assert preview()
        assert c.state["previewText"] == path.read_text(encoding="utf-8")
        c.invoke("closePreview")
        c.ask("Make the same report")
        assert list(c.book.glob("reports/*.md")) == [path]
        assert path.name in wire(c.requests[3]) and "reused" in wire(c.requests[3])
        # Same path and size: only verifying the actual bytes catches this edit.
        edited = b"x" * path.stat().st_size
        path.write_bytes(edited)
        assert not preview()
        c.ask("Report again")
        assert len(list(c.book.glob("reports/*.md"))) == 2
        assert path.read_bytes() == edited

    # A missing label and no selected object do not establish a common task.
    with replay.case(
        "peer_unscoped", [save, replay.chat("OK")] * 2, **replay.LEGACY
    ) as c:
        assert join(c, topic="")
        c.ask("Make a report")
        assert c.invoke("createSession", c.state["activeId"])
        assert join(c, topic="")
        c.ask("Make an unrelated report")
        assert len(list(c.book.glob("reports/*.md"))) == 2
        assert "reused" not in wire(c.requests[3])


def boundaries():
    plan = [replay.chat("OK") for _ in range(5)]
    with replay.case("peer_scopes", plan, **replay.LEGACY) as c:
        project = c.state["activeId"]
        assert join(c)
        c.ask("A_PRIVATE")
        assert c.invoke("createSession", project)
        current = c.state["activeProject"]["sessionId"]
        assert join(c)
        assert c.invoke("createSideChat")
        c.ask("side", side=True)
        assert c.invoke("createProject", "Other", str(c.root / "other"))
        assert join(c)
        c.ask("Not the same project")
        assert not state(c)["peers"]
        assert c.invoke("selectSession", project, current)
        assert len(state(c)["peers"]) == 1
        assert c.invoke("archiveSession", project, "")
        assert not state(c)["peers"]
        assert c.invoke("restoreSession", project, "")
        assert c.invoke("selectSession", project, current)
        assert not state(c)["peers"]
        assert c.invoke("updateToolAccess", "read-only")
        assert not c.state["activeProject"].get("coordination")
        assert not join(c)
        c.ask("restricted")
        assert c.invoke("updateToolAccess", "full")
        assert state(c)["mode"] == "off"
        c.ask("full again")
        for r in c.requests[1:]:
            assert "Project coordination (" not in wire(r)
            assert "A_PRIVATE" not in wire(r)
        for i in (1, 3, 4):
            assert "list_peer_work" not in names(c.requests[i])


def lifetime():
    # Sharing is not inherited from a transcript or restored from disk.
    with replay.case("peer_lifetime", [replay.chat("OK")] * 3, **replay.LEGACY) as c:
        project = c.state["activeId"]
        assert join(c, topic="ephemeral-tag")
        answer = c.ask("Make a note")
        key = answer["id"]
        cut = c.invoke("previewThread", key, False)
        assert c.invoke("forkThread", key, False, cut["revision"])
        assert state(c)["mode"] == "off" and not state(c)["peers"]
        c.ask("Continue independently")
        assert "list_peer_work" not in names(c.requests[1])
        assert join(c)
        assert state(c)["peers"][0]["topic"] == "ephemeral-tag"
        c.reopen()
        assert state(c)["mode"] == "off" and not state(c)["peers"]
        assert c.invoke("selectSession", project, "")
        assert state(c)["mode"] == "off"
        c.ask("Resume")
        assert "list_peer_work" not in names(c.requests[2])
        assert "ephemeral-tag" not in wire(c.requests[2])


def files():
    read = tool("read_project_file", path="shared.txt")
    plan = [read, replay.chat("A"), read, replay.chat("B")]
    with replay.case("peer_file", plan, **replay.LEGACY) as c:
        (c.book / "shared.txt").write_text("shared", encoding="utf-8")
        assert join(c, topic="first_file_peer_C74A")
        c.ask("Read it")
        assert c.invoke("createSession", c.state["activeId"])
        assert join(c, topic="second")
        c.ask("Read it too")
        assert "sameFile" not in wire(c.requests[2])
        assert "first_file_peer_C74A" not in wire(c.requests[2])
        assert "sameFile" in wire(c.requests[3])
        assert state(c)["peers"][0]["sameFile"]


def batch():
    # The real script blocks *after* admission. Both chats explicitly request
    # the same approved revision. Count executions, not model assertions.
    with replay.case("peer_batch", [], model="fixture", maxAgents=3, maxDepth=1) as c:
        expert_batch.install(c)
        manifest = c.book / "batch.json"
        data = expert_batch.path_json(manifest)
        data["items"] = data["items"][:1]
        expert_batch.write(manifest, data)
        gate = c.root / "release"
        count = c.root / "count"
        runner = c.book / "convert.py"
        runner.write_text(
            "from pathlib import Path\nimport time\n"
            f"with Path({str(count)!r}).open('a') as f: f.write('run\\n')\n"
            "deadline = time.monotonic() + 25\n"
            f"while not Path({str(gate)!r}).exists():\n"
            "    assert time.monotonic() < deadline\n    time.sleep(0.02)\n"
            + runner.read_text(encoding="utf-8"),
            encoding="utf-8",
        )
        project = c.state["activeId"]
        assert join(c)
        spec = dict(expert_batch.settings(c), timeoutMs=30000)
        try:
            assert c.invoke("startBatch", False, spec)
            running = expert_batch.batch_state(c, {"scanning"})
            assert c.invoke("createSession", project)
            assert join(c, topic="other label")
            spec["sessionId"] = c.state["activeProject"]["sessionId"]
            assert c.invoke("startBatch", False, spec)
            blocked = expert_batch.batch_state(c, {"blocked", "scanning"})
            assert blocked["status"] == "blocked" and not blocked["accepted"]
            assert blocked["shared_batch"]["id"] == running["batch_id"]
            assert state(c)["peers"][0]["batch"]["id"] == running["batch_id"]
            assert c.invoke("selectSession", project, "")
        finally:
            gate.touch()
        assert expert_batch.batch_state(c, {"passed"})["accepted"]
        assert count.read_text().splitlines() == ["run"]
        assert c.invoke("selectSession", project, spec["sessionId"])
        assert state(c)["peers"][0]["batch"]["status"] == "passed"
        # Publication changed the reviewed revision. Never replay its old grant.
        assert not c.invoke("startBatch", False, spec)
        fresh = dict(expert_batch.settings(c), timeoutMs=30000)
        assert fresh["revision"] != spec["revision"]
        assert c.invoke("startBatch", False, fresh), c.notices
        rerun = expert_batch.batch_state(c, {"passed"})
        assert rerun["accepted"] and rerun["batch_id"] != running["batch_id"]
        assert count.read_text().splitlines() == ["run", "run"]


def check():
    live_peers()
    protocol_cards()
    image_cards()
    queued()
    compaction()
    memory()
    objects()
    boundaries()
    lifetime()
    files()
    reports()
    batch()
    print("PASS peer work")


def run(args, model, server=None):
    assert server is not None
    replay.args, replay.server, replay.passed = args, server, set()
    check()


if __name__ == "__main__":
    if "--self-test" not in sys.argv:
        sys.exit("Loopback only; pass --self-test")
    sys.exit(studies.main(run, __doc__))
