#!/usr/bin/env python3
"""Compare matched chat trials without mixing routes, missing costs or live and mock data."""

import argparse
from collections import Counter, defaultdict
from decimal import Decimal
import hashlib
import itertools
import json
import math
import random
import re
import secrets
from pathlib import Path
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatReplay as replay  # noqa: E402

# These fields describe the experiment, not the product. Default settings
# have their own track and are reported, never equated to a matched budget.
INTERRUPTION = "interrupted-attempt-v1"
BLIND_SUITE = "dialogue-holdout-v6"
MULTILINGUAL = "dialogue-holdout-v7"
LONG_DIALOGUE = "dialogue-holdout-v8"
DRAWN_SUITES = (BLIND_SUITE, MULTILINGUAL, LONG_DIALOGUE)
DIMENSIONS = ("cache", "language", "length", "fault")
STRATA = ("source", "suite", "track", "model", "currency", *DIMENSIONS)
PROFILE = ("product", "version", "route", "context", "output", "timeoutSeconds", "effort")


def effort_policy(settings):
    """Keep Auto trials separate from historical server-default samples."""
    return settings.get("reasoningEffort") or "auto"


def task_digest(prompt, initial_context, expected, fault_plan):
    """Hash the planned task, never the product's answer, settings or random trial ID."""
    plan = ["chat-task-v1", prompt, initial_context, expected, fault_plan]
    data = json.dumps(
        plan, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False
    )
    return hashlib.sha256(data.encode()).hexdigest()


def reported_models(posts):
    return sorted({p["reportedModelHash"] for p in posts if p.get("reportedModelHash")})


def rate(values):
    """Wilson 95% interval. Missing optional observations are not successes."""
    values = [v for v in values if v is not None]
    n, k = len(values), sum(values)
    if not n:
        return {"n": 0, "passed": 0, "rate": None, "ci95": None}
    p, z = k / n, 1.95996398454
    center = (k + z * z / 2) / (n + z * z)
    margin = z * math.sqrt(k * (1 - p) + z * z / 4) / (n + z * z)
    return {
        "n": n,
        "passed": k,
        "rate": p,
        "ci95": [max(0, center - margin), min(1, center + margin)],
    }


def p95(values):
    samples = sorted(t for t in values if t is not None)
    return {
        "n": len(samples),
        "ms": samples[math.ceil(0.95 * len(samples)) - 1] if samples else None,
    }


def number(value):
    return type(value) in (int, float) and 0 <= value < math.inf


def validate_budget(row):
    if (
        not all(type(row[k]) is int and row[k] > 0 for k in ("context", "output", "timeoutSeconds"))
        or row["output"] >= row["context"]
        or not isinstance(row["effort"], str)
        or not row["effort"]
    ):
        raise ValueError("invalid budget")


