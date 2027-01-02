"""Check the desktop language matrix and switch a running conversation in place."""

import json
import os
from pathlib import Path
import re
import subprocess
import sys
from unittest.mock import patch
import xml.etree.ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import CTRL_L, F5, REPO, Workspace, run_fixture, stream, terminal

F1, F3, F9 = b"\x1bOP", b"\x1bOR", b"\x1b[20~"


def catalog(code):
    path = REPO / "tools/neverd-harness-tui/i18n" / f"neverd-harness-tui_{code.replace('-', '_')}.ts"
    return {message.findtext("source"): message.findtext("translation")
            for message in ET.parse(path).iter("message")}


def desktop_catalog(code):
    path = REPO / "tools/neverd-harness/i18n" / f"neverd-harness_{code.replace('-', '_')}.ts"
    return {(group.findtext("name"), msg.findtext("source")): msg.findtext("translation")
            for group in ET.parse(path).iter("context") for msg in group.findall("message")}


def notice(*texts):
    """Match the complete notice on its own line, excluding field placeholders."""
    return re.compile(r"^ *(?:" + "|".join(map(re.escape, texts)) + r") *$", re.MULTILINE)


def help_text(tui, directory, *options):
    result = subprocess.run([tui, "--data-dir", directory, *options, "--help"],
                            check=True, capture_output=True, timeout=10)
    return " ".join(result.stdout.decode("utf-8").split())


