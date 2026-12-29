#!/usr/bin/env python3
"""Exercise the CLI and workspace auth boundary without providers or a keychain."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
from uuid import uuid4

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Workspace


def check(cli, root):
    home = root / "home"

    def command(provider, action, *args):
        return subprocess.run(
            [cli, provider, action, "--data-dir", str(home), "--language", "en", *args],
            capture_output=True, text=True, encoding="utf-8", timeout=10,
        )

    for provider in ("grok", "opencode-go"):
        assert command(provider, "use").returncode == 1
        assert "not connected" in command(provider, "status").stdout
    status = command("grok", "status")
    assert status.returncode == 0 and "not connected" in status.stdout.lower(), status
    assert not (home / "config.json").exists()
    assert command("grok", "login", "--prompt", "not-a-login").returncode == 2
    assert command("grok", "logout").returncode == 0
    ws = Workspace(cli, None, root)
    try:
        ws.open()
        assert ws.state["subscriptionLogin"]["status"] == "idle"
        assert not ws.state["savedSubscriptions"]
        assert not ws.state["savedApiSettings"]
        ws.invoke("beginSubscriptionLogin", "unregistered")
        assert ws.state["subscriptionLogin"]["status"] == "failed"
        ws.invoke("cancelSubscriptionLogin")
        initial = ws.state["modelSettings"]
        assert "subscription" not in initial
        assert "credentialId" not in initial
        model = dict(initial, model="local", url="http://127.0.0.1:1/v1")
        # Older API clients omit this optional field. The settings sheet
        # explicitly sends an empty subscription. Both mean API mode.
        assert ws.invoke("updateModelSettings", model, "", False, "")
        assert ws.invoke("updateModelSettings", model | {"subscription": ""}, "", False, "")
        previous = (home / "config.json").read_bytes()
        # Neither a model form nor a project can grant subscription access by
        # sending arbitrary fields, URLs, tokens, or a credential reference.
        proposed = dict(model, subscription="grok", model="grok-4.7",
                        url="https://api.x.ai/v1", credentialId=str(uuid4()),
                        access_token="test-access", refresh_token="test-refresh")
        for change in ({}, {"url": model["url"]}, {"protocol": "messages"},
                       {"subscription": None}, {"subscription": True},
                       {"subscription": "opencode-go"}, {"subscription": "unknown"}):
            assert not ws.invoke("updateModelSettings", proposed | change, "", False, "")
        assert not ws.invoke("updateModelSettings", proposed, "fake-key", False, "")
        assert not ws.invoke("updateModelSettings", proposed, "", True, "")
        ws.invoke("testConnection", proposed, "", False)
        assert ws.state["connectionStatus"] and not ws.state["testingConnection"]
        assert "test-access" not in json.dumps(ws.state)
        ws.invoke("cancelSubscriptionLogin")
        assert ws.state["subscriptionLogin"]["status"] == "idle"
        assert ws.state["modelSettings"]["model"] == "local"
        assert (home / "config.json").read_bytes() == previous
        assert command("grok", "login").returncode == 1  # workspace already owns agent.lock
    finally:
        ws.close()
    assert command("grok", "logout").returncode == 0
    assert (home / "config.json").read_bytes() == previous
    # A configured subscription is displayable without reading its keychain
    # entry. Do not fetch, test, refresh or delete the synthetic reference.
    file = home / "config.json"
    config = json.loads(previous)
    original = config["model"]
    subscription = dict(original, subscription="grok", model="grok-4.7",
                        url="https://api.x.ai/v1", credentialId=str(uuid4()),
                        followModelContext=False)
    go = dict(subscription, subscription="opencode-go", model="kimi-k3", protocol="chat-completions",
              url="https://opencode.ai/inference/go", credentialId=str(uuid4()))
    config.update(model=subscription, beforeSubscription=original, savedSubscriptions={"opencode-go": go})
    file.write_text(json.dumps(config), encoding="utf-8")
    status = command("grok", "status")
    assert status.returncode == 0 and "configured" in status.stdout, status
    try:
        ws.open()
        saved = ws.state["modelSettings"]
        assert saved["subscription"] == "grok" and not saved["hasKey"]
        other = ws.state["savedSubscriptions"]["opencode-go"]
        assert "credentialId" not in other and not other["hasKey"]
        assert not ws.invoke("updateModelSettings", other | {"url": subscription["url"]}, "", False, "")
        assert not ws.invoke("updateModelSettings", other | {"subscriptionDraft": True}, "", False, "")
        assert command("opencode-go", "use").returncode == 1
        assert "credentialId" not in saved and "beforeSubscription" not in saved
        # Legacy clients cannot replace an active subscription by omitting
        # its type. The API picker sends the explicit API choice instead.
        assert not ws.invoke("updateModelSettings", model, "", False, "")
        assert not ws.invoke("updateModelSettings", saved | {"subscriptionDraft": True}, "", False, "")
        assert not ws.invoke("updateModelSettings", saved, "fake-key", False, "")
        assert ws.invoke("updateModelSettings", saved | {"maxDepth": 2}, "", False, "")
        updated = json.loads(file.read_bytes())
        assert updated["beforeSubscription"] == original
        assert updated["model"]["credentialId"] == subscription["credentialId"]
        assert updated["model"]["maxDepth"] == 2
        assert "subscriptionDraft" not in updated["model"]
    finally:
        ws.close()
    assert "saved, not active" in command("opencode-go", "status").stdout
    # Activating a stored connection just switches references, never contacts
    # the network, and never loses unrelated workspace settings.
    doc = json.loads(file.read_bytes())
    doc["otherSetting"] = "keep-me"
    file.write_text(json.dumps(doc), encoding="utf-8")
    assert command("opencode-go", "use").returncode == 0
    swapped = json.loads(file.read_bytes())
    assert swapped["otherSetting"] == "keep-me"
    assert swapped["model"]["credentialId"] == go["credentialId"]
    assert swapped["model"]["protocol"] == "chat-completions"
    assert swapped["savedSubscriptions"]["grok"]["credentialId"] == subscription["credentialId"]
    assert "configured" in command("opencode-go", "status").stdout
    assert "saved, not active" in command("grok", "status").stdout
    assert command("grok", "use").returncode == 0
    assert json.loads(file.read_bytes()) == doc
    # Restoring custom API mode is not sign-out. Both logins must survive
    # editing the API and switching back and forth, including a restart.
    try:
        ws.open()
        api = ws.state["savedApiSettings"]
        assert "credentialId" not in api and api["subscription"] == ""
        assert api["model"] == "local" and api["url"] == model["url"]
        assert ws.invoke("updateModelSettings", api, "", False, "")
        assert not ws.state["savedApiSettings"]
        assert set(ws.state["savedSubscriptions"]) == {"grok", "opencode-go"}
        assert json.loads(file.read_bytes())["model"] == original
        for protocol in ("responses", "messages", "chat-completions"):
            assert ws.invoke("updateModelSettings", dict(api, protocol=protocol), "", False, "")
            assert ws.state["modelSettings"]["protocol"] == protocol
    finally:
        ws.close()
    api_config = json.loads(file.read_bytes())
    assert api_config["model"]["protocol"] == "chat-completions"
    assert "beforeSubscription" not in api_config
    assert api_config["savedSubscriptions"]["grok"]["credentialId"] == subscription["credentialId"]
    assert api_config["savedSubscriptions"]["opencode-go"]["credentialId"] == go["credentialId"]
    assert command("opencode-go", "use").returncode == 0
    assert command("api", "use").returncode == 0
    assert command("api", "login").returncode == 2
    assert json.loads(file.read_bytes()) == api_config
    for bad in ({"grok": go}, {"unknown": go}, {"opencode-go": subscription}, [], None):
        file.write_text(json.dumps(config | {"savedSubscriptions": bad}), encoding="utf-8")
        assert command("opencode-go", "status").returncode == 1
    for change in ({"url": model["url"]}, {"credentialId": ""}, {"protocol": "messages"}):
        config["model"] = subscription | change
        file.write_text(json.dumps(config), encoding="utf-8")
        assert command("grok", "status").returncode == 1
        assert file.read_text(encoding="utf-8") == json.dumps(config)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        check(sys.argv[1], Path(directory))