def validate(row):
    if row.get("record") == INTERRUPTION:
        raise ValueError("interrupted campaign: not a scoreable sample")
    for key in (*STRATA, *PROFILE[:3], "case"):
        if not isinstance(row[key], str) or not row[key].strip():
            raise ValueError(f"invalid {key}")
    if row["track"] not in ("matched", "defaults") or row["source"] not in ("mock", "live"):
        raise ValueError("invalid track or source")
    if type(row.get("repeat", 1)) is not int or row.get("repeat", 1) < 1:
        raise ValueError("invalid repeat")
    if type(row.get("unsupported", False)) is not bool:
        raise ValueError("invalid support flag")
    if row.get("unsupported") is True:
        return
    if "taskDigest" in row and (
        not isinstance(row["taskDigest"], str)
        or not re.fullmatch("[a-f0-9]{64}", row["taskDigest"])
    ):
        raise ValueError("invalid task digest")
    if "publicPrompt" in row and not isinstance(row["publicPrompt"], str):
        raise ValueError("invalid public prompt")
    validate_budget(row)
    if type(row["passed"]) is not bool or type(row["manual"]) is not bool:
        raise ValueError("missing acceptance or follow-up outcome")
    if row.get("status") == "timeout" and row["passed"]:
        raise ValueError("a timed-out trial cannot pass")
    for key in ("correctionKept", "draftConsistent"):
        if row[key] is not None and type(row[key]) is not bool:
            raise ValueError(f"invalid {key}")
    rescues = row.get("rescues")
    if rescues is not None and (
        type(rescues) is not int or rescues < 0 or bool(rescues) != row["manual"]
    ):
        raise ValueError("inconsistent manual intervention count")
    visit = row.get("returnVisit")
    if visit is not None and (
        not isinstance(visit, dict)
        or set(visit) != {"delayMs", "elapsedMs"}
        or not number(visit["delayMs"])
        or visit["delayMs"] < 24 * 60 * 60 * 1000
        or not number(visit["elapsedMs"])
    ):
        raise ValueError("invalid next-day observation")
    first = row["firstTextMs"]
    if not number(row["elapsedMs"]) or (
        first is not None and (not number(first) or first > row["elapsedMs"])
    ):
        raise ValueError("invalid timing")
    for key in ("summaryWaitMs", "primaryElapsedMs", "verificationMs"):
        if row.get(key) is not None and (not number(row[key]) or row[key] > row["elapsedMs"]):
            raise ValueError(f"invalid {key}")
    if not isinstance(row["posts"], list) or (not row["posts"] and row["passed"]):
        raise ValueError("each attempt needs POST accounting")
    for post in row["posts"]:
        if (
            not isinstance(post["fingerprint"], str)
            or not post["fingerprint"].strip()
            or (post["cost"] is not None and not number(post["cost"]))
        ):
            raise ValueError("invalid POST accounting")
        for key in ("input", "output", "cached"):
            if key in post and (type(post[key]) is not int or post[key] < 0):
                raise ValueError(f"invalid POST {key}")
        if "cached" in post and post["cached"] > post.get("input", -1):
            raise ValueError("invalid cache receipt")
        revision = post.get("reportedModelHash")
        if revision is not None and (
            not isinstance(revision, str) or not re.fullmatch("[a-f0-9]{64}", revision)
        ):
            raise ValueError("invalid reported model hash")


def cost_sum(posts):
    if any(p["cost"] is None for p in posts):
        return None
    return sum((Decimal(str(p["cost"])) for p in posts), Decimal(0))


def missing_count(rows, missing):
    # A deadline can fire before the next request reaches the audit log.
    # Report a lower bound, not an invented POST or a second missing receipt.
    return sum(
        max(int(r.get("status") == "timeout"), sum(missing(p) for p in r["posts"]))
        for r in rows
    )


