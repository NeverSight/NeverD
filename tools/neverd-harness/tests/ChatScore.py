#!/usr/bin/env python3
"""Compare matched chat trials without mixing routes, missing costs or live and mock data."""

import argparse
from collections import defaultdict
from decimal import Decimal
import hashlib
import itertools
import json
import math
from pathlib import Path
import sys
import threading
import time

# These fields describe the experiment, not the product. Default settings
# have their own track and are reported, never equated to a matched budget.
STRATA = ("source", "suite", "track", "model", "currency", "cache", "language", "length")
PROFILE = ("product", "version", "route", "context", "output", "timeoutSeconds", "effort")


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


def validate(row):
    for key in (*STRATA, *PROFILE[:3], "case"):
        if not isinstance(row[key], str) or not row[key].strip():
            raise ValueError(f"invalid {key}")
    if row["track"] not in ("matched", "defaults") or row["source"] not in ("mock", "live"):
        raise ValueError("invalid track or source")
    if type(row.get("unsupported", False)) is not bool:
        raise ValueError("invalid support flag")
    if row.get("unsupported") is True:
        return
    if (
        not all(type(row[k]) is int and row[k] > 0 for k in ("context", "output", "timeoutSeconds"))
        or row["output"] >= row["context"]
        or not isinstance(row["effort"], str)
        or not row["effort"]
    ):
        raise ValueError("invalid budget")
    if type(row["passed"]) is not bool or type(row["manual"]) is not bool:
        raise ValueError("missing acceptance or follow-up outcome")
    for key in ("correctionKept", "draftConsistent"):
        if row[key] is not None and type(row[key]) is not bool:
            raise ValueError(f"invalid {key}")
    first = row["firstTextMs"]
    if not number(row["elapsedMs"]) or (
        first is not None and (not number(first) or first > row["elapsedMs"])
    ):
        raise ValueError("invalid timing")
    if not isinstance(row["posts"], list) or (not row["posts"] and row["passed"]):
        raise ValueError("each attempt needs POST accounting")
    for post in row["posts"]:
        if (
            not isinstance(post["fingerprint"], str)
            or not post["fingerprint"].strip()
            or (post["cost"] is not None and not number(post["cost"]))
        ):
            raise ValueError("invalid POST accounting")


def measure(rows):
    accepted = rate([r["passed"] and not r["manual"] for r in rows])
    costs = [p["cost"] for r in rows for p in r["posts"]]
    total = None if None in costs else sum((Decimal(str(c)) for c in costs), Decimal(0))
    duplicates = sum(len(r["posts"]) - len({p["fingerprint"] for p in r["posts"]}) for r in rows)
    return dict(
        qualified=accepted,
        correction=rate([r["correctionKept"] for r in rows]),
        consistency=rate([r["draftConsistent"] for r in rows]),
        posts=len(costs),
        duplicatePosts=duplicates,
        firstTextP95=p95([r["firstTextMs"] for r in rows]),
        elapsedP95=p95([r["elapsedMs"] for r in rows]),
        qualifiedElapsedP95=p95([r["elapsedMs"] for r in rows if r["passed"] and not r["manual"]]),
        missingCosts=costs.count(None),
        totalCost=str(total) if total is not None else None,
        costPerQualified=str(total / accepted["passed"])
        if total is not None and accepted["passed"]
        else None,
    )


def scoreboard(rows):
    groups = defaultdict(lambda: defaultdict(dict))
    overall = defaultdict(lambda: defaultdict(dict))
    unsupported = []
    unavailable = set()
    identities = set()
    for row in rows:
        validate(row)
        axes = STRATA + PROFILE[2:] if row["track"] == "matched" else STRATA
        budget_known = all(type(row.get(k)) is int for k in PROFILE[3:6]) and isinstance(row.get("effort"), str)
        if budget_known:
            identity = tuple(row[k] for k in (*STRATA, *PROFILE, "case"))
            if identity in identities:
                raise ValueError(f"duplicate trial: {row['case']}")
            identities.add(identity)
        if row.get("unsupported") is True:
            unsupported.append({k: row[k] for k in (*STRATA, *PROFILE[:3], "case")})
            coverage_axes = axes if budget_known else STRATA
            unavailable.add(tuple((k, row[k]) for k in coverage_axes))
            unavailable.add(tuple((k, row[k]) for k in coverage_axes if k not in ("language", "cache", "length")))
            continue
        group = tuple((k, row[k]) for k in axes)
        settings = tuple((k, row[k]) for k in PROFILE)
        cells = groups[group][settings]
        if row["case"] in cells:
            raise ValueError(f"duplicate trial: {row['case']}")
        cells[row["case"]] = row
        model = tuple((k, v) for k, v in group if k not in ("language", "cache", "length"))
        trial = (row["cache"], row["language"], row["length"], row["case"])
        overall[model][settings][trial] = row
    if not groups and not unsupported:
        raise ValueError("no trials")
    return {"boards": panels(groups, unavailable), "overall": panels(overall, unavailable), "unsupported": unsupported}