def exercise(tui, cli, root, server):
    languages = (REPO / "tools/neverd-gui/app/Languages.def").read_text(encoding="utf-8")
    codes = re.findall(r'^NEVERD_LANGUAGE\("([^"]+)"', languages, re.MULTILINE)
    assert codes and codes[0] == "en"
    home = root / "home"
    home.mkdir()
    preferences = home / "appearance.json"
    description = "Open an existing Harness project."
    for code in codes:
        labels = catalog(code)
        settings = json.dumps({"language": code, "theme": "light", "interfacePx": 15})
        preferences.write_text(settings, encoding="utf-8")
        assert code == "en" or labels[description] != description, code
        help_output = help_text(tui, home)
        assert labels[description] in help_output, code
        assert labels["Displays version information."] in help_output, code
        assert labels["[options]"] in help_output, code
        invalid = subprocess.run([tui, "--data-dir", home, "--not-an-option"],
                                 capture_output=True, timeout=10)
        assert invalid.returncode
        assert labels["Unknown option '%1'."].replace("%1", "not-an-option") in (
            invalid.stderr.decode("utf-8")), code
        with terminal(tui, root, columns=42, rows=12, language=None, project=None) as view:
            setup = "F9 " + labels["Set API URL and model"]
            view.expect(setup, labels["Workspace"], "Ctrl-L")
            desktop = desktop_catalog(code)
            new_project = desktop["ProjectSidebar", "New project"]
            open_project = desktop["ProjectSidebar", "Open project…"]
            _, select, quit_action = labels["↑↓ Choose  Enter Select  F10 Quit"].split("  ")
            for width, height in ((32, 12), (28, 8)):
                view.resize(width, height)
                view.expect(setup, labels["Workspace"], open_project, new_project,
                            labels["Model provider"], desktop["AppearanceSettings", "Language"],
                            "Ctrl-L", select, quit_action)
            view.write(new_project.encode())
            view.expect(new_project, absent=(open_project,))
            view.write(b"\x15")
            view.expect(open_project, "Ctrl-L")
            view.resize(42, 12)
            view.expect(setup, labels["Workspace"], "Ctrl-L")
            view.write(CTRL_L)
            view.expect(labels["Language for this session"], f"·  {code}", "Esc")
            view.write(b"\x1b")
            view.expect(labels["Workspace"], "Ctrl-L")
            view.write(F9)
            view.expect(*(labels[key] for key in ("Protocol", "API URL", "Model ID", "API key")),
                        "https://api.openai.com/v1", "F5", "Esc")
            # A short split still shows the entire URL and longest protocol.
            view.resize(28, 8)
            view.expect(*(labels[key] for key in ("Protocol", "API URL", "Model ID", "API key")),
                        "responses", "https://api.openai.com/v1", labels["If required"], "F5", "Esc")
            view.write(b"\x1b[A\x1b[C")
            view.expect("chat-completions", "https://api.openai.com/v1", "F5")
            view.write(b"\x1b[D\t")
            view.expect("responses", "https://api.openai.com/v1")
            view.resize(42, 12)
            view.expect("https://api.openai.com/v1", "F5")
            view.write(b"\x15" + F5)
            both = labels["Enter the API URL and model ID."]
            view.expect(both)
            # A validation notice changes with the available space. Keep
            # both field names, the complete hint and the input rows.
            view.resize(28, 8)
            view.expect(labels["API URL"], labels["Model ID"], "F5", "Esc",
                        notice(both, labels["Set API URL and model"]))
            view.write(F3)
            view.expect(notice(labels["Enter the API URL before browsing models."],
                               labels["Enter the API URL."]))
            view.resize(42, 12)
            view.expect(labels["Enter the API URL before browsing models."])
            view.write(b"\tfixture" + F5)
            view.expect(labels["Enter the API URL."])
            view.write(F1)
            view.expect(labels["Keyboard"], "F2")
            assert desktop["CodeEditor", "Find"], code
            for source in ("L%1", "VM row %1"):
                assert "%1" in desktop["EvidenceView", source], code
            limit = "Use at most %1 characters for this search."
            assert "%1" in desktop["neverd::harness::HarnessController", limit], code
            view.write(b"F1")
            view.expect("F1▎", desktop["ShortcutGuide", "Keyboard shortcuts"])
            editor = desktop["EditorWorkspace", "Code editor"]
            view.write(b"\x15" + editor.encode() + b" Ctrl + S")
            view.expect(editor, "Ctrl-S / F5", desktop["PathDialog", "Save"])
            # The unsaved provider form, including its focused field, survives.
            view.write(b"\x1b")
            view.expect(labels["Model ID"], "fixture")
            # Validation had put the cursor back in the missing URL.
            view.write(b"https://resume.invalid/v1")
            view.expect("https://resume.invalid/v1", "fixture")
            # Reduce padding before scrolling a focused URL off the left edge.
            view.resize(32, 12)
            view.expect("https://resume.invalid/v1")
            # Even an eight-row split must keep all four fields usable.
            # A long localized URL caption must not touch the input.
            view.resize(28, 8)
            view.expect(*(labels[key] for key in ("Protocol", "API URL", "Model ID", "API key")),
                        "F5", "Esc")
            view.write(b"\t\x15" + F5)
            view.expect("https://resume.invalid/v1", "F5", "Esc",
                        notice(labels["Enter a model ID or press F3 to choose one."],
                               labels["ID or F3"]))
            view.resize(80, 16)
            view.expect(labels["Enter a model ID or press F3 to choose one."])
            view.resize(28, 8)
            view.expect("https://resume.invalid/v1", "F5", "Esc")
            view.write(b"fixture\t")
            view.expect("▎" + labels["If required"])
            view.write(b"mask")
            masked = view.expect(labels["API key"], "••••")
            assert "mask" not in masked
            view.quit()
        assert preferences.read_text(encoding="utf-8") == settings

    # Switch without having to read or type the current interface language.
    with terminal(tui, root, language="en", project=None) as view:
        view.expect("Workspace", "Ctrl-L")
        for code in codes[1:] + codes[:1]:
            view.write(CTRL_L)
            view.expect("English", "日本語", "العربية")
            view.write(code.encode() + b"\r")
            labels = catalog(code)
            view.expect(labels["Workspace"], labels["Interface language…"], "Ctrl-L")
        view.quit()
    assert preferences.read_text(encoding="utf-8") == settings

    if sys.platform.startswith("linux"):
        # Test the two inherited choices with isolated Qt and XDG preferences.
        workbench = root / "config/NeverSight/NeverD.conf"
        workbench.parent.mkdir(parents=True, exist_ok=True)
        workbench.write_text("[ui]\nlanguage=de\n", encoding="utf-8")
        with patch.dict(os.environ, LANGUAGE="zh_Hant_HK", LC_ALL="C.UTF-8"):
            preferences.write_text('{"language":"workbench"}', encoding="utf-8")
            assert catalog("de")[description] in help_text(tui, home)
            preferences.write_text('{"language":"system"}', encoding="utf-8")
            assert catalog("zh-TW")[description] in help_text(tui, home)
            preferences.write_text('{"language":"ja","theme":"invalid"}', encoding="utf-8")
            assert catalog("de")[description] in help_text(tui, home)

    # The command line and the interactive picker are temporary overrides.
    preferences.write_text('{"language":"fr"}', encoding="utf-8")
    assert catalog("zh-TW")[description] in help_text(tui, home, "--language", "zh-TW")
    server.plan, server.requests, server.times = [stream("Earlier reply."), stream("Next reply.")], [], []
    workspace = Workspace(cli, server, root)
    try:
        workspace.create({})
        assert workspace.invoke("updateToolAccess", "chat-only")
        workspace.ask("First question")
        workspace.invoke("setDraft", "Keep this draft")
    finally:
        workspace.close()
    with terminal(tui, root, language="en") as view:
        view.expect("Earlier reply.", "You", "Keep this draft")
        # New workspace views read the same catalog as the GUI. Switch the
        # live chat, then open both the local and desktop labels in each one.
        for code in codes[1:] + codes[:1]:
            view.write(CTRL_L)
            view.expect("English", "日本語", "العربية")
            view.write(code.encode() + b"\r")
            labels = catalog(code)
            desktop = desktop_catalog(code)
            view.expect("Keep this draft", labels["READY"])
            view.write(b"\x10")
            view.expect(labels["Quick access"], desktop["Main", "Search projects and conversations"],
                        "/messages", "/context")
            view.write(b"/settings\r")
            view.expect(desktop["WorkspaceSettings", "Workspace settings"],
                        desktop["ToolCenter", "Tool Center"],
                        desktop["WorkspaceSettings", "System prompt"])
            view.write(b"\x1b")
            view.expect("Earlier reply.", "Keep this draft", labels["READY"])
            # The localized batch entry is also searchable from the command
            # palette. Back out through both levels without editing the chat.
            batch = labels["Add multiple files…"]
            view.write(b"\x10" + batch.encode() + b"\r")
            view.expect(desktop["ProjectSidebar", "Analysis objects"], batch)
            view.write(b"\x1b[B\r")
            view.expect(labels["One absolute file path per line"], "F5")
            view.write(b"\x1b")
            view.expect(batch)
            view.write(b"\x1b")
            view.expect("Earlier reply.", "Keep this draft", labels["READY"])
        assert len(server.requests) == 1
        view.write(b"\x10interface language\r")
        view.expect("Language for this session", "日本語", "العربية")
        view.write(b"ja\r")
        output = view.expect("Earlier reply.", "あなた", "Keep this draft", "NeverD")
        assert "You" not in output and len(server.requests) == 1
        view.write(F5)
        view.expect("Next reply.", catalog("ja")["READY"])
        assert "Japanese" in server.requests[-1]["messages"][0]["content"]
        view.quit()
    with terminal(tui, root, language=None) as view:
        view.expect("Next reply.", "Vous", "NeverD")
        view.quit()
    assert preferences.read_text(encoding="utf-8") == '{"language":"fr"}'


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