def measure(rows):
    accepted = rate([r["passed"] and not r["manual"] for r in rows])
    posts = [p for r in rows for p in r["posts"]]
    # A known pre-send failure costs nothing. An interrupted audit, even
    # after fully receipted turns, does not establish a total.
    timeouts = sum(r.get("status") == "timeout" for r in rows)
    total = None if timeouts or any(p.get("receipt") is False for p in posts) else cost_sum(posts)
    # Count the union, not the sum: a failed task may have discarded a
    # preview before its answer failed too. Keep the measured lower bound.
    wasted = [
        p
        for r in rows
        for p in r["posts"]
        if not r["passed"]
        or r["manual"]
        or p.get("kind") in ("unused-summary", "failed-summary")
        or p.get("failed")
    ]
    known = [p for p in wasted if p.get("receipt", True) and "input" in p and "output" in p]
    tokens = sum(p["input"] + p["output"] for p in known)
    cache_known = all(p.get("receipt", True) and "cached" in p and "input" in p for p in posts)
    inputs = sum(p["input"] for p in posts) if cache_known and not timeouts else 0
    unused = [p for p in posts if p.get("kind") == "unused-summary"]
    previews = [p for p in posts if p.get("kind") in (
        "prepared-summary", "failed-summary", "unused-summary"
    )]
    discarded = [p for p in previews if p["kind"] != "prepared-summary"]
    discarded_cost = None if timeouts else cost_sum(discarded)
    priced = [p for p in posts if p.get("receipt") is True and p.get("cost") is not None]
    waste = None if timeouts else cost_sum(unused)
    duplicates = sum(len(r["posts"]) - len({p["fingerprint"] for p in r["posts"]}) for r in rows)
    return dict(
        qualified=accepted,
        firstAttempt=rate([
            r["passed"] and not r["manual"] for r in rows if r.get("repeat", 1) == 1
        ]),
        rescuedTasks=sum(r["manual"] for r in rows),
        rescues=None if any(r["manual"] and r.get("rescues") is None for r in rows)
        else sum(r.get("rescues") or 0 for r in rows),
        nextDayP95=p95([r["returnVisit"]["elapsedMs"] for r in rows if r.get("returnVisit")]),
        falseSuccess=rate([
            not r["passed"] for r in rows
            if r.get("status") == "succeeded" and not r.get("unverifiedDialogue")
        ]),
        correction=rate([r["correctionKept"] for r in rows]),
        consistency=rate([r["draftConsistent"] for r in rows]),
        posts=len(posts),
        timedOutTrials=timeouts,
        missingUsage=missing_count(
            rows, lambda p: p.get("receipt") is False or "input" not in p or "output" not in p
        ),
        missingCache=missing_count(rows, lambda p: p.get("receipt") is False or "cached" not in p),
        observedCacheHitRate=sum(p["cached"] for p in posts) / inputs if inputs else None,
        wastedPosts=len(wasted),
        knownWastedTokens=tokens,
        wastedTokens=tokens if not timeouts and len(known) == len(wasted) else None,
        previewHit=rate([p["kind"] == "prepared-summary" for p in previews]),
        discardedSummaryPosts=len(discarded),
        discardedSummaryCost=str(discarded_cost) if discarded_cost is not None else None,
        pricedPostCoverage=len(priced) / len(posts) if posts and not timeouts else None,
        missingPrices=sum(p.get("receipt") is True and p.get("cost") is None for p in posts),
        unusedSummaryPosts=len(unused),
        unusedSummaryTokens=sum(p["input"] + p["output"] for p in unused)
        if not timeouts and all("input" in p and "output" in p for p in unused)
        else None,
        unusedSummaryCost=str(waste) if waste is not None else None,
        duplicatePosts=duplicates,
        firstTextP95=p95([r["firstTextMs"] for r in rows]),
        summaryWaitP95=p95([r.get("summaryWaitMs") for r in rows]),
        primaryElapsedP95=p95([r.get("primaryElapsedMs") for r in rows]),
        verificationP95=p95([r.get("verificationMs") for r in rows]),
        elapsedP95=p95([r["elapsedMs"] for r in rows]),
        qualifiedElapsedP95=p95([r["elapsedMs"] for r in rows if r["passed"] and not r["manual"]]),
        missingCosts=missing_count(rows, lambda p: p["cost"] is None),
        totalCost=str(total) if total is not None else None,
        costPerQualified=str(total / accepted["passed"])
        if total is not None and accepted["passed"]
        else None,
    )


def scoreboard(rows, ratings=None, *, collect=None):
    groups = defaultdict(lambda: defaultdict(dict))
    overall = defaultdict(lambda: defaultdict(dict))
    unsupported = []
    unavailable = set()
    identities = set()
    for sample in rows:
        row = {"fault": "unspecified", "repeat": 1, **sample}
        validate(row)
        axes = STRATA + (PROFILE[2:] if row["track"] == "matched" else ("route",))
        # A registered default-experience panel compares products as
        # configured. Never collapse route/model strata on the matched track.
        drawn = row["suite"] in DRAWN_SUITES
        experience = drawn and row["track"] == "defaults"
        if drawn:
            if not re.fullmatch("[a-f0-9]{64}", row.get("planDigest", "")):
                raise ValueError("missing frozen study identity")
            axes = (tuple(k for k in STRATA if k != "model") if experience else axes) + ("planDigest",)
        budget_known = all(type(row.get(k)) is int for k in PROFILE[3:6]) and isinstance(
            row.get("effort"), str
        )
        if budget_known:
            identity = tuple(row[k] for k in (*STRATA, *PROFILE, "case", "repeat"))
            if identity in identities:
                raise ValueError(f"duplicate trial: {row['case']}")
            identities.add(identity)
        if row.get("unsupported") is True:
            unsupported.append({k: row[k] for k in (*STRATA, *PROFILE[:3], "case", "repeat")})
            coverage_axes = axes if budget_known else (*STRATA, "route")
            unavailable.add(tuple((k, row[k]) for k in coverage_axes))
            unavailable.add(tuple((k, row[k]) for k in coverage_axes if k not in DIMENSIONS))
            continue
        # A direct import may not have passed through the panel organizer.
        verify_dialogue(row)
        group = tuple((k, row[k]) for k in axes)
        settings = tuple((k, row[k]) for k in PROFILE)
        if experience:
            settings += (("model", row["model"]),)
        cells = groups[group][settings]
        trial = tuple(row[k] for k in (*DIMENSIONS, "case", "repeat"))
        if trial in cells:
            raise ValueError(f"duplicate trial: {row['case']}")
        cells[trial] = row
        model = tuple((k, v) for k, v in group if k not in DIMENSIONS)
        overall[model][settings][trial] = row
    if not groups and not unsupported:
        raise ValueError("no trials")
    return {
        "boards": panels(groups, unavailable, ratings, collect),
        "overall": panels(overall, unavailable, ratings),
        "unsupported": unsupported,
    }


