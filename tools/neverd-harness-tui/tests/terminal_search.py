"""Locate literal matches in a saved transcript without touching the draft."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import Workspace, run_fixture, stream, terminal


def exercise(tui, cli, root, server):
    lines = [f"Row {i:03d}" for i in range(150)]
    # The second match straddles a terminal line break at 50 cells.
    lines[15] += "  重复字段 FIRST"
    lines[87] += "  " + "甲" * 20 + "重复字段 SECOND"
    lines[88] = "Context following the second match"
    reply = "\n".join(lines)
    server.plan, server.requests, server.times = [stream(reply)], [], []
    saved = Workspace(cli, server, root)
    try:
        saved.create({})
        saved.invoke("updateToolAccess", "chat-only")
        assert saved.ask("Find the two fields")["text"] == reply
        saved.invoke("setDraft", "保留这条未发送的草稿")
    finally:
        saved.close()

    with terminal(tui, root, columns=50, language="zh-CN") as view:
        view.expect("Row 149", "保留这条未发送的草稿")
        view.write(b"\x06" + "不存在的词".encode())
        view.expect("没有匹配项")
        view.write(b"\x1b")
        view.expect("Row 149", "保留这条未发送的草稿")
        view.write(b"\x06" + "重复字段".encode())
        view.expect("2 处匹配", "NeverD  ", "FIRST", "SECOND")
        view.write(b"\x1b[B\r")
        view.expect("SECOND", "Context following", "本轮证据")
        view.resize(105)
        view.expect("重复字段 SECOND", "Context following")
        view.write(b"\x07")
        view.expect("重复字段 FIRST", "Ctrl-G")
        view.write(b"\x1bg")
        view.expect("重复字段 SECOND", "Context following")
        view.write(b"\x1b")
        view.expect("Row 149", "保留这条未发送的草稿")
        view.quit()
    try:
        saved.open()
        assert saved.state["draft"] == "保留这条未发送的草稿"
        assert len(server.requests) == 1, "Searching a conversation submitted a request"
    finally:
        saved.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
