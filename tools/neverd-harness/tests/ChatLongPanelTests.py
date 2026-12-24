#!/usr/bin/env python3
"""Public v8 fixtures. Never contact an outside service or score a real peer."""

from copy import deepcopy
from pathlib import Path
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatPanelTests import MODEL, arena, holdout, live, plan_for, score


def check(label, ok):
    assert ok, label
    print("RUN long_contract_" + label, flush=True)


def reject(label, fn):
    try:
        fn()
    except ValueError:
        check(label, True)
        return
    raise AssertionError(label)


def controls(plan, own):
    tasks = plan["tasks"]
    check("languages", len({t["language"] for t in tasks}) == 11)
    check("long", len(tasks) == 44 and all(t["length"] == "long" for t in tasks))
    old = set(t["taskDigest"] for t in holdout.multilingual_tasks(plan["draw"]))
    other = set(t["taskDigest"] for t in holdout.long_tasks("cd" * 16, 128))
    check("draw", not (old | other).intersection(t["taskDigest"] for t in tasks))
    check(
        "blind",
        not any({"draw", "answers", "expected"} & slot.keys() for slot in arena.roster(plan)),
    )
    changed = deepcopy(plan)
    changed["tasks"][0]["answers"][-1] = "OK"
    reject("changed", lambda: arena.qualify(changed, []))
    changed = deepcopy(own[0])
    changed["posts"][0]["cap"] += 1
    reject("cap", lambda: arena.qualify(plan, [changed]))
    reject("duplicate", lambda: arena.qualify(plan, [own[0]] * 2))
    check("standalone", not arena.evaluate(plan, own)[1])
    edited = deepcopy(
        next(r for r in own if r["family"] == "continuation" and r["track"] == "matched")
    )
    edited["publicAnswer"] = edited["trace"][-1]["answer"] = edited["publicAnswer"] + " "
    _, cells = arena.qualify(plan, [edited])
    check("verbatim", not next(iter(cells.values()))["passed"])
    visit = dict(edited, returnVisit=dict(delayMs=86_400_000, elapsedMs=1200))
    reject("false_return", lambda: arena.qualify(plan, [visit]))
    restart = next(r for r in own if r["family"] == "restart")
    late = dict(restart, returnVisit=dict(delayMs=86_400_000, elapsedMs=1200))
    _, visits = arena.qualify(plan, [late])
    check("next_day", arena.family_metrics(list(visits.values()))["nextDayP95"]["ms"] == 1200)
    reject(
        "too_soon",
        lambda: arena.qualify(plan, [dict(late, returnVisit=dict(delayMs=3, elapsedMs=2))]),
    )
    # Exercise the full reporting contract with a second synthetic row per
    # trial. It has no account and no calls; this is not a product comparison.
    peer = "deepseek-harness"
    peers = [dict(r, product=peer, version="synthetic") for r in own]
    report, paired = arena.evaluate(plan, own + peers)
    for track, key in (("matched", "comparison"), ("defaults", "defaultExperience")):
        board = report[key]
        check(
            track + "_pairs",
            len(board["families"]) == 4
            and all(
                cells[0]["pairs"][0]["firstAttemptByTask"]["tasks"] == 11
                and cells[0]["pairs"][0]["taskDelta"]["ci95"] == [0, 0]
                for cells in board["families"].values()
            ),
        )
        info = next(
            i for i in report["coverage"] if i["product"] == "neverd" and i["track"] == track
        )
        metrics = info["families"]["continuation"]
        check(track + "_cost", metrics["costPerQualified"] is None)
        check(track + "_receipt", metrics["verificationCoverage"]["passed"] == 22)
        check(
            track + "_strict",
            metrics["firstAttempt"]["passed"] == 11 and metrics["observedCuts"] == 22,
        )
        check(track + "_human", not metrics["nextDayP95"]["n"])
    check("paired", len(paired) == 176)
    missing = [r for r in peers if r["track"] == "matched"][0]
    partial, export = arena.evaluate(plan, own + [r for r in peers if r is not missing])
    check(
        "incomplete", not export and partial["comparison"] is None and partial["defaultExperience"]
    )
    pins = deepcopy(plan["products"])
    pins[peer]["matched"] = dict(pins[peer]["matched"], route="other")
    mixed = arena.freeze(pins, "mock", plan["suite"], draw=plan["draw"])
    samples = [
        dict(r, planDigest=mixed["digest"], route=pins[r["product"]][r["track"]]["route"])
        for r in own + peers
    ]
    mismatch, export = arena.evaluate(mixed, samples)
    check("route", not export and mismatch["comparison"] is None and mismatch["defaultExperience"])
    for cap in (0, 1024):
        pins["neverd"]["matched"]["output"] = cap
        reject(f"unplanned_{cap}", lambda: arena.freeze(pins, "mock", plan["suite"]))


def main():
    cli = Path(sys.argv[1]).resolve()
    with live.replay.ThreadingHTTPServer(("127.0.0.1", 0), live.replay.Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for cap in (128, 512):
                pin = arena.profile(cli, MODEL, defaults=cap == 128)
                pin["matched"]["output"] = cap
                plan = plan_for(pin, peers=True, suite=holdout.LONG_DIALOGUE)
                own = list(arena.record(plan, cli, MODEL, server))
                _, cells = arena.qualify(plan, own)
                assert len(cells) == (176 if cap == 128 else 88)
                for row in cells.values():
                    assert row["passed"] and score.dialogue_proof(row) == (True, True), (
                        arena.identifier(row)
                    )
                if cap == 128:
                    controls(plan, own)
        finally:
            server.shutdown()
    print("PASS long-panel")


if __name__ == "__main__":
    main()