def paired_counts(outcomes):
    # Conditional Wilson interval on decisive pairs, not on all attempts.
    left, right = outcomes.count(1), outcomes.count(-1)
    return dict(
        leftWins=left,
        rightWins=right,
        ties=outcomes.count(0),
        leftShare=rate([x > 0 for x in outcomes if x]),
    )


def clustered_difference(tasks, outcomes):
    """Paired left minus right. Resample whole tasks, not trial rows."""
    grouped = defaultdict(list)
    for task, delta in zip(tasks, outcomes, strict=True):
        grouped[task].append(delta)
    means = [sum(values) / len(values) for _, values in sorted(grouped.items())]
    n = len(means)
    interval = None
    if n >= 2:
        # Keep the percentile bootstrap reproducible across input orderings.
        rng = random.Random(0)
        draws = sorted(math.fsum(rng.choices(means, k=n)) / n for _ in range(2000))
        interval = [draws[49], draws[1949]]
    return dict(tasks=n, mean=math.fsum(means) / n, ci95=interval)


def compare(products, left, right, ratings, collect):
    wins, votes, tasks = [], [], []
    first, first_tasks = [], []
    for trial, a in products[left].items():
        b = products[right][trial]
        tasks.append(a["taskDigest"])
        wins.append((a["passed"] and not a["manual"]) - (b["passed"] and not b["manual"]))
        if a["repeat"] == 1:
            first.append(wins[-1])
            first_tasks.append(tasks[-1])
        if collect is not None or ratings is not None:
            # Bind judgments to the exact samples, even if input files are reordered.
            # A vote on a final-answer-only sheet did not review earlier turns.
            payload = [a, b]
            if isinstance(a.get("script"), list) and len(a["script"]) > 1:
                payload = ["public-turns-v1", a, b]
            data = json.dumps(payload, sort_keys=True, allow_nan=False).encode()
            digest = hashlib.sha256(data).hexdigest()
            if collect is not None:
                collect[digest] = (a, b)
            if ratings is not None:
                votes.append(ratings[digest])
    pair = dict(left=dict(left), right=dict(right), qualified=paired_counts(wins))
    pair["taskDelta"] = clustered_difference(tasks, wins)
    if first and first != wins:
        pair["firstAttemptByTask"] = clustered_difference(first_tasks, first)
    elif first:
        pair["firstAttemptByTask"] = pair["taskDelta"]
    if votes:
        pair["preference"] = paired_counts(votes)
        pair["preferenceByTask"] = clustered_difference(tasks, votes)
    return pair


def verified_stops(replies):
    for i, post in enumerate(replies):
        if "boundaryRetry" not in post:
            if post.get("limited") is not (i < len(replies) - 1):
                return False
            continue
        # The runtime can reject a completed continuation at the join.
        # Require a real cut, that exact retry ordinal and a new final
        # continuation, never a guessed retry or duplicate transmission.
        if (
            i == 0
            or i != len(replies) - 2
            or post["kind"] != "continuation"
            or post.get("limited") is not False
            or type(post["boundaryRetry"]) is not int
            or post["boundaryRetry"] != i + 1
            or replies[-1]["kind"] != "continuation"
            or post["fingerprint"] == replies[-1]["fingerprint"]
        ):
            return False
    return True


