#!/usr/bin/env python3
"""No remote service or model key: check both clients and the actual request bodies."""

from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import sys
import tempfile
import threading
from uuid import uuid4

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Handler, Workspace, protocol_reply, response_item
from WorkbenchEvidence import conversation


class Catalog(Handler):
    def do_GET(self):
        assert self.path == "/models", self.path
        self.server.listed += 1
        if self.server.before_list:
            self.server.before_list()
        if self.server.fail_list:
            self.send_response_only(503)
            self.end_headers()
            return
        entry = dict(id="notes-short", context_length=16000, max_output_tokens=1600,
                     effort=dict(supported_levels=["low", "high"], default_level="low"))
        self.send_response_only(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(json.dumps(dict(data=[
            entry, dict(id="morph-dsv41flash-1214"), entry, dict(id="bad\nid"),
        ])).encode())


class MultiProtocol(Handler):
    def do_GET(self):
        assert self.path == "/gateway/v1/models", self.path
        self.send_response(200)
        self.end_headers()
        self.wfile.write(json.dumps(dict(data=[
            dict(id="gemini-named", supported_endpoints=["/v1/responses"]),
            dict(id="gpt-5-bridge", supported_endpoint_types=["openai"]),
            dict(id="opaque", recommended_api="messages"),
            dict(id="gpt-6-probe", recommended_api="responses",
                 supported_protocols=["responses", "chat-completions"]),
        ])).encode())

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        model = request["model"]
        route = "chat/completions" if self.path.endswith("/chat/completions") else self.path.rsplit("/", 1)[-1]
        self.server.requests.append((self.path, request))
        if model in ("gpt-6-disabled", "gpt-6-probe") and route == "responses":
            self.send_response(404)
            body = b'{"error":{"code":"unsupported_endpoint","message":"Unsupported endpoint"}}'
        elif model == "gpt-6-denied":
            self.send_response(403)
            body = b'{"error":{"code":"unsupported_endpoint","message":"Forbidden"}}'
        elif model == "gpt-6-unknown":
            self.send_response(404)
            body = b'{"error":{"code":"model_not_found","message":"No model"}}'
        else:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            body = protocol_reply("chat-completions" if route == "chat/completions" else route, "OK")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def automatic(cli, root, server):
    server.requests = []
    c = Workspace(cli, server, root)
    url = f"http://127.0.0.1:{server.server_port}/gateway/v1/chat/completions"
    settings = dict(protocol="chat-completions", autoProtocol=True,
                    model="gpt-6.3-astra", url=url, reasoningEffort="high")

    def select(model, side=False):
        current = c.state["sideSessionModel" if side else "sessionModel"]
        assert c.invoke("updateSessionModel", dict(
            projectId=current["projectId"], sessionId=current["sessionId"],
            side=side, overrides=dict(model=model))), c.notices

    def ask(model, route, side=False):
        assert c.ask("Reply with OK.", side)["text"] == "OK"
        path, body = server.requests[-1]
        assert path == "/gateway/v1/" + route, (model, path)
        assert body["model"] == model
        assert ("input" in body) == (route == "responses")
        assert ("messages" in body) == (route != "responses")
        assert "anthropic_version" not in body and "autoProtocol" not in body
        if route == "messages":
            assert "system" in body and "max_tokens" in body

    try:
        c.create(dict(settings))
        ask("gpt-6.3-astra", "responses")
        assert c.invoke("createSideChat")
        select("anthropic/claude-sonnet-4", True)
        ask("anthropic/claude-sonnet-4", "messages", True)
        select("deepseek-flash")
        ask("deepseek-flash", "chat/completions")
        ask("anthropic/claude-sonnet-4", "messages", True)
        select("gemini-unknown")
        ask("gemini-unknown", "chat/completions")
        c.invoke("requestModelList", 19, c.state["modelSettings"], "", False)
        while (event := c.read())["type"] != "model_list_resolved":
            pass
        assert not event["text"], event
        for model, route in [("gemini-named", "responses"), ("gpt-5-bridge", "chat/completions"),
                             ("opaque", "messages")]:
            select(model)
            ask(model, route)
        assert len(server.requests) == 8
        select("gpt-6-disabled")
        ask("gpt-6-disabled", "chat/completions")
        assert server.requests[-2][0].endswith("/responses")
        c.reopen()
        before = len(server.requests)
        ask("gpt-6-disabled", "chat/completions")
        assert len(server.requests) == before + 1
        select("gpt-6-denied")
        c.ask("do not retry", status="failed")
        assert len(server.requests) == before + 2
        select("gpt-6-unknown")
        c.ask("missing model", status="failed")
        assert len(server.requests) == before + 3
        # Changing the configured service must not inherit its predecessor's
        # confirmed route, even with the same model ID.
        other = dict(settings, model="gpt-6-disabled", url=url.replace("/gateway", "/partner"))
        assert c.invoke("updateModelSettings", other, "", False, "")
        c.ask("Other gateway")
        assert [p for p, _ in server.requests[-2:]] == [
            "/partner/v1/responses", "/partner/v1/chat/completions"]
        assert c.invoke("updateModelSettings", settings, "", False, "")
        # One rejected protocol on a connection test can be corrected. Only
        # the confirmed route should be used again after reopening.
        probe = dict(c.state["modelSettings"], model="gpt-6-probe",
                     capabilities=dict(recommended_api="responses",
                                       supported_protocols=["responses", "chat-completions"]))
        c.invoke("testConnection", probe, "", False)
        while c.state["testingConnection"]:
            c.read()
        assert "OK" in c.state["connectionStatus"]
        assert [p for p, _ in server.requests[-2:]] == [
            "/gateway/v1/responses", "/gateway/v1/chat/completions"]
        assert c.invoke("updateModelSettings", probe, "", False, "")
        select("gpt-6-probe")
        c.reopen()
        before = len(server.requests)
        ask("gpt-6-probe", "chat/completions")
        assert len(server.requests) == before + 1
        select("claude-test")
        assert c.invoke("updateModelSettings", dict(settings, autoProtocol=False), "", False, "")
        ask("claude-test", "chat/completions")
        # Pasting a full endpoint must preserve its path prefix even when
        # the chosen fallback and the effective wire format both differ.
        custom = dict(settings, protocol="messages", model="gpt-5.4",
                      url=url.replace("/gateway/v1/", "/custom/"))
        assert c.invoke("updateModelSettings", custom, "", False, "")
        c.ask("Try the custom prefix")
        assert server.requests[-1][0] == "/custom/responses"
        assert not c.invoke("updateModelSettings", dict(custom, autoProtocol=False),
                            "", False, "")
        assert c.invoke("updateModelSettings", settings, "", False, "")
    finally:
        c.close()
    context = dict(loaded=True, epoch="1", project_id="workbench", input_path=cli)
    descriptor = root / "test.json"
    descriptor.write_text("{}", encoding="utf-8")
    with conversation(cli, root / "home", context) as (invoke, until, ready):
        invoke("setSessionModel", ready["session"], dict(model="claude-workbench"))
        until("model_options")
        invoke("prepare", str(descriptor))
        until("analysis_ready")
        invoke("send", "Reply with OK.", context)
        while until("state")["running"]:
            pass
        assert server.requests[-1][0] == "/gateway/v1/messages"
        assert server.requests[-1][1]["model"] == "claude-workbench"


class Replies(list):
    """Hold the first turn while the user queues a second and changes chats."""

    def __init__(self):
        super().__init__(dict(status="completed", output=[response_item(f"Note {i}.")])
                         for i in range(6))
        self.started = threading.Event()
        self.resume = threading.Event()

    def __getitem__(self, index):
        if index == 0:
            self.started.set()
            assert self.resume.wait(20)
        return super().__getitem__(index)


def standalone(cli, root, server):
    c = Workspace(cli, server, root)
    global_pick = ("notes-default", "low")
    personal = ("notes-first", "high")
    changed = ("notes-current", "medium")

    def choice(side=False):
        return c.state["sideSessionModel" if side else "sessionModel"]

    def update(side=False, **overrides):
        options = choice(side)
        return dict(projectId=options["projectId"], sessionId=options["sessionId"],
                    side=side, overrides=overrides)

    def select(side=False, **overrides):
        assert c.invoke("updateSessionModel", update(side, **overrides)), c.notices
        assert choice(side)["overrides"] == overrides

    def check(pair, side=False):
        options = choice(side)
        assert (options["model"], options["effort"]) == pair, options

    def wire():
        return [(r["model"], r.get("reasoning", {}).get("effort")) for r in server.requests]

    try:
        c.create(dict(protocol="responses", model=global_pick[0], reasoningEffort=global_pick[1],
                      timeoutSeconds=45, url=f"http://127.0.0.1:{server.server_port}/responses"))
        project = c.state["activeId"]
        check(global_pick)
        first = choice()["sessionId"]
        assert first == "" and not choice()["overrides"]
        for bad in (dict(model="  "), dict(model=123), dict(effort="invalid"),
                    dict(url="other"), dict(credentialId="other")):
            assert not c.invoke("updateSessionModel", update(**bad))
        assert not c.invoke("updateSessionModel", {"overrides": {}})
        check(global_pick)
        # A failed local write must leave both profile and visible picks intact.
        choices = root / "home" / "session-models"
        choices.write_text("not a directory", encoding="utf-8")
        try:
            assert not c.invoke("updateSessionModel", update(model="unwritable"))
            check(global_pick)
            assert not choice()["overrides"]
        finally:
            choices.unlink()
        c.submit("Note the date of the meeting.")
        assert server.plan.started.wait(10), c.notices
        c.submit("List the books mentioned.")
        assert len(c.state["pendingInputs"]) == 1
        select(model=personal[0], effort=personal[1])
        check(personal)
        stale = update(model="stale")
        assert c.invoke("createSession", project)
        second = choice()["sessionId"]
        assert second and not choice()["overrides"]
        check(global_pick)
        assert not c.invoke("updateSessionModel", stale)
        select(effort="")
        check((global_pick[0], ""))
        saved = dict(c.state["modelSettings"], model=changed[0], reasoningEffort=changed[1])
        assert c.invoke("updateModelSettings", saved, "", False, "")
        check((changed[0], ""))
        server.plan.resume.set()
        assert c.invoke("selectSession", project, first)
        while c.state["running"] or c.state["pendingInputs"] or len(server.requests) < 2:
            c.read()
        check(personal)
        assert wire() == [global_pick, personal], wire()
        assert c.invoke("createSideChat")
        check(changed, True)
        select(True, model="notes-side")
        check(personal)
        check(("notes-side", changed[1]), True)
        c.ask("What time is it?", side=True)
        assert wire()[-1] == ("notes-side", changed[1]), wire()
        c.reopen()
        check(personal)
        check(("notes-side", changed[1]), True)
        c.ask("What books were discussed?")
        assert wire()[-1] == personal, wire()
        assert c.invoke("selectSession", project, second)
        check((changed[0], ""))
        select()
        check(changed)
        c.reopen()
        assert not choice()["overrides"]
        check(changed)
        assert c.invoke("selectSession", project, first)
        check(personal)
        # Changing provider must not send the other provider's model name.
        assert c.invoke("updateModelSettings", dict(saved, url=saved["url"] + "/other"),
                        "", False, "")
        check(changed)
        assert not choice()["overrides"]
        assert c.invoke("updateModelSettings", saved, "", False, "")
        check(personal)
        # Only opening the list contacts the provider. Its supported levels
        # and limits must apply to this ID, not to every chat on that server.
        assert not server.listed
        c.invoke("requestModelList", 8, c.state["modelSettings"], "", False)
        while (event := c.read())["type"] != "model_list_resolved":
            pass
        assert event["requestId"] == 8 and not event["text"], event
        limited = "notes-short"
        assert event["models"][0]["id"] == limited
        assert not c.invoke("updateSessionModel", update(model=limited, effort="max"))
        check(personal)
        select(model=limited)
        # The global medium level is not offered by this ID. Never send it.
        check((limited, ""))
        assert choice()["overrides"] == dict(model=limited)
        select(model=limited, effort="high")
        assert choice()["levels"] == ["", "low", "high"]
        assert choice(True)["model"] == "notes-side" and "max" in choice(True)["levels"]
        c.reopen()
        check((limited, "high"))
        assert choice()["levels"] == ["", "low", "high"]
        select(model=limited, effort="low")
        c.ask("Give the date only.")
        assert wire()[-1] == (limited, "low")
        assert server.requests[-1]["max_output_tokens"] <= 1600
        assert server.listed == 1
        select()
        check(changed)
        assert "max" in choice()["levels"]
    finally:
        server.plan.resume.set()
        c.close()


def workbench(cli, root, server):
    home = root / "home"
    config = (home / "config.json").read_bytes()
    note = root / "demo.txt"
    note.write_text("Local test", encoding="utf-8")
    context = dict(input_path=str(note), project_path="", loaded=True, epoch="1",
                   project_id="model-test")
    local = dict(model="notes-workbench", effort="high")
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["sessionModelControls"] and ready["session"] == ""
        assert ready["sessionModel"]["overrides"] == {}
        assert ready["options"]["model"] == "notes-current"
        assert ready.get("chatModelList")
        assert ready["sessionModel"]["globalLevels"] == ready["options"]["levels"]
        assert "max" in ready["sessionModel"]["manualLevels"]
        before = server.listed
        invoke("modelOptions")
        until("model_options")
        # Reading the saved IDs and a stale chat cannot contact the provider.
        invoke("listChatModels", "stale", 1)
        stale = until("chat_models")
        assert stale == dict(type="chat_models", requestId=1, models=[], failed=True), stale
        assert server.listed == before
        # Simulate changing the saved connection while the first list is in
        # flight. A reply for the old profile must never populate this chat.
        changed = json.loads(config)
        changed["model"]["model"] = "other-model"
        path = home / "config.json"
        server.before_list = lambda: path.write_text(json.dumps(changed), encoding="utf-8")
        try:
            invoke("listChatModels", "", 2)
            assert until("chat_models") == dict(
                type="chat_models", requestId=2, failed=True, models=[])
        finally:
            server.before_list = None
            path.write_bytes(config)
        invoke("listChatModels", "", 3)
        result = until("chat_models")
        # Only ID, local family label and supported effort choices cross
        # the bridge. The connection, raw metadata and errors remain private.
        assert result == dict(type="chat_models", requestId=3, failed=False, models=[
            dict(id="notes-short", levels=["", "low", "high"]),
            dict(id="morph-dsv41flash-1214", displayName="DeepSeek V4.1 Flash")]), result
        assert server.listed == before + 2
        # A failed explicit refresh doesn't turn a selected restricted model
        # into a typed ID with no known limits.
        server.fail_list = True
        try:
            invoke("listChatModels", "", 4)
            assert until("chat_models") == dict(
                type="chat_models", requestId=4, failed=True, models=[])
        finally:
            server.fail_list = False
        assert not (home / "workbench").exists()
        limited = dict(model="notes-short", effort="high")
        invoke("setSessionModel", "", limited)
        assert until("model_options")["options"]["levels"] == ["", "low", "high"]
        invoke("setSessionModel", "", dict(limited, effort="max"))
        assert not until("error")["fatal"]
        invoke("cancelChatModels")
        invoke("setSessionModel", "", dict(limited, effort=""))
        # Editing just the effort in a preview must not erase catalog limits.
        saved = until("model_options")
        assert saved["options"] == dict(model="notes-short", effort="", levels=["", "low", "high"])
        invoke("setSessionModel", "", local)
        result = until("model_options")
        assert result["sessionModel"]["overrides"] == local
        assert result["options"]["model"] == local["model"]
        assert not (home / "workbench").exists()
        invoke("newChat", "")
        result = until("chats")
        second = result["active"]
        assert result["sessionModel"]["overrides"] == {}
        assert result["options"]["model"] == "notes-current"
        invoke("setSessionModel", "", local)
        assert not until("error")["fatal"]
        invoke("setSessionModel", second, {"url": "other"})
        assert not until("error")["fatal"]
        invoke("switchChat", second, "")
        assert until("chats")["sessionModel"]["overrides"] == local

    # Another file can have the same contents and the same empty first ID.
    # Neither the local settings nor the destructive action can cross over.
    twin = root / "other.txt"
    twin.write_bytes(note.read_bytes())
    other = dict(context, input_path=str(twin), project_id="other")
    with conversation(cli, home, other) as (invoke, until, ready):
        assert not ready["sessionModel"]["overrides"]
        invoke("renameChat", "", "Keep me")
        until("chats")
        invoke("setSessionModel", "", {"model": "private"})
        assert until("model_options")["options"]["model"] == "private"
    with conversation(cli, home, context) as (invoke, until, ready):
        invoke("modelOptions")
        result = until("model_options")
        assert result["sessionModel"]["overrides"] == local
        invoke("setSessionModel", "", {})
        assert until("model_options")["options"]["effort"] == "medium"
        assert ready["historyControls"]
        invoke("setSessionModel", "", local)
        until("model_options")
        invoke("pinChat", "", True)
        assert until("chats")["items"][0]["pinned"]
        invoke("deleteChat", second, "")
        assert not until("error")["fatal"]
        invoke("deleteChat", "", "absent")
        assert not until("error")["fatal"]
        # The confirmation describes the exact set, not any later additions.
        for stale in ([""], [second, second], ["", None], []):
            invoke("clearChats", "", stale)
            assert not until("error")["fatal"]
        invoke("listChats")
        assert len(until("chats")["items"]) == 2
        invoke("deleteChat", "", second)
        state = until("chats")
        assert state["active"] == "" and len(state["items"]) == 1
        assert state["sessionModel"]["overrides"] == local
        invoke("deleteChat", "", "")
        state = until("chats")
        fresh = state["active"]
        assert fresh not in ("", second) and len(state["items"]) == 1
        assert state["sessionModel"]["overrides"] == {}
        invoke("renameChat", fresh, "Personal note")
        until("chats")
        invoke("pinChat", fresh, True)
        until("chats")
        invoke("newChat", fresh)
        before_clear = until("chats")
        third = before_clear["active"]

        # A failure on the second chat must restore the first chat's files
        # as well as its pin. Only the disposable fixture is modified here.
        router, = (home / "workbench").glob(f"*/.nd-harness/sessions/{fresh}/router")
        original = (router / "conversation.json").read_bytes()
        blocked = router.parent.parent / third / "router" / "usage-receipts.jsonl"
        blocked.mkdir(parents=True)
        try:
            invoke("clearChats", third, [fresh, third])
            assert not until("error")["fatal"]
            assert (router / "conversation.json").read_bytes() == original
            invoke("listChats")
            assert until("chats")["items"] == before_clear["items"]
        finally:
            blocked.rmdir()
        invoke("clearChats", third, [fresh, third])
        state = until("chats")
        blank = state["active"]
        assert blank not in (fresh, third, "")
        assert state["items"] == [dict(id=blank, title="", number=1, pinned=False)]
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["session"] == blank
        invoke("listChats")
        assert until("chats")["items"] == state["items"]
    with conversation(cli, home, other) as (invoke, until, ready):
        assert ready["title"] == "Keep me"
        assert ready["options"]["model"] == "private"
    assert (home / "config.json").read_bytes() == config


def local_preferences(cli, root):
    # Metadata and preferences for this binding do not require a configured
    # model, a worker attachment, or opening a standalone investigation.
    home = root / "preferences"
    home.mkdir()
    note = root / "first.txt"
    note.write_text("Local test", encoding="utf-8")
    context = dict(input_path=str(note), project_path="", loaded=True, epoch="1",
                   project_id="prompt-test")
    blank = dict(text="", replace=False)
    file_rule = dict(text="Write short paragraphs.", replace=False)
    chat_rule = dict(text="Answer in Italian.", replace=True)
    initial = dict(file=blank, chat=blank)
    both = dict(file=file_rule, chat=chat_rule)
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["localPromptControls"] and ready["archiveControls"]
        assert ready["chatRowControls"]
        # An out-of-date Queue click must never turn into a new send or
        # create a workbench. Even the original (empty) session key is exact.
        assert ready["queueControls"] and ready["steeringControls"]
        for mode in ("queue", "steer", "invalid"):
            invoke("followUp", "", mode, "Follow up", context)
            assert not until("error")["running"]
        invoke("followUp", "", "steer", "No turn", context, "old-run")
        assert not until("error")["running"]
        invoke("steerQueued", "", "stale", "old-run")
        assert not until("error")["running"]
        invoke("changeQueue", "", "resume", "stale", "")
        assert not until("error")["running"]
        invoke("chatPrompts", "")
        assert until("chat_prompts")["layers"] == initial
        assert not (home / "workbench").exists()
        invoke("setChatPrompts", "", initial, both)
        assert until("chat_prompts")["layers"] == both
        # Reject stale editors, unknown fields and empty replacement layers.
        for before, after in [(initial, initial), (both, dict(both, **{"global": chat_rule})),
                              (both, dict(file=blank, chat=dict(text="  ", replace=True)))]:
            invoke("setChatPrompts", "", before, after)
            assert not until("error")["fatal"]
        invoke("newChat", "")
        second = until("chats")["active"]
        invoke("chatPrompts", second)
        assert until("chat_prompts")["layers"] == dict(file=file_rule, chat=blank)
        invoke("setChatPrompts", "", both, initial)
        assert not until("error")["fatal"]
        # Right-click a *different* visible row. An empty target here is
        # the original conversation, not shorthand for the active one.
        invoke("renameChat", second, "Reference notes", "")
        assert until("chats")["active"] == second
        invoke("pinChat", second, True, "")
        state = until("chats")
        assert state["active"] == second
        assert state["items"][0] == dict(id="", title="Reference notes", number=1, pinned=True)
        invoke("chatPrompts", second, "")
        inspected = until("chat_prompts")
        assert inspected["session"] == second and inspected["target"] == ""
        assert inspected["layers"] == both
        # An inactive-row editor cannot reset the entire file's instructions.
        invoke("setChatPrompts", second, both, initial, "")
        assert not until("error")["fatal"]
        other = dict(file=file_rule, chat=dict(text="Review this conversation only.", replace=False))
        invoke("setChatPrompts", second, both, other, "")
        assert until("chat_prompts")["layers"] == other
        invoke("chatPrompts", second)
        assert until("chat_prompts")["layers"] == dict(file=file_rule, chat=blank)
        invoke("setChatPrompts", second, both, other, "")
        assert not until("error")["fatal"]
        invoke("setChatPrompts", second, other, both, "")
        assert until("chat_prompts")["layers"] == both
        invoke("archiveChat", second, "")
        result = until("chats")
        assert result["active"] == second
        assert [row["id"] for row in result["items"]] == [second]
        for target in ["", "not-a-chat"]:
            for op, args in [("chatPrompts", []), ("setChatPrompts", [both, other]),
                             ("pinChat", [False]), ("renameChat", ["Not visible"])]:
                invoke(op, second, *args, target)
                assert not until("error")["fatal"]
        invoke("chatPrompts", "", second)
        assert not until("error")["fatal"]
        invoke("deleteChat", second, "")
        assert not until("error")["fatal"]
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["session"] == second and "layers" not in ready
        invoke("listArchivedChats")
        result = until("chats")
        assert [row["id"] for row in result["items"]] == [""]
        assert set(result["items"][0]) == {"id", "title", "number", "pinned"}
        invoke("restoreChat", second, "")
        assert until("chats")["active"] == second
        invoke("archiveChat", second, second)
        assert until("chats")["active"] == ""
        invoke("chatPrompts", "")
        assert until("chat_prompts")["layers"] == both
        invoke("setChatPrompts", "", both, initial)
        assert until("chat_prompts")["layers"] == initial
        # Even the last visible chat can be archived without losing drafts
        # from the other rows or reusing an archived ID.
        invoke("archiveChat", "", "")
        fresh = until("chats")["active"]
        assert fresh and fresh != second
        invoke("listArchivedChats")
        assert {row["id"] for row in until("chats")["items"]} == {"", second}
        invoke("setChatPrompts", fresh, initial, both)
        assert until("chat_prompts")["layers"] == both
        invoke("deleteChat", fresh, fresh)
        replacement = until("chats")["active"]
        invoke("chatPrompts", replacement)
        assert until("chat_prompts")["layers"] == dict(file=file_rule, chat=blank)
        path, = (home / "workbench-prompts").glob("*.json")
        assert chat_rule["text"] not in path.read_text(encoding="utf-8")
    twin = root / "twin.txt"
    twin.write_bytes(note.read_bytes())
    with conversation(cli, home, dict(context, input_path=str(twin))) as (invoke, until, _):
        invoke("chatPrompts", "")
        assert until("chat_prompts")["layers"] == initial
        invoke("listArchivedChats")
        assert not until("chats")["items"]
    assert not (home / "config.json").exists()


def workbench_drafts(cli, root):
    home = root / "drafts"
    home.mkdir()
    note = root / "local-draft.txt"
    note.write_text("A note", encoding="utf-8")
    context = dict(input_path=str(note), project_path="", loaded=True, epoch="1",
                   project_id="draft-test")
    draft = "分段 📝\nOnly in this chat."
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["localDraftControls"] and not ready["hasSavedDraft"]
        for key, text, cursor in (("not-active", draft, 2), ("", draft, -1),
                                  ("", "a", 2), ("", " ", 0)):
            invoke("saveChatDraft", key, text, cursor, False)
            assert not until("error")["running"]
        assert not (home / "workbench").exists()
        invoke("saveChatDraft", "", draft, 5, False)
        result = until("chat_draft")
        assert result["hasSavedDraft"] and "text" not in result
        invoke("saveChatDraft", "", "Refuse silent replacement", 2, False)
        assert not until("error")["running"]
        invoke("newChat", "")
        result = until("chats")
        second = result["active"]
        assert second and not result["hasSavedDraft"] and "Only in" not in json.dumps(result)
        for action in ("restoreChatDraft", "clearChatDraft"):
            invoke(action, "")
            assert not until("error")["running"]
        invoke("switchChat", second, "")
        assert until("chats")["hasSavedDraft"]
    path, = (home / "workbench").glob("*/.nd-harness/router/conversation.json")
    state = json.loads(path.read_text(encoding="utf-8"))
    assert state["stashedDraft"] == dict(text=draft, cursor=5, context=[])
    assert not state["messages"] and not state.get("draft")
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["hasSavedDraft"] and "Only in" not in json.dumps(ready)
        invoke("listChats")
        assert "Only in" not in json.dumps(until("chats"))
        invoke("restoreChatDraft", "")
        saved = until("chat_draft")
        assert saved["text"] == draft and saved["cursor"] == 5
        assert saved["hasSavedDraft"] and "context" not in saved
        invoke("saveChatDraft", "", "Revised", 3, True)
        assert until("chat_draft")["hasSavedDraft"]
    # Two read-only previews. A stale removal must not delete the other
    # window's replacement when the first window acquires the writer lock.
    with conversation(cli, home, context) as (invoke, until, ready):
        with conversation(cli, home, context) as (other, wait, _):
            other("saveChatDraft", "", "Keep this one", 3, True)
            assert wait("chat_draft")["hasSavedDraft"]
        invoke("clearChatDraft", "")
        assert not until("error")["running"]
    with conversation(cli, home, context) as (invoke, until, ready):
        invoke("restoreChatDraft", "")
        assert until("chat_draft")["text"] == "Keep this one"
        invoke("clearChatDraft", "")
        assert not until("chat_draft")["hasSavedDraft"]
    assert "stashedDraft" not in json.loads(path.read_text(encoding="utf-8"))
    assert not (home / "settings.json").exists()


def workbench_copies(cli, root):
    home = root / "copies"
    home.mkdir()
    note = root / "copy.txt"
    note.write_text("A note", encoding="utf-8")
    context = dict(input_path=str(note), project_path="", loaded=True, epoch="1",
                   project_id="copy-test")
    with conversation(cli, home, context) as (invoke, until, _):
        invoke("renameChat", "", "Original")
        until("chats")
    # A local saved transcript, no live analysis or provider. Hidden fields
    # are deliberately distinguishable from the public question and reply.
    path, = (home / "workbench").glob("*/.nd-harness/router/conversation.json")
    transcript = json.loads(path.read_text(encoding="utf-8"))
    def row(role, text, status):
        return dict(role=role, text=text, status=status, id=str(uuid4()), objectId="",
                    createdAt="2026-01-01T12:00:00.000Z")
    messages = [row("user", "First question", "saved"),
                row("assistant", "First reply", "succeeded"),
                row("user", "Second question", "saved"),
                row("assistant", "Second reply", "succeeded")]
    messages[0]["context"] = [dict(kind="selection", title="Note", text="Not inherited")]
    messages[1]["runId"] = str(uuid4())
    messages[1]["turnUsage"] = dict(
        elapsedMs=5321, input=432, output=11, hasExecution=False, contextAttempts=[{"private": 1}],
        effort={"level": "high", "reason": "manual", "judgeModel": "private"},
        phases={"answer": {"requests": 1, "input": 432, "private": "secret"}},
    )
    transcript["messages"] = messages
    path.write_text(json.dumps(transcript), encoding="utf-8")
    totals = dict(requests=3, titles=1, unknown=1, failed=0, cutoffs=0,
                  input=128, output=16)
    path.with_name("session-usage.json").write_text(
        json.dumps(dict(version=1, **totals, private="Not a counter")), encoding="utf-8")
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["threadControls"] and ready["steeringControls"]
        visible = until("messages")["entries"]
        assert ready.get("usageControls")
        invoke("chatUsage", "")
        assert until("response")["result"] == {"session": "", "totals": totals}
        invoke("chatUsage", "different")
        assert not until("error")["fatal"]
        assert until("response")["result"] is False
        assert all(not {"id", "context", "createdAt"}.intersection(row) for row in visible)
        usage = visible[1]["turnUsage"]
        assert usage["elapsedMs"] == 5321 and usage["input"] == 432 and usage["output"] == 11
        assert usage["hasExecution"] is False
        assert usage["effort"] == {"level": "high", "reason": "manual"}
        assert usage["phases"] == {"answer": {"requests": 1, "input": 432}}
        assert "private" not in json.dumps(visible) and "contextAttempts" not in usage
        for session, key in [("", messages[1]["id"]), ("", visible[0]["editKey"]),
                             ("wrong", visible[1]["editKey"])]:
            invoke("forkChat", session, key)
            assert not until("error")["fatal"]
        invoke("forkChat", "", visible[1]["editKey"])
        copy = until("chats")["active"]
        assert copy
        invoke("rewindChat", copy, visible[2]["editKey"])
        assert not until("error")["fatal"]
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["session"] == copy
        first = until("messages")["entries"]
        assert [m["text"] for m in first] == ["First question", "First reply"]
        assert all(not m.get("runId") for m in first)
        invoke("chatUsage", copy)
        assert until("response")["result"] == {"session": copy, "totals": {}}
        invoke("switchChat", copy, "")
        until("chats")
    with conversation(cli, home, context) as (invoke, until, ready):
        original = until("messages")["entries"]
        assert [m["text"] for m in original] == [m["text"] for m in messages]
        invoke("rewindChat", "", original[2]["editKey"])
        rewind = until("chats")["active"]
        assert rewind and rewind != copy
        invoke("switchChat", rewind, "")
        until("chats")
    for created in (copy, rewind):
        target = path.parent.parent / "sessions" / created / "router"
        for name in ("conversation", "context"):
            saved = (target / (name + ".json")).read_text(encoding="utf-8")
            assert "Not inherited" not in saved and messages[1]["runId"] not in saved
            assert "First reply" in saved and "Second reply" not in saved
    # Storage and edit handles stay in commit order. The matching follow-up
    # and brief reply must *display* above the revised answer, also on reopen.
    # The wording alone cannot tell the question from its update.
    messages.insert(2, dict(row("user", "First question", "saved"),
                            inputKind="steer", steerReply="Noted."))
    transcript["messages"] = messages
    path.write_text(json.dumps(transcript), encoding="utf-8")
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["session"] == ""
        public = until("messages")["entries"]
        assert [item["text"] for item in public] == [
            "First question", "First question", "First reply", "Second question", "Second reply"]
        assert public[1]["steerReply"] == "Noted." and public[1].get("editKey")
        assert ready.get("replyControls")
        assert [row.get("canResend", False) for row in public] == [True, True, False, True, False]
        assert messages[2]["id"] not in json.dumps(public)
        key = public[1]["editKey"]
        assert key != public[0]["editKey"]
        # Local edits never grant permission to send to an unprepared runtime.
        invoke("editAndResend", "", key, "New correction")
        assert not until("error")["fatal"]
        # The new edit handle must not also offer a rewind to the middle of a turn.
        invoke("rewindChat", "", key)
        assert not until("error")["fatal"]
        invoke("editMessage", "", key, "Updated correction")
        delta = until("messages")
        changed = delta["entries"][1 - delta["from"]]
        assert changed["text"] == "Updated correction" and changed["edited"]
        assert changed["steerReply"] == "Noted." and changed["editKey"] != key
        assert delta["entries"][2 - delta["from"]]["text"] == "First reply"
        until("chats")
        invoke("editMessage", "", key, "Stale")
        assert not until("error")["fatal"]
        invoke("editMessage", "", public[2]["editKey"], "Revised")
        delta = until("messages")
        assert delta["entries"][2 - delta["from"]]["text"] == "Revised"
    with conversation(cli, home, context) as (_, until, ready):
        assert ready["session"] == ""
        public = until("messages")["entries"]
        assert [item["text"] for item in public] == [
            "First question", "Updated correction", "Revised", "Second question", "Second reply"]
        assert public[1]["inputKind"] == "steer" and public[1]["edited"]
        assert public[1]["steerReply"] == "Noted." and public[1]["editKey"] != key
    # A cold preview can switch answer versions without reading a model key
    # or attaching the workbench. Only the active continuation is published.
    earlier = [row("user", "Old wording", "saved"), row("assistant", "Old reply", "succeeded")]
    transcript = json.loads(path.read_text(encoding="utf-8"))
    transcript.update(version=3, messages=earlier + transcript["messages"],
                      replyIndex=[dict(id=messages[0]["id"], current=1, lengths=[2, 0])])
    path.write_text(json.dumps(transcript), encoding="utf-8")
    with conversation(cli, home, context) as (invoke, until, ready):
        current = until("messages")["entries"]
        assert len(current) == 5 and current[2]["replyVersion"] == current[2]["replyVersionCount"] == 2
        assert "Old wording" not in json.dumps(current)
        assert all("replyQuestionId" not in entry and "id" not in entry for entry in current)
        answer = current[2]["editKey"]
        for session, handle, version in [
            ("wrong", answer, 0), ("", current[0]["editKey"], 0), ("", messages[1]["id"], 0),
            ("", answer, -1), ("", answer, 1), ("", answer, 2), ("", answer, 0.5),
        ]:
            invoke("selectReplyVersion", session, handle, version)
            assert not until("error")["fatal"]
        # A pending effect belongs to this continuation. Don't replace the
        # actionable reason with a second, generic stale-handle error.
        router = path.with_name("context.json")
        router.write_text(json.dumps({"groups": [{"pendingReport": {}}]}), encoding="utf-8")
        invoke("selectReplyVersion", "", answer, 0)
        failure = until("error")
        assert not failure["fatal"] and "pending action" in failure["text"], failure
        router.unlink()
        invoke("selectReplyVersion", "", answer, 0)
        old = until("messages")["entries"]
        assert [entry["text"] for entry in old] == ["Old wording", "Old reply"]
        assert old[1]["replyVersion"] == 1 and old[1]["replyVersionCount"] == 2
        switched = until("chats")
        assert switched["active"] == "" and switched["action"] == "selectReplyVersion"
        invoke("selectReplyVersion", "", answer, 1)
        assert not until("error")["fatal"]
    with conversation(cli, home, context) as (invoke, until, ready):
        old = until("messages")["entries"]
        assert old[1]["replyVersion"] == 1
        invoke("selectReplyVersion", "", old[1]["editKey"], 1)
        restored = until("messages")["entries"]
        assert [entry["text"] for entry in restored] == [entry["text"] for entry in current]
        assert restored[2]["replyVersion"] == 2 and restored[2]["editKey"] != answer
        assert until("chats")["active"] == ""
    assert not (home / "config.json").exists()


if __name__ == "__main__":
    cli = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory() as tmp, ThreadingHTTPServer(("127.0.0.1", 0), MultiProtocol) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            automatic(cli, Path(tmp), server)
        finally:
            server.shutdown()
            thread.join()
    with tempfile.TemporaryDirectory() as tmp, ThreadingHTTPServer(("127.0.0.1", 0), Catalog) as server:
        server.listed = 0
        server.before_list = None
        server.fail_list = False
        server.plan = Replies()
        server.requests, server.times = [], []
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            standalone(cli, Path(tmp), server)
            workbench(cli, Path(tmp), server)
            local_preferences(cli, Path(tmp))
            workbench_drafts(cli, Path(tmp))
            workbench_copies(cli, Path(tmp))
        finally:
            server.shutdown()
            thread.join()
    print("Chat choices, protocol selection, per-model limits, queue, restart and workbench history isolation passed.")
