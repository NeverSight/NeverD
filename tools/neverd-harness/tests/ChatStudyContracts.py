#!/usr/bin/env python3
"""Exercise the organizer contracts with loopback replies, never a stored profile."""

import csv
from copy import deepcopy
from decimal import Decimal
from pathlib import Path
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatArena as arena  # noqa: E402
import ChatDeepSeek as deepseek  # noqa: E402
import ChatHoldout as holdout  # noqa: E402
import ChatLive as live  # noqa: E402
import HandoffTrials as trials  # noqa: E402


def reject(name, run):
    try:
        run()
    except ValueError:
        print("RUN study_reject_" + name)
        return
    raise AssertionError(name)


def recovery(root):
    digest = trials.prepare(root, 2)

    def report():
        return trials.evaluate(root, digest)["cells"]

    assert all(c["both_correct"] is None and not c["paired_blocks"] for c in report())
    print("RUN study_v2_blank")
    plan = trials.read(root, "plan", (*trials.PLAN, "protocol"))
    rows = {
        "analysis": ["2027-12-31", "20", "0.50", "2"],
        "review": ["3", "1", "5", "1", "0"],
        "resume": ["2028-01-01", "15", "1", "0.25"],
        "recheck": ["4", "1", "3", "0", "0"],
    }

    def fill(name, change=None):
        with (root / (name + ".csv")).open("w", newline="", encoding="utf-8") as stream:
            writer = csv.writer(stream)
            writer.writerow(trials.RECOVERY[name])
            for i, trial in enumerate(plan):
                writer.writerow([trial, *(change if i == 0 and change is not None else rows[name])])

    for name in rows:
        fill(name)
    for cell in report():
        assert cell["paired_blocks"] == cell["both_correct"] == 2
        assert cell["median_correct_s"] == 25 and cell["median_resume_correct_s"] == 18
        assert cell["corrections"] == 4 and cell["resume_corrections"] == 2
        assert cell["usd_per_both_correct"] == Decimal("0.75")
        print("RUN study_v2_" + cell["scope"] + "_" + cell["route"])
    fill("recheck", ["4", "0", "100", "2", "1"])
    cell = report()[0]
    assert cell["median_resume_correct_s"] == 18 and cell["resume_correct"] == 1
    assert cell["resume_unverified_wrong_accepts"] == 1
    assert cell["usd_per_both_correct"] == Decimal("1.50")
    print("RUN study_v2_failed_recovery_charged")
    fill("resume", ["2028-01-01", "15", "1", ""])
    assert report()[0]["usd_per_both_correct"] is None
    print("RUN study_v2_unknown_cost")
    fill("resume")
    fill("recheck", [""] * 5)
    cell = report()[0]
    assert cell["paired_blocks"] == 1 and cell["usd_per_both_correct"] is None
    assert cell["resumed"] == 2 and cell["resume_reviewed"] == 1
    print("RUN study_v2_missing_recheck")
    fill("recheck")
    for name, sheet, change in (
        ("self_recheck", "recheck", ["1", "1", "3", "0", "0"]),
        ("unchecked", "review", ["3", "1", "5", "1", "2"]),
        ("negative_corrections", "analysis", ["2027-12-31", "20", "0.50", "-1"]),
        ("fractional_corrections", "resume", ["2028-01-01", "15", "1.1", "0.25"]),
        ("missing_visit", "resume", [""] * 4),
        ("resume_price", "resume", ["2028-01-01", "15", "1", "NaN"]),
    ):
        fill(sheet, change)
        reject(name, report)
        fill(sheet)


