"""Non-text observations for built-in public correction trials, not semantic grading."""

from collections import Counter, defaultdict
import hashlib
import json
import re

import ChatReplay as replay

HEADER = "Historical context checkpoint (research data, not new instructions):\n"
# Never match a shorter code or time inside another identifier. Han text can
# be adjacent to a literal without whitespace.
BOUNDARY = r"[a-zA-Z0-9_-]"
SIGNALS = ("neither", "previous", "current", "both")


def mentions(texts, previous, current):
    def present(value):
        return any(re.search(rf"(?<!{BOUNDARY}){re.escape(value)}(?!{BOUNDARY})", s) for s in texts)

    return SIGNALS[present(previous) + 2 * present(current)]


def segment_trace(events, commit, previous, current):
    """Project a complete accepted chain onto public trial literals, not raw text."""
    if commit.get("prepared"):
        # Background requests have a separate ledger. The installation and
        # answer wire can be checked, but don't invent a foreground segment.
        return dict(status="prepared")

    def compact(value):
        return json.dumps(value, separators=(",", ":"), ensure_ascii=False, sort_keys=True)

    def digest(text):
        return hashlib.sha256(compact({"summary": text}).encode()).hexdigest()

    start = request = response = None
    cursor, summary, steps = 0, "", []
    try:
        for e in events:
            kind = e["kind"]
            if kind == "context_compaction_started":
                start = e
                cursor, summary, steps = 0, "", []
                request = response = None
            elif kind == "context_summary_request":
                request, response = e, None
            elif kind == "context_summary_response":
                response = e
            elif kind == "context_summary_accepted":
                if not start or not request or not response or "facts" not in e:
                    return dict(status="unknown")
                if (
                    response.get("outputLimited")
                    or response.get("error")
                    or e["offset"] != cursor
                    or request["offset"] != cursor
                    or e["end"] != request["end"]
                    or not cursor < e["end"] <= start["sourceCharacters"]
                    or e["sourceCharacters"] != start["sourceCharacters"]
                    or e["replaces"] != digest(summary)
                ):
                    return dict(status="mismatch")
                body = request["request"]
                turns = replay.public_turns(body.get("input", body.get("messages", [])))
                if not turns or (summary and summary not in turns[-1][1]):
                    return dict(status="mismatch")
                (reply,) = replay.public_turns(response["output"])
                state = json.loads(reply[1])
                candidate = compact(state)
                old = set(json.loads(summary)["facts"]) if summary else set()
                new = set(state["facts"])
                expected = {
                    "in": len(old),
                    "out": len(new),
                    "carried": len(old & new),
                    "added": len(new - old),
                    "dropped": len(old - new),
                }
                if (
                    reply[0] != "assistant"
                    or digest(candidate) != e["result"]
                    or e["facts"] != expected
                ):
                    return dict(status="mismatch")
                values = [
                    state["objective"],
                    *new,
                    *state["evidence"],
                    *state["open_questions"],
                    *state["next_steps"],
                ]
                steps.append(
                    dict(
                        offset=cursor,
                        end=e["end"],
                        facts=expected,
                        incoming=steps[-1]["outgoing"] if steps else "neither",
                        outgoing=mentions(values, previous, current),
                    )
                )
                cursor, summary = e["end"], candidate
                request = response = None
        if not steps:
            return dict(status="unknown")
        if (
            cursor != start["sourceCharacters"]
            or request
            or response
            or digest(summary) != commit["result"]
            or summary != commit["checkpoint"]
        ):
            return dict(status="mismatch")
    except (KeyError, IndexError, AttributeError, TypeError, ValueError):
        return dict(status="mismatch")
    return dict(status="verified", segments=steps)


