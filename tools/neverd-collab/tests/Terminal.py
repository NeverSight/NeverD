#!/usr/bin/env python3
"""A real PTY, a sibling headless peer and a loopback NeverD Collab board."""

import json
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(
    0, str(Path(__file__).resolve().parents[2] / "neverd-harness-tui/tests")
)
from Agents import HARNESS, answer, enable, ready, replay  # noqa: E402
from Commands import CommandFixture  # noqa: E402
from terminal_session import F5, terminal  # noqa: E402
from terminal_workspace import ESC, command  # noqa: E402

TUI = Path(sys.argv[3]).resolve()


def open_agent(view, *expected):
    view.write(b"agent collaboration\r")
    return view.expect(*expected)


def review_connection(view):
    view.write(F5)
    view.expect("Y Confirm", "Token file", "#build")
    view.write(b"y")
    view.expect("Agent collaboration", "Disconnect")
    return open_agent(view, "Enable for this chat")


def leave_agent(view, *, disconnect=False):
    view.write(ESC)
    view.expect("Agent collaboration", "Disconnect")
    if disconnect:
        view.write(b"disconnect\r")
        view.expect("Y Confirm", "Disconnect", "#build")
        view.write(b"y")
    else:
        view.write(ESC)


class Terminal(CommandFixture):
    def setUp(self):
        super().setUp()
        home = self.root / "user"
        home.mkdir()
        environment = patch.dict(
            os.environ,
            HOME=str(home),
            USERPROFILE=str(home),
            TERM="xterm-256color",
            APPDATA=str(home / "Roaming"),
            LOCALAPPDATA=str(home / "Local"),
            XDG_CONFIG_HOME=str(home / "config"),
            XDG_DATA_HOME=str(home / "data"),
            NEVERD_UPDATE_CACHE_DIR=str(home / "updates"),
            NEVERD_UPDATE_MANIFEST_URL=self.url + "/fixture",
            NEVERD_UPDATE_RELEASES_API_URL=self.url + "/fixture",
            PATH=os.pathsep.join((str(HARNESS.parent), os.environ["PATH"])),
        )
        environment.start()
        self.addCleanup(environment.stop)

    def test_reject_bad_profile_and_preserve_an_explicit_limit(self):
        a = self.client("ci", [])
        a.invoke("setDraft", "Keep the draft")
        a.close()
        # Even in a narrow form the operator must see which credential
        # file will be used, not just a long, common directory prefix.
        folder = a.root / ("team-" * 14)
        folder.mkdir()
        (folder / "ci.token").write_text(self.tokens["ci"])
        profile = dict(
            server=self.url,
            channel="build",
            tokenFile=folder.name + "/ci.token",
            peer="docs",
            maxRounds=2,
            budgetUsd="1",
            rateUsd="2.50",
        )
        (a.root / "bad.json").write_text(
            json.dumps(profile | dict(budgetUsd=None, rateUsd=None))
        )
        (a.root / "capped.json").write_text(json.dumps(profile))
        with terminal(TUI, a.root, columns=94, rows=24) as view:
            view.expect("Keep the draft")
            command(view, "collab bad.json", "Cannot read the collaboration profile.")
            view.write(ESC)
            view.expect("Keep the draft")
            command(view, "collab capped.json", "NeverD Collab server", "ci.token")
            review_connection(view)
            view.write(b"enable for this chat\r")
            view.expect("Maximum rounds", "2.50")
            view.write(F5)
            view.expect("Y Confirm", "ci", "docs")
            view.write(b"y")
            screen = view.expect("Listening for docs", "0/2 rounds", "USD 0/1")
            self.assertNotIn("No spending limit", screen)
            leave_agent(view)
            view.expect("Keep the draft")
            command(view, "collab", "Agent collaboration", "Disconnect")
            open_agent(view, "Listening for docs", "Stop local agent")
            leave_agent(view, disconnect=True)
            view.expect("Keep the draft")
            view.quit()
        self.assertFalse(a.requests)
        self.assertEqual(self.call()["messages"], [])

    def test_idle_terminal_answers_a_cli_run_without_manual_relay(self):
        delegate = replay.tool_reply(
            ("d", "delegate_to_peer", dict(task="Shorten the title", background=True))
        )
        join = replay.tool_reply(("j", "collect_peer_result", {}))
        a, profile = self.configured(
            "ci", [delegate, join, replay.chat("Final answer.")]
        )
        remote = answer("result", "Local guide")
        del remote["usage"]
        b, channel = self.configured("docs", [remote])
        with terminal(TUI, b.root) as view:
            view.expect("Text notes")
            view.write(b"Keep this draft")
            view.expect("Keep this draft")
            command(
                view, f"collab {channel.name}", "NeverD Collab server", "docs.token"
            )
            review_connection(view)
            view.write(b"enable for this chat\r")
            view.expect("Peer agent", "unlimited by default")
            view.write(F5)
            view.expect("Y Confirm", "ci", "docs")
            view.write(b"y")
            view.expect("Listening for ci", "No spending limit")
            leave_agent(view)
            view.expect("Keep this draft")
            # No input on B while the request travels in both directions.
            run = self.execute(a, profile, "run", "--prompt", "Private local request")
            self.assertEqual(run.returncode, 0, run.stderr[:300])
            self.assertEqual(run.stdout.strip(), "Final answer.")
            self.assertEqual((len(a.requests), len(b.requests)), (3, 1))
            self.assertIn("Local guide", json.dumps(a.requests[-1]["messages"]))
            self.assertNotIn("Private local request", json.dumps(b.requests))
            self.assertNotIn("Keep this draft", json.dumps(b.requests))
            command(view, "collab", "Agent collaboration", "Disconnect")
            open_agent(view, "#1", "Shorten the title", "Completed")
            leave_agent(view, disconnect=True)
            view.expect("Keep this draft")
            view.quit()

    def test_collab_menu_and_two_real_grants(self):
        a = self.client("ci", [answer("handoff", "Shorten the title.")])
        a.invoke("setDraft", "Private untouched draft")
        a.close()
        b = self.client(
            "docs", [answer("result", "Direct title"), answer("result", "Joint title")]
        )
        self.assertTrue(enable(b, "ci", waitForPeer=True))
        ready(b)
        profile = dict(
            server=self.url,
            channel="build",
            tokenFile="../server/ci.token",
            peer="docs",
        )
        (a.root / "collab.json").write_text(json.dumps(profile))
        with terminal(TUI, a.root) as view:
            view.expect("Private untouched draft")
            command(
                view,
                "collab collab.json",
                "Cross-machine collaboration",
                "NeverD Collab server",
                "ci.token",
            )
            screen = review_connection(view)
            self.assertNotIn(self.tokens["ci"], screen)
            self.assertFalse(a.requests or b.requests)
            view.write(b"enable for this chat\r")
            sheet = view.expect(
                "Peer agent", "docs", "Maximum rounds", "unlimited by default"
            )
            self.assertNotIn("Local budget", sheet)
            self.assertNotIn("Max USD per million tokens", sheet)
            view.write(b"set a local spending limit\r")
            view.expect("Local budget", "Max USD per million tokens")
            view.write(F5)
            view.expect("Check the chat model, peer, limits and price.")
            view.write(b"\r")
            sheet = view.expect("unlimited by default", "F5   Enable for this chat")
            self.assertNotIn("Local budget", sheet)
            view.write(F5)
            view.expect("Y Confirm", "ci", "docs")
            view.write(b"y")
            view.expect("Listening for docs", "No spending limit", "Assign as written")
            view.write(b"assign as written\r")
            view.expect("Assign as written", "Ctrl-U Clear")
            brief = "  Choose a public title.\n    Preserve this outline."
            view.submit(brief, chat=False)
            view.expect("Y Confirm", "Choose a public title.", "docs")
            self.assertEqual(self.call()["messages"], [])
            view.write(b"y")
            view.expect("#1", "Completed", "Choose a public title.")
            self.assertFalse(a.requests)
            self.assertEqual(self.call()["messages"][0]["body"], brief)
            view.write(b"choose a public title\r")
            view.expect("Direct title", "Choose a public title.")
            view.write(ESC)
            view.expect("Divide work")
            view.write(b"divide work\r")
            view.expect("Ctrl-U Clear")
            view.submit("Local brief not on the board", chat=False)
            view.expect("Y Confirm", "Local brief not on the board", "docs")
            self.assertFalse(a.requests)
            view.write(b"y")
            view.expect("#3", "Completed", "Shorten the title.", "2 completed")
            view.write(b"shorten the title\r")
            view.expect("Joint title", "Shorten the title.")
            view.write(ESC)
            view.expect("Stop local agent")
            view.write(b"stop local agent\r")
            view.expect("Enable for this chat", "Agent collaboration is off.")
            leave_agent(view, disconnect=True)
            view.expect("Private untouched draft")
            view.quit()
        self.assertEqual((len(a.requests), len(b.requests)), (1, 2))
        self.assertNotIn("Private untouched draft", json.dumps(a.requests + b.requests))
        self.assertNotIn("Local brief not on the board", json.dumps(self.call()))
        self.assertEqual(len(self.call()["messages"]), 4)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0], *sys.argv[4:]], verbosity=2)