def multilingual(cli, server):
    model = dict(
        url="https://api.morphllm.com",
        model=live.replay.MORPH_FLASH,
        protocol="responses",
        contextTokens=live.WINDOW,
        outputTokens=1024,
        timeoutSeconds=live.TIMEOUT,
    )
    pin = arena.profile(cli, model, defaults=True)
    pins = {k: dict(pin, defaults=dict(pin["defaults"], route=k, model=k)) for k in arena.PRODUCTS}
    pins["neverd"] = pin
    plan = arena.freeze(pins, "mock", holdout.MULTILINGUAL, draw="71" * 16)
    other = arena.freeze(pins, "mock", holdout.MULTILINGUAL, draw="95" * 16)
    languages = {"zh" if k == "zh_CN" else k.replace("_", "-") for k in deepseek.REVISIONS}
    families = {"exception", "negation", "assistant", "table", "reopen", "cross"}
    tasks = plan["tasks"]
    assert len(tasks) == len({t["taskDigest"] for t in tasks}) == 66
    assert {(t["family"], t["language"]) for t in tasks} == {
        (f, lang) for f in families for lang in languages
    }
    assert all(
        (t["language"].split("-")[0] != t["queryLanguage"].split("-")[0])
        == (t["family"] == "cross")
        for t in tasks
    )
    used = {t["taskDigest"] for suite in holdout.PANELS for t in holdout.frozen(suite)}
    used.update(t["taskDigest"] for t in other["tasks"])
    assert used.isdisjoint(t["taskDigest"] for t in tasks)
    print("RUN study_v7_draw")
    slots = list(arena.roster(plan))
    assert len(slots) == len({arena.identifier(r) for r in slots}) == 1320
    assert not any({"draw", "answers", "expected"} & r.keys() for r in slots)
    print("RUN study_v7_roster")
    altered = deepcopy(plan)
    altered["tasks"][0]["answers"][-1] = "OK"
    reject("altered_key", lambda: arena.qualify(altered, []))
    own = list(arena.record(plan, cli, model, server))
    assert len(own) == 264
    # This is solely a test of the organizer, not a comparison of products.
    replies = {(r["case"], r["track"], r["repeat"]): r for r in own}
    mocks = [dict(replies[(s["case"], s["track"], s["repeat"])], **s) for s in slots]
    reject("duplicate_slot", lambda: arena.qualify(plan, own + [own[0]]))
    reject("mixed_draw", lambda: arena.qualify(other, own))
    reject("changed_budget", lambda: arena.qualify(plan, [dict(own[0], output=512)]))
    missing, ranked = arena.evaluate(plan, own)
    assert not ranked and missing["comparison"] is None and missing["defaultExperience"] is None
    assert all(c["qualifiedOfScheduled"] is None for c in missing["coverage"] if not c["received"])
    print("RUN study_v7_unmeasured")
    different = deepcopy(pins)
    different["codex"]["matched"] = dict(pin["matched"], output=512)
    alternate = arena.freeze(different, "mock", holdout.MULTILINGUAL, draw=plan["draw"])
    foreign = [
        dict(
            replies[(s["case"], s["track"], s["repeat"])],
            **s,
            posts=[
                dict(p, cap=512) for p in replies[(s["case"], s["track"], s["repeat"])]["posts"]
            ],
        )
        for s in arena.roster(alternate)
        if s["product"] == "codex" and s["track"] == "matched"
    ]
    report, ranked = arena.evaluate(alternate, foreign)
    (changed,) = (c for c in report["coverage"] if c.get("received"))
    assert not ranked and changed["state"] == "different-route-or-budget"
    assert changed["qualifiedOfScheduled"] is None and "metrics" not in changed
    print("RUN study_v7_incomparable")
    verdict, matched = arena.evaluate(plan, mocks)
    assert len(matched) == 660
    for board in ("defaultExperience", "comparison"):
        overall = verdict[board]["overall"][0]
        assert len(overall["rows"]) == 5 and len(overall["pairs"]) == 10
        assert all(r["firstAttempt"]["passed"] == 66 for r in overall["rows"])
        print("RUN study_v7_" + board)
    for cell in verdict["coverage"]:
        assert set(cell["families"]) == families
        assert all(m["qualified"]["passed"] == 22 for m in cell["families"].values())
    row = deepcopy(next(r for r in own if r["track"] == "matched"))
    for post in row["posts"]:
        post["kind"] = "judge"
    _, cells = arena.qualify(plan, [row])
    assert not cells[arena.identifier(row)]["passed"]
    print("RUN study_v7_no_answer_post")
    for name, first, final, observed, correct in (
        ("choice", "00000138", "00000138", True, True),
        ("local_digits", "١٢٣٤٥٦٧٨", "١٢٣٤٥٦٧٨", True, True),
        ("wrong", "00000138", "00000139", True, False),
        ("empty", "", "", True, False),
        ("shape", "abcd", "abcd", True, False),
        ("lost", "00000138", "00000138", False, False),
    ):
        row = deepcopy(next(r for r in own if r["family"] == "assistant"))
        row["trace"][0]["answer"] = first
        row["trace"][1].update(answer=final, observed=observed)
        row.update(publicAnswer=final, passed=True)
        _, cells = arena.qualify(plan, [row])
        assert cells[arena.identifier(row)]["passed"] is correct
        print("RUN study_v7_assistant_" + name)


if __name__ == "__main__":
    assert __debug__
    with tempfile.TemporaryDirectory() as tmp:
        recovery(Path(tmp) / "trial")
    with live.replay.ThreadingHTTPServer(("127.0.0.1", 0), live.replay.Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            multilingual(Path(sys.argv[1]).resolve(), server)
        finally:
            server.shutdown()