def panels(groups, unavailable):
    result = []
    for group, products in sorted(groups.items()):
        # Never reward a missing hard case. Unequal panels get descriptive
        # results only; failures in the input stay in the denominator.
        panel = {tuple(sorted(cases)) for cases in products.values()}
        coarse_group = tuple((k, v) for k, v in group if k in STRATA)
        complete = group not in unavailable and coarse_group not in unavailable
        comparable = complete and len(products) > 1 and len(panel) == 1
        board = []
        for settings, cases in sorted(products.items()):
            board.append({**dict(settings), **measure(list(cases.values()))})
        if comparable:
            board.sort(key=lambda r: -r["qualified"]["rate"])
        result.append({**dict(group), "comparable": comparable, "rows": board})
    return result


def fixture(cli):
    # -I omits the script's directory; import just the sibling loopback fixture.
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import ChatReplay as replay

    replay.args = argparse.Namespace(cli=cli)
    replay.passed = set()
    version = hashlib.sha256(Path(cli).read_bytes()).hexdigest()
    samples = []
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as server:
        replay.server = server
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for track, model, cache, language, length in itertools.product(
                ("matched", "defaults"),
                ("deepseek-flash", "deepseek-v4-pro"),
                ("cold", "warm"),
                ("en", "mixed"),
                ("short", "long"),
            ):
                label = f"{track}_{model}_{cache}_{language}_{length}"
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

                replies = [reply("Noted. " * (1100 if long else 1))]
                kinds = ["setup"]
                if long:
                    replies.append(reply(replay.SUMMARY))
                    kinds.append("unused-summary")
                replies.extend([reply(replay.DRAFT, "length"), reply("37")])
                kinds.extend(["answer", "recovery"])
                with replay.case(
                    "score_" + label,
                    replies,
                    model=model,
                    useModelDefaults=track == "defaults",
                ) as c:
                    c.ask(correction)
                    if long:
                        assert c.manage("prepare")
                        c.wait_summary("ready")
                        assert c.manage("cancel")
                        assert c.usage["previewTotals"]["unused"] == 1
                    start = time.monotonic()
                    row = c.ask(prompt)
                    elapsed = round((time.monotonic() - start) * 1000)
                    phases = row["turnUsage"]["phases"]
                    settings = c.state["modelSettings"]
                    actual = (settings["contextTokens"], settings["outputTokens"])
                    assert actual == ((1048576, 256000) if track == "defaults" else (64000, 4096))
                    assert row["turnUsage"]["cached"] == 2 * cached
                    assert (
                        sum(phases.get(k, {}).get("requests", 0) for k in ("answer", "retry")) == 2
                    )
                    posts = []
                    for kind, body, answer in zip(kinds, c.requests, replies, strict=True):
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
                            effort=settings.get("reasoningEffort") or "server-default",
                            case="correct-and-continue",
                            passed=row["text"] == replay.DRAFT + "37",
                            manual=False,
                            correctionKept=all(correction in str(r) for r in c.requests[-2:]),
                            draftConsistent=row["text"].startswith(replay.DRAFT)
                            and row["text"].count(replay.DRAFT) == 1,
                            firstTextMs=phases["firstTextMs"],
                            elapsedMs=elapsed,
                            posts=posts,
                        )
                    )
        finally:
            server.shutdown()
    assert len(replay.passed) == len(samples) == 32
    return samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--replay", metavar="CLI")
    action.add_argument("--input", metavar="TRIALS.jsonl", nargs="+")
    parser.add_argument("--samples", type=Path)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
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
        report = scoreboard(samples)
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
        assert len(report["boards"]) == 32
        for board in report["boards"]:
            cell = board["rows"][0]
            assert all(cell[k]["passed"] == 1 for k in ("qualified", "correction", "consistency"))
            assert cell["costPerQualified"] and cell["duplicatePosts"] == 0
        print("Passed 32 scorecard replays")


if __name__ == "__main__":
    main()
