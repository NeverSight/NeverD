"""Exercise real workspace image drafts and loopback provider requests."""

from base64 import b64encode
import hashlib
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import struct
import sys
import tempfile
import threading
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Handler, Workspace, protocol_reply


def png(red):
    def part(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    return b"\x89PNG\r\n\x1a\n" + part(
        b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0)
    ) + part(b"IDAT", zlib.compress(bytes([0, red, 0, 0]))) + part(b"IEND", b"")


def check(cli, server, root, protocol):
    print("RUN", protocol, flush=True)
    server.requests, server.times = [], []
    server.plan = [protocol_reply(protocol, "Image received.") for _ in range(9)]
    c = Workspace(cli, server, root)
    settings = dict(protocol=protocol, model="test-vision",
                    url=f"http://127.0.0.1:{server.server_port}/" +
                    ("chat/completions" if protocol == "chat-completions" else protocol),
                    timeoutSeconds=15, contextTokens=64000, outputTokens=4096)
    if protocol == "chat-completions":
        # The gateway can reject an output field after receiving the image.
        # The retry must carry the same image blocks in the same order.
        settings["completionTokenField"] = "max_tokens"
        server.plan[0] = (400, dict(code="unsupported_parameter", param="max_tokens"))
    files = [b64encode(png(x)).decode() for x in (16, 230)]

    def attach(value, side=False, project=None):
        session = c.side_id if side else c.state["activeProject"]["sessionId"]
        return c.invoke("attachImage", project or c.state["activeId"], session,
                        side, "test.png", value)

    def wire():
        body = server.requests[-1]
        assert "ndImages" not in json.dumps(body)
        items = body["input" if protocol == "responses" else "messages"]
        users = [m["content"] for m in items if m.get("role") == "user"]
        def images(parts):
            found = []
            for b in parts if isinstance(parts, list) else []:
                if b["type"] in ("text", "input_text"):
                    assert b["type"] == ("input_text" if protocol == "responses" else "text")
                    continue
                if protocol == "messages":
                    assert b["type"] == "image" and b["source"]["media_type"] == "image/png"
                    found.append(b["source"]["data"])
                else:
                    if protocol == "responses":
                        assert b["type"] == "input_image"
                        url = b["image_url"]
                    else:
                        assert b["type"] == "image_url"
                        url = b["image_url"]["url"]
                    assert url.startswith("data:image/png;base64,")
                    found.append(url.split(",", 1)[1])
            return found
        return [images(parts) for parts in users]

    try:
        c.create(dict(settings))
        assert not attach("invalid")
        assert not attach(files[0], project="other")
        assert attach(files[0]) and attach(files[0])
        assert len(c.state["draftContext"]) == 1, c.state["draftContext"]
        assert c.invoke("swapDraft", False, 0)
        assert not c.state["draftContext"]
        assert c.invoke("swapDraft", False, 0)
        assert len(c.state["draftContext"]) == 1
        assert attach(files[1])
        c.reopen()
        assert len(c.state["draftContext"]) == 2
        c.invoke("removeContext", 0, False)
        assert len(c.state["draftContext"]) == 1
        store = c.book / ".nd-harness/attachments/images"
        assert len(list(store.glob("*.png"))) == 1
        c.ask("")
        assert wire()[-1] == [files[1]], wire()
        if protocol == "chat-completions":
            first, retry = server.requests
            assert first["max_tokens"] == retry["max_completion_tokens"]
            assert first["messages"] == retry["messages"]
        assert c.state["contextUsage"].get("imageTokenEstimate") == 1, c.state["contextUsage"]
        assert c.rows[0]["context"][0]["kind"] == "image"
        c.reopen()
        assert c.rows[0]["context"][0]["sha256"] == hashlib.sha256(png(230)).hexdigest()
        assert attach(files[0]) and attach(files[1])
        c.ask("compare both")
        assert wire()[-1] == files, wire()
        assert [files[1]] in wire()[:-1], wire()
        assert c.invoke("createSideChat")
        assert attach(files[0], True)
        c.ask("Side question", side=True)
        assert wire()[-1] == [files[0]], wire()
        for path in c.book.rglob("*"):
            if path.is_file() and path.suffix in (".json", ".jsonl"):
                data = path.read_bytes()
                assert not any(x.encode() in data for x in files), path
        before_queue = len(server.requests)
        server.plan[before_queue] = "wait:" + protocol
        c.submit("Wait for another screenshot.")
        while not c.state["running"]:
            c.read()
        assert attach(files[1])
        assert c.invoke("sendRequest", "")
        assert c.state["pendingInputs"][0]["context"][0]["kind"] == "image"
        while c.state["running"] or c.state["pendingInputs"] or len(server.requests) < before_queue + 2:
            c.read()
        assert wire()[-1] == [files[1]]
        # Keep the newest complete attachment set and omit old image bytes.
        batch = [b64encode(png(i)).decode() for i in range(8)]
        for image in batch:
            assert attach(image)
        assert not attach(files[1])
        c.ask("Eight pictures")
        assert wire()[-1] == batch and sum(map(len, wire())) == 8, wire()
        assert len(list(store.glob("*.png"))) == 10
        server.plan[len(server.requests)] = (400, "image_not_supported")
        assert attach(files[1])
        c.ask("keep on failure", status="failed")
        assert c.state["draft"] == "keep on failure", c.state["draft"]
        assert c.state["draftContext"][0]["kind"] == "image"
        c.reopen()
        assert c.state["draft"] == "keep on failure" and c.state["draftContext"]
        c.invoke("removeContext", 0, False)
        assert c.invoke("updateModelSettings", dict(settings, imageInput="disabled"), "", False, "")
        assert attach(files[1])
        c.invoke("setDraft", "preserve this draft")
        sent = len(server.requests)
        assert not c.invoke("sendRequest", "")
        assert len(server.requests) == sent
        assert c.state["draft"] == "preserve this draft" and c.state["draftContext"]
        assert c.invoke("updateModelSettings", dict(settings, capabilities={"input_modalities": ["text"]}), "", False, "")
        assert not c.invoke("sendRequest", "")
        assert len(server.requests) == sent and c.state["draftContext"]
        assert c.invoke("updateModelSettings", dict(settings, imageInput="enabled"), "", False, "")
        c.invoke("removeContext", 0, False)
        assert len(list(store.glob("*.png"))) == 10
        project = c.state["activeId"]
        original = c.state["activeProject"]["sessionId"]
        assert c.invoke("createSession", project)
        fresh = c.state["activeProject"]["sessionId"]
        assert attach(files[0])
        assert c.invoke("archiveSession", project, original)
        assert c.invoke("deleteSession", project, original)
        assert len(list(store.glob("*.png"))) == 1
        assert c.invoke("restoreSession", project, original) is False
        damaged = next(store.glob("*.png"))
        damaged.write_bytes(b"changed")
        assert not c.invoke("sendRequest", "")
        assert len(server.requests) == sent and c.state["draftContext"]
        damaged.write_bytes(png(16))
        assert c.invoke("deleteSession", project, fresh)
        assert not list(store.glob("*.png"))
        for path in c.book.rglob("*"):
            if path.is_file() and path.suffix in (".json", ".jsonl"):
                data = path.read_bytes()
                assert not any(x.encode() in data for x in files), path
        print("PASS", protocol, len(server.requests), flush=True)
    finally:
        c.close()


