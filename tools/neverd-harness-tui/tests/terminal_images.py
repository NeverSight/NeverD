"""Resume an image draft, inspect the saved PNG and reuse it in a follow-up."""

from base64 import b64decode
from hashlib import sha256
import os
from pathlib import Path
import re
import sys
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_queue import F7, wait_for_request
from terminal_session import F5, Workspace, run_fixture, stream, terminal
from terminal_workspace import CTRL_B, CTRL_P, ESC, command
from ImageInput import png


def latest_images(request):
    user = next(m for m in reversed(request["messages"]) if m["role"] == "user")
    parts = user["content"]
    assert isinstance(parts, list)
    urls = [p["image_url"]["url"] for p in parts if p["type"] == "image_url"]
    prefix = "data:image/png;base64,"
    assert urls and all(url.startswith(prefix) for url in urls)
    return [b64decode(url.removeprefix(prefix), validate=True) for url in urls]


def exercise(tui, cli, root, server):
    server.plan = [stream("Original answer."), stream("Image received."),
                   stream("Same image again."), stream("Side image only.")]
    server.requests, server.times = [], []
    draft = "Check tile 47"
    ws = Workspace(cli, server, root)
    try:
        ws.create({"model": "vision-fixture", "imageInput": "disabled"},
                  title="Review photos")
        # Reviewing a preview can outlast the idle timer for memory generation.
        assert ws.invoke("updateMemorySettings", True, False)
        session = ws.state["activeProject"]["sessionId"]
        ws.ask("Original question")
        ws.invoke("setDraft", draft)
    finally:
        ws.close()
    folder = root / "local photos"
    folder.mkdir()
    first, second, bad = (folder / name for name in ("tile.png", "sample 47.png", "broken.png"))
    first.write_bytes(png(80))
    second.write_bytes(png(240))
    bad.write_bytes(b"not a PNG")
    with terminal(tui, root, columns=116, rows=34) as view:
        view.expect("Original answer.", draft, "READY")
        command(view, "image " + str(first), "tile.png", "1×1", "Y Add images")
        view.write(b"+")
        view.expect("2×", "Y Add images")
        view.write(b"\x1b[C0")
        view.expect("1×1  ·  1×")
        view.write(ESC)
        view.expect("F5 View image")
        view.write(ESC)
        view.expect("F4 Evidence", draft)
        command(view, "image", "One absolute file path per line", "F3")
        view.resize(31, 13)
        view.expect("F3", "F5", "F6", "Esc")
        view.resize(116, 34)
        view.expect("F3 Browse", "F5 View image", "F6 Paste image", "Esc Close")
        view.submit(f"{first}\n{bad}", chat=False)
        view.expect("Unsupported, animated or oversized image", "broken.png")
        view.write(ESC)
        view.expect("F4 Evidence", draft)
        command(view, "images", "F5 View image")
        drop = str(first) if os.name == "nt" else str(first).replace(" ", "\\ ")
        view.submit(f'"{first}"\n{second.as_uri()}\n{drop}', chat=False)
        view.expect("1/2", "tile.png", "Y Add images")
        view.write(b"npn")
        view.expect("2/2", second.name, "Y Add images")
        view.write(b"p")
        view.expect("1/2", "tile.png")
        view.write(b"y")
        blocked = "Choose a model with image input"
        view.expect("Images (2)", draft, blocked)
        view.write(F5)
        view.expect("Images (2)", draft, blocked, "/advanced", "/attachments")
        assert len(server.requests) == 1
        command(view, "advanced", "Advanced run settings", "Check server limits")
        view.write(b"\r")
        view.expect("Request timeout", "Image input", "Disabled")
        view.write(b"\x1b[B" * 9 + b"\r")
        view.expect("Auto (model capabilities)", "Enabled", "Disabled")
        view.write(b"\x1b[A\r")
        view.expect("Request timeout", re.compile(r"Image input[^\n]+Enabled"))
        view.write(F5)
        view.expect("F3 Browse models")
        view.write(F5)
        view.expect("Model settings saved", "Images (2)", draft)
        view.quit()

    # Reopening and submitting a draft must use the stored, normalized PNGs.
    first.unlink()
    second.unlink()
    try:
        ws.open()
        assert ws.state["activeProject"]["sessionId"] == session
        assert ws.state["draft"] == draft
        refs = ws.state["draftContext"]
        assert [ref["title"] for ref in refs] == [first.name, second.name]
        assert refs[0]["sha256"] != refs[1]["sha256"]
        assert ws.state["modelSettings"]["imageInput"] == "enabled"
    finally:
        ws.close()
    with terminal(tui, root, columns=116, rows=34) as view:
        view.expect("Original answer.", "Images (2)", draft, "READY")
        command(view, "preview", "Next message context", "Draft attachments")
        view.write(b"\x1b[B\r")
        view.expect("Draft attachments", first.name, second.name)
        view.write(b"\r")
        view.expect("D Remove image", first.name)
        view.write(ESC)
        view.expect("Draft attachments", first.name, second.name)
        view.write(ESC)
        view.expect("Next message context", "Context timeline", "Draft attachments")
        view.write(ESC)
        view.expect("Images (2)", draft, "F4 Evidence")
        command(view, "attachments", "Draft attachments", first.name, second.name)
        view.write(b"\x1b[B\r")
        view.expect("D Remove image", second.name)
        view.write(ESC)
        view.expect("Draft attachments", first.name, second.name)
        view.write(b"\x1b[A")
        view.write(b"\r")
        view.expect("D Remove image", first.name)
        view.write(b"d")
        view.expect("Images (1)", "F4 Evidence", draft)
        view.write(F5)
        view.expect("Image received.", "READY")
        submitted = latest_images(server.requests[-1])
        assert len(submitted) == 1
        digest = sha256(submitted[0]).hexdigest()
        assert digest == refs[1]["sha256"]
        store = ws.book / ".nd-harness/attachments/images"
        assert (store / f"{digest}.png").read_bytes() == submitted[0]
        assert str(folder) not in str(server.requests)
        assert second.name not in str(server.requests)
        view.quit()

    with terminal(tui, root, columns=116, rows=34) as view:
        view.expect("Image received.", "READY")
        command(view, "messages " + draft, "Message actions", draft)
        view.write(b"\r")
        view.expect("View image", second.name)
        view.write(b"View image\r")
        view.expect("A Attach again", second.name)
        view.write(b"a")
        view.expect("Images (1)", "F4 Evidence")
        view.submit("Compare this with the first answer.")
        view.expect("Same image again.", "READY")
        assert latest_images(server.requests[-1]) == submitted
        view.write(b"unrelated main draft" + CTRL_B)
        view.expect("Side chat history", "New side chat")
        view.write(b"\r")
        view.expect("Esc Main conversation")
        first.write_bytes(png(20))
        command(view, "image " + str(first), first.name, "Y Add images")
        view.write(b"y")
        view.expect("Images (1)", "Esc Main conversation")
        view.write(F5)
        view.expect("Side image only.", "READY")
        side = latest_images(server.requests[-1])
        assert len(side) == 1 and side != submitted
        view.write(ESC)
        view.expect("Same image again.", "unrelated main draft")
        view.quit()

    # A 190×2 black strip with a one-pixel white line at either edge.
    # At 2× on an odd-width screen both edges must be reachable. Use the
    # monochrome ramp to check actual pixels, independent of color support.
    first.write_bytes(b64decode(
        "iVBORw0KGgoAAAANSUhEUgAAAL4AAAACCAIAAABpHvHEAAAAHUlEQVR4nGP4//8/"
        "wygYBSQCULIZTTqjgAwATDYArzgL9c2iYdAAAAAASUVORK5CYII="))
    with patch.dict(os.environ, NO_COLOR="1"), terminal(tui, root, columns=95, rows=26) as view:
        view.expect("READY", "unrelated main draft")
        command(view, "image " + str(first), first.name, "190×2", "Y Add images")
        view.write(b"+" + b"\x1b[D" * 13)
        view.expect(re.compile(r"(?m)^@ {94}$"))
        view.write(b"\x1b[C" * 25)
        view.expect(re.compile(r"(?m)^ {94}@$"))
        view.quit()
    assert len(server.requests) == 4
    # A stop publishes the queue flag before cancellation settles. A user
    # who resumes on the first paused badge should only have to do so once.
    server.plan.extend(["hold_empty", stream("Queued image received.")])
    (root / "home" / "appearance.json").write_text('{"followUp":"steer"}', encoding="utf-8")
    with terminal(tui, root, columns=110, rows=29) as view:
        view.expect("unrelated main draft", "READY")
        view.write(F5)
        view.expect("RUNNING")
        wait_for_request(server, 5)
        if os.name != "nt":
            view.write(b"\x1b[?2004;1$y")
            view.expect("F6 Add now (Enter)")
        command(view, "image " + str(first), first.name, "Y Add images")
        view.write(b"y")
        # Enter must queue an image even when it normally steers. Neither
        # the draft nor its queued row should advertise an invalid action.
        prompt = view.expect("Images (1)", "RUNNING", "F5 Queue")
        assert "F6 Add now" not in prompt, prompt
        view.write(b"\r" if os.name != "nt" else F5)
        view.expect("1 queued")
        queued = command(view, "queue", "Images (1)", "Pause queue")
        assert "F6 Steer" not in queued, queued
        view.write(ESC)
        view.expect("1 queued")
        view.write(F7)
        stopped = view.expect("queue paused", "1 queued")
        assert "READY" in stopped.splitlines()[0], stopped
        assert len(server.requests) == 5
        view.write(CTRL_P + b"Resume paused queue\r")
        view.expect("Queued image received.", "READY")
        view.quit()
    assert len(server.requests) == 6 and len(latest_images(server.requests[-1])) == 1
    print("Restored the image draft, reviewed and reused an exact PNG in a "
          "follow-up, sent an image-only side message and resumed one queued image after stop.")


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