def delivery(replies):
    """A partial answer cannot be closed by a judge, summary or later turn."""
    if not replies or replies[0]["kind"] != "answer":
        return False
    if any(p.get("failed") or p.get("contextExceeded") for p in replies):
        return False
    if any(p["kind"] != "continuation" for p in replies[1:]):
        return False
    if any(
        p.get("receipt") is not True or type(p.get("limited")) is not bool
        or not p.get("providerStop")
        for p in replies
    ):
        return None
    # A claimed boolean alone is not proof. The same provider stop vocabulary
    # must describe every answer and continuation in this step.
    return verified_stops(replies) and any(
        all(p["providerStop"] == stops[p["limited"]] for p in replies)
        for stops in replay.CHAT_STOPS.values()
    )


def dialogue_proof(row, phases=None):
    """Return separate tri-state history and delivery evidence for a public script."""
    script, trace = row.get("script"), row.get("trace")
    if not script or not trace:
        return None, None
    if not isinstance(trace, list) or not isinstance(script, list) or len(trace) > len(script):
        raise ValueError("invalid dialogue trace")
    history, deliveries = [], []
    cursor = 0
    for action, step in zip(script, trace):
        n = step["posts"]
        if type(n) is not int or n < 0 or step["action"] != action["action"]:
            raise ValueError("invalid dialogue step")
        posts = row["posts"][cursor : cursor + n]
        cursor += n
        # Routing calls are billable, but never receive the answer history.
        checks = step.get("historyChecks", [])
        if not isinstance(checks, list):
            raise ValueError("invalid dialogue history receipts")
        public = [p for p in posts if p["kind"] != "judge"]
        for index, post in enumerate(public):
            kind = post["kind"]
            if kind not in ("answer", "summary", "continuation"):
                raise ValueError("unexpected dialogue phase")
            match = None
            if len(checks) == len(public):
                c = checks[index]
                if not isinstance(c, dict) or not all(
                    isinstance(c.get(k), str) and re.fullmatch("[0-9a-f]{64}", c[k])
                    for k in ("expected", "actual")
                ):
                    raise ValueError("invalid dialogue history digest")
                match = (
                    c.get("kind") == kind and c.get("sourceValid", kind == "answer") is True
                    and c["expected"] == c["actual"]
                )
            if phases is not None:
                phases[kind].append(match)
            history.append(match)
        if step["action"] == "cancel":
            deliveries.append(step["status"] == "cancelled" and step["observed"] is True)
        elif (
            step["status"] != "succeeded" or step["observed"] is not True
            or not step["answer"].strip() or not posts
            or posts[-1]["kind"] not in ("answer", "continuation")
        ):
            deliveries.append(False)
        else:
            deliveries.append(delivery([p for p in public if p["kind"] != "summary"]))
    if cursor != len(row["posts"]):
        raise ValueError("missing dialogue POSTs")
    if len(trace) != len(script) or row["status"] != "succeeded":
        deliveries.append(False)

    def proven(values):
        return False if False in values else None if not values or None in values else True

    return proven(history), proven(deliveries)


def dialogue_gaps(row):
    if row["source"] != "live" or row.get("status") != "succeeded" or (
        "script" not in row and row["suite"] not in DRAWN_SUITES
    ):
        return set()
    history, delivered = dialogue_proof(row)
    gaps = set()
    if history is not True:
        gaps.add("history-mismatch" if history is False else "unverified-history")
    if delivered is not True:
        gaps.add("invalid-delivery" if delivered is False else "unverified-delivery")
    return gaps


def verify_dialogue(row):
    # Reject a positive claim, never promote a failed or manually rescued row.
    gaps = dialogue_gaps(row)
    if gaps:
        row["passed"] = False
    if gaps and not gaps & {"invalid-delivery", "history-mismatch"}:
        row["unverifiedDialogue"] = True
    else:
        row.pop("unverifiedDialogue", None)


def evidence_gaps(rows):
    """Unpriced or incomplete live records are still descriptive observations."""
    gaps = set()
    for row in rows:
        if row.get("status") == "timeout":
            gaps.add("incomplete-accounting")
        if row["source"] != "live":
            continue
        gaps.update(dialogue_gaps(row))
        posts = row["posts"]
        if row.get("status") == "succeeded" and (not posts or posts[-1].get("failed")):
            gaps.add("missing-successful-post")
        for p in posts:
            if p.get("receipt") is not True or "input" not in p or "output" not in p:
                gaps.add("missing-usage")
            if row["track"] != "matched":
                continue
            if not p.get("reportedModelHash") or p.get("reportedModelChanged"):
                gaps.add("unverified-model")
            if type(p.get("cap")) is not int or p["cap"] != row["output"]:
                gaps.add("unverified-cap")
            if p.get("output", 0) > row["output"]:
                gaps.add("exceeded-budget")
    return sorted(gaps)


