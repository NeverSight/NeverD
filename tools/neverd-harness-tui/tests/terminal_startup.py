"""Set up a new Harness store without losing or automatically sending a draft."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, stream, terminal

F1, F3, F9 = b"\x1bOP", b"\x1bOR", b"\x1b[20~"
UP, RIGHT = b"\x1b[A", b"\x1b[C"
CLEAR = b"\x15"


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("First answer.")], [], []
    endpoint = f"http://127.0.0.1:{server.server_port}/v1"
    draft = "Keep this question."
    with terminal(tui, root, columns=42, rows=12, language="zh-CN", project=None) as view:
        view.expect("NeverD Harness", "打开项目目录", "新建项目", "F9", "API 地址和模型")
        view.write(F9)
        view.expect("模型服务", "https://", "模型 ID", "F5 保存")
        view.write(CLEAR + F3)
        view.expect("请先填写 API 地址")
        view.write(F5)
        view.expect("请填写 API 地址和模型 ID")
        view.write(b"\tfixture" + F5)
        view.expect("请填写 API 地址。")
        view.write(b"\x1b")
        view.expect("工作区", "配置模型服务")
        view.quit()

    # Use the actual startup menu to create a project with no provider.
    with terminal(tui, root, columns=88, rows=25, project=None) as view:
        view.expect("Workspace", "API URL", "choose a model")
        view.write(b"create project\r")
        view.expect("Directory for new project")
        view.write(b"book\r")
        view.expect("SETUP", "F9", "API URL")
        view.write(draft.encode() + F5)
        view.expect("Model provider", "Draft kept")
        view.write(b"\x1b")
        view.expect(draft, "SETUP")
        view.write(F9)
        view.expect("Type to replace")
        # Switch protocols before replacing the suggested address.
        view.write(UP + RIGHT + b"\t")
        view.expect("chat-completions", "Type to replace")
        view.write(endpoint.encode() + F5)
        view.expect(endpoint, "Enter a model ID")
        view.write(b"local-fixture\tmasked-test-value")
        output = view.expect("local-fixture", "•" * len("masked-test-value"))
        assert "masked-test-value" not in output
        view.write(F1)
        guide = view.expect("Keyboard", "F9")
        assert "masked-test-value" not in guide and "local-fixture" not in guide
        view.write(b"\x1b")
        restored = view.expect(endpoint, "local-fixture", "•" * len("masked-test-value"))
        assert "masked-test-value" not in restored
        view.write(CLEAR + F5)
        view.expect("Model settings saved", "READY", draft, "local-fixture")
        assert not server.requests, "Saving settings submitted a draft"
        view.write(b"\x10tool access for all chats\rchat only\r")
        view.expect("chat-only")
        view.write(F5)
        view.expect("First answer.", "READY")
        view.quit()

    workspace = Workspace(cli, server, root)
    try:
        workspace.open()
        settings = workspace.state["modelSettings"]
        assert settings["url"] == endpoint and settings["model"] == "local-fixture"
        assert not settings["hasKey"]
        assert [row["text"] for row in workspace.rows] == [draft, "First answer."]
    finally:
        workspace.close()

    # A different store can open the same project's history without a model.
    other = root / "other"
    other.mkdir()
    with terminal(tui, other, project=root / "book") as view:
        view.expect("First answer.", "F9", "API URL", "choose a model")
        view.quit()
    with terminal(tui, root, project=None) as view:
        output = view.expect("First answer.", "READY", "local-fixture")
        assert "choose a model" not in output
        view.quit()

    # Setting up from the welcome screen must not require a project. Pasting
    # replaces the whole suggested URL, just like typing into that selection.
    fresh = root / "fresh"
    fresh.mkdir()
    with terminal(tui, fresh, columns=80, rows=24, project=None) as view:
        view.expect("Workspace", "API URL", "choose a model")
        view.write(F9)
        view.expect("Type to replace")
        view.write(b"\x1b[200~" + endpoint.encode() + b"\x1b[201~\tlocal-fixture" + F5)
        view.expect("Model settings saved", "Open project directory", "local-fixture")
        view.quit()
    with terminal(tui, fresh, project=None) as view:
        output = view.expect("Workspace", "F9", "local-fixture")
        assert "choose a model" not in output
        view.write(F9)
        view.expect("Model provider", endpoint, "local-fixture")
        view.quit()
    assert len(server.requests) == 1


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