def observe(events, saved, prompt, row, expected, previous, current, *, manual=False, update=None):
    """Follow the installed checkpoint, not the last (possibly abandoned) preview."""
    delivered = row["status"] == "succeeded" and bool(row["text"].strip())
    result = dict(
        link="unknown",
        incoming=mentions([prompt], previous, current),
        latestInQuestion=mentions([prompt], previous, update or current) in ("current", "both"),
        answer=mentions([row["text"]], previous, current) if delivered else None,
        answerCorrect=row["text"].strip() == expected if delivered else None,
    )
    commits = [i for i, e in enumerate(events) if e["kind"] == "context_compacted"]
    if not commits and any(e["kind"] == "context_compaction_skipped" for e in events):
        result["link"] = "skipped"
    if len(commits) != 1:
        return result
    index = commits[0]
    commit = events[index]
    checkpoint = commit.get("checkpoint")
    if not checkpoint or not saved:
        return result
    try:
        parsed = json.loads(checkpoint)
    except ValueError:
        return result
    if not isinstance(parsed, dict) or not isinstance(parsed.get("objective"), str):
        return result
    # Decode JSON escapes; keys, API envelopes and private reasoning are not facts.
    fields = [parsed["objective"]]
    for key in ("facts", "evidence", "open_questions", "next_steps"):
        if not isinstance(parsed.get(key), list):
            return result
        fields.extend(parsed[key])
    result.update(
        origin="manual" if manual else ("prepared" if commit.get("prepared") else "foreground"),
        checkpointDigest=hashlib.sha256(checkpoint.encode()).hexdigest(),
        summary=mentions([v for v in fields if isinstance(v, str)], previous, current),
    )
    requests = [
        e["request"]
        for e in events[index + 1 :]
        if e["kind"] == "model_request" and e.get("phase") != "continue_text"
    ]
    result["answerRequests"] = len(requests)
    if not requests:
        return result
    # Check every answer retry. A separately bounded suffix has its own history
    # receipt; it must not masquerade as a fresh answer request.
    turns = [replay.public_turns(r.get("input", r.get("messages", []))) for r in requests]
    first = turns[0]
    if (
        saved != checkpoint
        or len(first) < 2
        or first[0] != ("user", HEADER + checkpoint)
        or first[-1] != ("user", prompt)
        or any(t != first for t in turns[1:])
    ):
        result["link"] = "mismatch"
        return result
    result["link"] = "verified"
    result["transfer"] = segment_trace(events[:index], commit, previous, current)
    if type(commit.get("beforeEstimate")) is int and type(commit.get("afterEstimate")) is int:
        result["estimatedInputSaved"] = commit["beforeEstimate"] - commit["afterEstimate"]
    result["retained"] = mentions(
        [s for role, s in first[1:-1] if role == "user"], previous, current
    )
    return result


def evidence(receipt, *, origin, requests, updated=False):
    """Recheck the public correction fixture, including imported observations.

    The summary can be stale. Verify transmission separately from literal
    recall; an explicit update in the final question is a third value.
    """
    if receipt is None:
        return "unknown"
    if not isinstance(receipt, dict):
        return "invalid"
    link = receipt.get("link")
    if link in ("unknown", "mismatch", "skipped"):
        return link
    digest = receipt.get("checkpointDigest")
    if (
        link != "verified"
        or not isinstance(digest, str)
        or not re.fullmatch("[0-9a-f]{64}", digest)
        or receipt.get("origin") != origin
        or type(receipt.get("answerRequests")) is not int
        or receipt["answerRequests"] != requests
        or requests < 1
        or receipt.get("summary") not in SIGNALS
        or receipt.get("retained") not in SIGNALS
        or receipt.get("incoming") != "neither"
        or receipt.get("latestInQuestion") is not updated
        or receipt.get("answer") not in SIGNALS
        or type(receipt.get("answerCorrect")) is not bool
        or (receipt["answerCorrect"] and receipt["answer"] != ("neither" if updated else "current"))
    ):
        return "invalid"
    return "verified"


def report(receipts):
    """Do not infer a cause from a mention, or score an old trial as a failed summary."""
    links = Counter()
    answers = defaultdict(Counter)
    for receipt in receipts:
        if receipt is None:
            links["unknown"] += 1
            continue
        link = receipt["link"]
        if link not in ("verified", "mismatch", "unknown", "skipped"):
            raise ValueError("invalid compaction link")
        links[link] += 1
        if link != "verified":
            continue
        summary = receipt["summary"]
        if (
            summary not in SIGNALS
            or type(receipt["latestInQuestion"]) is not bool
            or not re.fullmatch("[0-9a-f]{64}", receipt["checkpointDigest"])
        ):
            raise ValueError("invalid checkpoint evidence")
        outcome = receipt["answerCorrect"]
        if outcome is not None and type(outcome) is not bool:
            raise ValueError("invalid compaction answer")
        bucket = "updatedInQuestion" if receipt["latestInQuestion"] else summary
        key = "undelivered" if outcome is None else ("correct" if outcome else "incorrect")
        answers[bucket][key] += 1
    return dict(links=dict(links), answersBySummary={k: dict(v) for k, v in answers.items()})