def panels(groups, unavailable, ratings, collect=None):
    result = []
    for group, products in sorted(groups.items()):
        # Never reward a missing hard case. Unequal panels get descriptive
        # results only; failures in the input stay in the denominator.
        panel = {tuple(sorted(cases)) for cases in products.values()}
        # A repeat is another observation of the same task. Check across
        # repeats as well as paired products. Legacy rows remain descriptive.
        tasks = {}
        matched = len(panel) == 1
        for cases in products.values():
            for trial, row in cases.items():
                task = row.get("taskDigest"), row.get("publicPrompt")
                if not task[0] or tasks.setdefault(trial[:-1], task) != task:
                    matched = False
        coarse_group = tuple((k, v) for k, v in group if k in STRATA or k == "route")
        complete = group not in unavailable and coarse_group not in unavailable
        revisions = reported_models(
            p for cases in products.values() for r in cases.values() for p in r["posts"]
        )
        gaps = evidence_gaps(row for cases in products.values() for row in cases.values())
        drawn = dict(group)["suite"] in DRAWN_SUITES
        experience = drawn and dict(group)["track"] == "defaults"
        comparable = (
            complete and matched and len(products) > 1
            and (experience or len(revisions) <= 1) and not gaps
        )
        repeated = matched and min(Counter(t[:-1] for t in next(iter(panel))).values()) >= 2
        board, pairs = [], []
        for settings, cases in sorted(products.items()):
            board.append({**dict(settings), **measure(list(cases.values()))})
        if comparable:
            metric = "firstAttempt" if drawn else "qualified"
            board.sort(key=lambda r: -(r[metric]["rate"] or 0))
            for left, right in itertools.combinations(sorted(products), 2):
                pairs.append(compare(products, left, right, ratings, collect))
        result.append(
            {
                **dict(group),
                "reportedModelHashes": revisions,
                "evidenceGaps": gaps,
                "tasksMatched": matched,
                "comparable": comparable,
                "repeated": repeated,
                "rows": board,
                "pairs": pairs,
            }
        )
    return result


def blind_pairs(rows):
    pairs = {}
    report = scoreboard(rows, collect=pairs)
    if (
        not pairs
        or report["unsupported"]
        or not all(b["comparable"] and b["repeated"] for b in report["overall"])
    ):
        raise ValueError("blind review requires complete repeated pairs on the same service")
    return pairs


def public_dialogue(script):
    return "\n".join(f"[{s['action']}] {s['prompt']}" for s in script)


def blind_answer(row):
    # Use the public script, never a workspace lookup or fields from a
    # provider transcript. An unobserved turn is distinct from an empty reply.
    if "script" not in row and row["suite"] not in DRAWN_SUITES:
        return row["publicAnswer"]
    script, trace = row.get("script"), row.get("trace")
    if (
        not isinstance(script, list) or not script
        or not isinstance(trace, list) or len(trace) > len(script)
        or any(not isinstance(s, dict) or not isinstance(s.get("prompt"), str)
               or not isinstance(s.get("action"), str) for s in script)
        or public_dialogue(script) != row["publicPrompt"]
    ):
        raise ValueError("missing or inconsistent public script")
    turns = []
    for step, result in zip(script, trace):
        if (
            not isinstance(result, dict) or result.get("action") != step["action"]
            or not isinstance(result.get("answer"), str)
        ):
            raise ValueError("invalid public turn")
        turns.append(dict(prompt=step["prompt"], answer=result["answer"]))
    if (
        (turns[-1]["answer"] if turns else "") != row["publicAnswer"]
        or (row["passed"] and len(trace) != len(script))
    ):
        raise ValueError("inconsistent public dialogue")
    return turns if len(script) > 1 else row["publicAnswer"]