def workbench(cli, server, root):
    from uuid import uuid4
    from WorkbenchEvidence import conversation

    server.requests, server.times = [], []
    server.plan = [protocol_reply("responses", "Picture received.") for _ in range(2)]
    workspace = Workspace(cli, server, root)
    workspace.create(dict(protocol="responses", model="vision-test", timeoutSeconds=15,
                          url=f"http://127.0.0.1:{server.server_port}/responses"))
    workspace.close()
    home = root / "home"
    # No analysis tool is invoked. The selected executable is only fingerprinted.
    attachment = root / "attachment.json"
    attachment.write_text("{}", encoding="utf-8")
    binding = dict(project_id="test", epoch="1", loaded=True, input_path=cli,
                   selection_text="selection_marker")
    files = [b64encode(png(x)).decode() for x in (33, 64, 127)]

    def result(request):
        while True:
            reply = until("response")
            if reply["id"] == request:
                return reply["result"]

    with conversation(cli, home, binding) as (invoke, until, ready):
        assert ready["imageInputs"] and ready["session"] == ""
        invoke("prepare", str(attachment))
        until("analysis_ready")
        batch = str(uuid4())
        assert not result(invoke("stageImage", "stale", batch, 0, "a.png", files[0]))
        assert result(invoke("stageImage", "", batch, 0, "a.png", files[0]))
        invoke("sendImages", "", batch, 2, "send", "incomplete", binding, None)
        assert not until("error")["running"]
        assert result(invoke("stageImage", "", batch, 0, "a.png", files[0]))
        assert result(invoke("stageImage", "", batch, 1, "b.png", "invalid"))
        refused = invoke("sendImages", "", batch, 2, "send", "invalid", binding, None)
        assert "PNG" in until("error")["text"]
        assert result(refused) is False
        assert not server.requests and not list((home / "workbench").rglob("*.png"))

        batch = str(uuid4())
        for index, image in enumerate(files[:2]):
            invoke("stageImage", "", batch, index, f"{index}.png", image)
        invoke("sendImages", "", batch, 2, "send", "", binding, None)
        second = str(uuid4())
        invoke("stageImage", "", second, 0, "follow.png", files[2])
        queued = invoke("sendImages", "", second, 1, "queue", "next", binding, None)
        user = until("messages")["entries"][0]
        assert user["role"] == "user" and user["text"] == ""
        assert user["canResend"]
        assert len(user["images"]) == 2 and "context" not in user
        assert all(set(item) == {"key", "title"} for item in user["images"])
        old = user["images"][0]["key"]
        assert result(queued)
        while True:
            state = until("state")
            if len(server.requests) == 2 and not state["running"]:
                break
        for body, expected in zip(server.requests, [files[:2], files[2:]]):
            latest = [m["content"] for m in body["input"] if m.get("role") == "user"][-1]
            assert [i["image_url"].split(",", 1)[1] for i in latest
                    if i["type"] == "input_image"] == expected
            assert "selection_marker" in json.dumps(latest)
        assert result(invoke("readImage", old))["png"] == files[0]
        invoke("newChat", "")
        assert until("chats")["active"]
        assert result(invoke("readImage", old)) == {}
    with conversation(cli, home, binding) as (invoke, until, ready):
        invoke("switchChat", ready["session"], "")
        until("chats")
    with conversation(cli, home, binding) as (invoke, until, ready):
        entry = until("messages")["entries"][0]
        assert result(invoke("readImage", old)) == {}
        key = entry["images"][1]["key"]
        assert result(invoke("readImage", key))["png"] == files[1]
        assert result(invoke("readImage", str(attachment))) == {}
        assert len(server.requests) == 2

        # Add a caption to the original image-only question. The new answer
        # keeps its pictures and selection, not the next question's picture.
        server.plan.append(protocol_reply("responses", "Revised picture."))
        invoke("prepare", str(attachment))
        until("analysis_ready")
        invoke("editAndResend", "", entry["editKey"], "Describe these pictures")
        rows = []
        accepted = False
        while not (accepted and len(rows) == 2 and rows[1].get("editKey")):
            packet = until("messages", "chats")
            if packet["type"] == "messages":
                rows[packet["from"]:] = packet["entries"]
            else:
                assert packet["action"] == "editAndResend" and not packet["active"]
                accepted = True
        assert rows[1]["status"] == "succeeded", rows
        assert rows[1]["replyVersion"] == rows[1]["replyVersionCount"] == 2
        assert len(server.requests) == 3
        prompt = json.dumps(server.requests[-1]["input"])
        assert "Describe these pictures" in prompt and "selection_marker" in prompt
        assert "Picture received." not in prompt and files[2] not in prompt
        assert all(prompt.count(image) == 1 for image in files[:2])
        assert result(invoke("readImage", key)) == {}
        revised = rows[0]["images"][1]["key"]
        assert result(invoke("readImage", revised))["png"] == files[1]

        invoke("selectReplyVersion", "", rows[1]["editKey"], 0)
        prior = until("messages")["entries"]
        assert not until("chats")["active"]
        assert len(prior) == 4 and not prior[0]["text"] and prior[2]["text"] == "next"
        assert len(prior[0]["images"]) == 2 and prior[1]["replyVersion"] == 1
        assert result(invoke("readImage", revised)) == {}
        restored = prior[2]["images"][0]["key"]
        assert result(invoke("readImage", restored))["png"] == files[2]
        assert len(server.requests) == 3
    print("PASS workbench", len(server.requests), flush=True)


if __name__ == "__main__":
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            with tempfile.TemporaryDirectory() as folder:
                workbench(str(Path(sys.argv[1]).resolve()), server, Path(folder))
            for protocol in ("responses", "messages", "chat-completions"):
                with tempfile.TemporaryDirectory() as folder:
                    check(str(Path(sys.argv[1]).resolve()), server, Path(folder), protocol)
        finally:
            server.shutdown()