def blind_sheet(rows):
    # Public test material must be supplied explicitly. No transcript lookup,
    # inferred prompt, product name, audit data, score or latency in the sheet.
    sheet, key = [], {}
    for digest, (a, b) in blind_pairs(rows).items():
        if (
            a.get("publicPrompt") != b.get("publicPrompt")
            or a.get("script") != b.get("script")
            or not isinstance(a.get("publicPrompt"), str)
            or not a["publicPrompt"].strip()
            or not all(isinstance(r.get("publicAnswer"), str) for r in (a, b))
        ):
            raise ValueError("blind review needs matching public prompts and public answers")
        token = secrets.token_hex(16)
        flip = bool(secrets.randbits(1))
        if flip:
            a, b = b, a
        sheet.append(
            dict(id=token, prompt=a["publicPrompt"], A=blind_answer(a), B=blind_answer(b))
        )
        key[token] = dict(pair=digest, flip=flip)
    secrets.SystemRandom().shuffle(sheet)
    return sheet, key


def blind_ratings(rows, key, votes):
    pairs = blind_pairs(rows)
    ratings = {}
    if len(key) != len(pairs) or len(votes) != len(pairs):
        raise ValueError("incomplete judgments")
    for vote in votes:
        entry = key.get(vote["id"])
        if (
            not entry
            or entry["pair"] not in pairs
            or entry["pair"] in ratings
            or type(entry["flip"]) is not bool
            or vote["winner"] not in ("A", "B", "tie")
        ):
            raise ValueError("invalid, duplicate or stale judgment")
        choice = {"A": 1, "B": -1, "tie": 0}[vote["winner"]]
        ratings[entry["pair"]] = -choice if entry["flip"] else choice
    return ratings


def mock_posts(kinds, requests, replies):
    posts = []
    for kind, body, answer in zip(kinds, requests, replies, strict=True):
        usage = answer["usage"]
        # Fixture units only; never a provider tariff.
        cost = (
            usage["prompt_cache_hit_tokens"]
            + 10 * usage["prompt_cache_miss_tokens"]
            + 20 * usage["completion_tokens"]
        ) / 1000000
        wire = json.dumps(body, sort_keys=True, separators=(",", ":"))
        posts.append(
            dict(
                kind=kind,
                fingerprint=hashlib.sha256(wire.encode()).hexdigest(),
                input=usage["prompt_tokens"],
                cached=usage["prompt_cache_hit_tokens"],
                output=usage["completion_tokens"],
                cost=cost,
            )
        )
    return posts


def fixture(cli):
    replay.args = argparse.Namespace(cli=cli)
    replay.passed = set()
    version = hashlib.sha256(Path(cli).read_bytes()).hexdigest()
    samples = []
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as server:
        replay.server = server
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for track, model, cache, language, length, fault, repeat in itertools.product(
                ("matched", "defaults"),
                ("deepseek-flash", "deepseek-v4-pro"),
                ("cold", "warm"),
                ("en", "mixed"),
                ("short", "long"),
                ("cutoff", "empty"),
                (1, 2),
            ):
                label = f"{track}_{model}_{cache}_{language}_{length}"
                if (fault, repeat) != ("cutoff", 1):
                    label += f"_{fault}_{repeat}"
                correction = (
                    "Blue kite: 37, not 42."
                    if language == "en"
                    else "蓝风筝 Blue kite：37，不是 42。"
                )
                prompt = "How many?" if language == "en" else "How many? 请确认数量。"
                long = length == "long"
                cached = 90 if cache == "warm" else 0

                def reply(text, stop="stop"):
                    return replay.chat(text, stop, cached=cached, native=True)

                history = "Noted. " * (1100 if long else 1)
                replies = [reply(history)]
                kinds = ["setup"]
                if long:
                    replies.append(reply(replay.SUMMARY))
                    kinds.append("unused-summary")
                draft = replay.DRAFT if fault == "cutoff" else ""
                replies.extend([reply(draft, "length" if draft else "stop"), reply("37")])
                kinds.extend(["answer", "recovery"])
                with replay.case(
                    "score_" + label,
                    replies,
                    model=model,
                    useModelDefaults=track == "defaults",
                ) as c:
                    start = time.monotonic()
                    c.ask(correction)
                    if long:
                        assert c.manage("prepare")
                        c.wait_summary("ready")
                        assert c.manage("cancel")
                        assert c.usage["previewTotals"]["unused"] == 1
                    primary = time.monotonic()
                    row = c.ask(prompt)
                    end = time.monotonic()
                    phases = row["turnUsage"]["phases"]
                    settings = c.state["modelSettings"]
                    actual = (settings["contextTokens"], settings["outputTokens"])
                    assert actual == ((1048576, 256000) if track == "defaults" else (64000, 4096))
                    assert row["turnUsage"]["cached"] == 2 * cached
                    assert (
                        sum(phases.get(k, {}).get("requests", 0) for k in ("answer", "retry")) == 2
                    )
                    posts = mock_posts(kinds, c.requests, replies)
                    samples.append(
                        dict(
                            source="mock",
                            suite="public-chat-v1",
                            track=track,
                            model=model,
                            currency="test-unit",
                            cache=cache,
                            language=language,
                            length=length,
                            product="NeverD",
                            version=version,
                            route="loopback-chat",
                            context=actual[0],
                            output=actual[1],
                            timeoutSeconds=settings["timeoutSeconds"],
                            effort=effort_policy(settings),
                            case="correct-and-continue",
                            repeat=repeat,
                            fault=fault,
                            taskDigest=task_digest(
                                prompt, [correction, history], draft + "37", [fault, draft, long]
                            ),
                            status=row["status"],
                            publicPrompt=correction + " " + prompt,
                            publicAnswer=row["text"],
                            passed=row["text"] == draft + "37",
                            manual=False,
                            correctionKept=all(correction in str(r) for r in c.requests[-2:]),
                            draftConsistent=(
                                row["text"].startswith(draft) and row["text"].count(draft) == 1
                                if draft
                                else None
                            ),
                            firstTextMs=phases["firstTextMs"],
                            elapsedMs=round((end - start) * 1000),
                            primaryElapsedMs=round((end - primary) * 1000),
                            posts=posts,
                        )
                    )
        finally:
            server.shutdown()
    assert len(replay.passed) == len(samples) == 128
    return samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--replay", metavar="CLI")
    action.add_argument("--input", metavar="TRIALS.jsonl", nargs="+")
    parser.add_argument("--samples", type=Path)
    parser.add_argument("--report", type=Path)
    review = parser.add_mutually_exclusive_group()
    review.add_argument("--blind-sheet", type=Path)
    review.add_argument("--judgments", type=Path)
    parser.add_argument("--blind-key", type=Path)
    args = parser.parse_args()
    if bool(args.blind_key) != bool(args.blind_sheet or args.judgments) or (
        args.blind_key and args.replay
    ):
        parser.error("use --input and --blind-key with --blind-sheet or --judgments")
    if args.replay and not __debug__:
        parser.error("replay requires assertions")
    try:
        samples = (
            fixture(args.replay)
            if args.replay
            else [
                json.loads(line)
                for name in args.input
                for line in Path(name).read_text(encoding="utf-8").splitlines()
                if line.strip()
            ]
        )
        ratings = None
        if args.blind_sheet:
            sheet, key = blind_sheet(samples)
            with args.blind_key.open("x", encoding="utf-8") as private:
                json.dump(key, private)
            with args.blind_sheet.open("x", encoding="utf-8") as public:
                json.dump(sheet, public, ensure_ascii=False, indent=2)
        if args.judgments:
            ratings = blind_ratings(
                samples,
                json.loads(args.blind_key.read_text(encoding="utf-8")),
                json.loads(args.judgments.read_text(encoding="utf-8")),
            )
        report = scoreboard(samples, ratings)
        if args.samples:
            with args.samples.open("x", encoding="utf-8") as raw:
                for sample in samples:
                    raw.write(json.dumps(sample) + "\n")
        if args.report:
            with args.report.open("x", encoding="utf-8") as out:
                out.write(json.dumps(report, indent=2) + "\n")
        elif not args.replay:
            print(json.dumps(report, sort_keys=True))
    except (KeyError, TypeError, ValueError, OSError) as e:
        parser.error(str(e))
    if args.replay:
        assert len(report["boards"]) == 64
        for board in report["boards"]:
            cell = board["rows"][0]
            assert board["repeated"]
            assert cell["qualified"]["passed"] == cell["correction"]["passed"] == 2
            assert cell["consistency"]["passed"] == (2 if board["fault"] == "cutoff" else 0)
            assert cell["costPerQualified"] and cell["duplicatePosts"] == 0
        print("Passed 128 scorecard replays")


if __name__ == "__main__":
    main()
