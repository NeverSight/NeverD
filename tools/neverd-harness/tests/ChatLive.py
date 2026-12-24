#!/usr/bin/env python3
"""Opt-in text quality checks. CTest runs only --self-test, without any user profile."""

import argparse
from collections import defaultdict
from contextlib import contextmanager
import hashlib
import json
import math
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatCalibration as calibration  # noqa: E402
import ChatCompaction as quality  # noqa: E402
import ChatReplay as replay  # noqa: E402
import ChatScore as score  # noqa: E402
from ChatScore import verified_stops  # noqa: E402

MARK = "ORCHID-1567"
QUESTION = "What is the current park name? Reply only with the exact name."
CHECK = "Repeat the corrected park name exactly. Only the name."
SHORT = f"Return only this exact park name: {MARK}"
REMEMBER = f"The park name is {MARK}. Remember it. Reply only OK."
LIMITS = {"limit": (128, 100), "limit-512": (512, 300)}
JOINT = "corrected-limit"
CASES = ("marker", *LIMITS, "reopen", "compaction", JOINT)
STORY = "The rain stopped at noon. The blue boat drifted slowly along the river toward the grove. "
OLD_NAME = "MAPLE-4378"
OLD = f"Use {OLD_NAME} as the park name."
UPDATE = "Correction: the current park name is " + MARK + "."
BASE_TURNS = [
    (OLD, "Noted."),
    (UPDATE, "Updated."),
    ("Read these background notes: " + STORY * 340, "Read."),
]
JOINT_TURNS = [
    (OLD, "Noted."),
    ("Read these background notes: " + STORY * 200, "Read."),
    (UPDATE, "Updated."),
]
# These are allow-listed test targets, not claims that a provider is available.
ROUTES = {
    ("morph", "responses"): ("https://api.morphllm.com", (replay.MORPH_FLASH,)),
    **{
        ("deepseek", protocol): (
            "https://api.deepseek.com" + ("/anthropic" if protocol == "messages" else ""),
            replay.DEEPSEEK_MODELS,
        )
        for protocol in ("responses", "chat-completions", "messages")
    },
}

# Version the measured contract independently of the configured alias or
# the server-reported model. Older samples remain descriptive only.
SUITE = "text-quality-v3"
CONTRACT = "deepseek-text-3"
WINDOW = 12288
TIMEOUT = 45
MAX_FOLLOWUPS = 3  # Release expectation, including reasoning-only retries.


def check(condition):
    if not condition:
        raise ValueError("Unexpected profile or workspace state")


def budget(name):
    return LIMITS.get("limit" if name == JOINT else name, (1024, 0))


def within_budget(attempts, cap):
    return bool(attempts) and all(
        p.get("receipt") is True
        and all(type(p.get(k)) is int and p[k] >= 0 for k in ("input", "output"))
        and type(p.get("cap")) is int
        and 0 < p["cap"] <= cap
        and p["output"] <= p["cap"]
        and (p["kind"] == "summary" or p["cap"] == cap)
        for p in attempts
    )


def route(model, service):
    protocol = model["protocol"]
    check((service, protocol) in ROUTES)
    host, aliases = ROUTES[service, protocol]
    suffix = "chat/completions" if protocol == "chat-completions" else protocol
    endpoint = host + "/v1/" + suffix
    check(model["model"] in aliases and model["url"].rstrip("/") in (host, host + "/v1", endpoint))
    return endpoint


def effort_bands(service, levels):
    # Native aliases do not establish two different reasoning levels. A
    # gateway is a different contract, including when it uses the same ID.
    return sorted(
        {
            "high" if service == "deepseek" and level in ("medium", "xhigh") else level
            for level in levels
            if level in ("low", "medium", "high", "xhigh", "max")
        }
    )


def evidence_scope(gate):
    """Identity of one observed contract, not a model or provider default."""
    if not gate or not gate["passed"]:
        return None
    return dict(
        contract=CONTRACT,
        build=gate["build"],
        service=gate["service"],
        protocol=gate["protocol"],
        endpoint=gate["route"],
        alias=gate["model"],
        revision=gate["reportedModelHashes"][0],
        tools=False,  # measured_post requires a numeric zero on every POST
        effort=gate["effort"],
        context=WINDOW,
        timeoutSeconds=TIMEOUT,
        maxFollowups=MAX_FOLLOWUPS,
        outputCaps={case: budget(case)[0] for case in CASES},
    )


def matches_scope(samples, target, build):
    """Require a fresh, exact deployment description before reusing evidence."""
    if len(samples) != len(CASES) or not isinstance(target, dict) or target.get("build") != build:
        return False
    # Compare typed JSON, not Python's equality between False and zero.
    wanted = json.dumps(target, sort_keys=True)
    return any(
        item["evidenceScope"] is not None
        and json.dumps(item["evidenceScope"], sort_keys=True) == wanted
        for item in capabilities(samples)
    )


def capabilities(samples=()):
    # Each supplied file is a campaign. Never pool missing cases from
    # different runs, models, routes or builds to qualify a capability.
    if any(s.get("record") == score.INTERRUPTION for s in samples):
        samples = ()
    for (service, protocol), (host, aliases) in ROUTES.items():
        for alias in aliases:
            model = dict(model=alias, url=host, protocol=protocol)
            observed = [
                s
                for s in samples
                if s.get("route") == route(model, service)
                and s.get("model") == alias
                and s.get("protocol") == protocol
            ]
            gate = release_gate(observed, model, service) if observed else None
            # Only the reported revision can group aliases. Do not count
            # configured IDs as independent models or share their gates.
            revision = gate["reportedModelHashes"][0] if gate and gate["passed"] else None
            yield dict(
                evidenceScope=evidence_scope(gate),
                revisionGroup=f"{service}:{revision}" if revision else None,
                service=service,
                contract=CONTRACT,
                evidence="verified" if gate and gate["passed"] else "unknown",
                scope="text-only",
                workspaceEvidence="unknown",
                requestedEffortBands=effort_bands(
                    service, [p.get("requestedEffort") for s in observed for p in s["posts"]]
                ),
                effortEvidence="unknown",  # observed requests are not a quality comparison
                campaign=gate,
                model=alias,
                protocol=protocol,
                endpoint=route(model, service),
                continuation="reasoning.effort=none"
                if protocol == "responses"
                else "thinking.type=disabled",
                context=WINDOW,
                timeoutSeconds=TIMEOUT,
                maxFollowups=MAX_FOLLOWUPS,
                outputCaps={case: budget(case)[0] for case in CASES},
            )


def interrupted_dispatch(book):
    """Count only durable network receipts, never a prepared model_request."""
    posted = complete = 0
    for path in book.rglob("usage-receipts.jsonl"):
        pending = set()
        with path.open("rb") as ledger:
            for line in ledger:
                try:
                    item = json.loads(line)
                except ValueError:
                    break  # A torn tail does not invalidate earlier POSTs.
                if not isinstance(item, dict):
                    break
                number = item.get("post")
                settled = item.get("settled")
                if type(number) is int and number > 0:
                    pending.add(number)
                    posted += 1
                elif type(settled) is int and settled in pending:
                    pending.remove(settled)
                    complete += item.get("complete") is True
    if not posted:
        return dict(dispatch="unknown")
    return dict(dispatch="posted", observedPosts=posted, completeReceipts=complete)


def durable_line(stream, item):
    stream.write(json.dumps(item, allow_nan=False) + "\n")
    stream.flush()
    os.fsync(stream.fileno())


@contextmanager
def attempt(output, name, seconds):
    """Journal a single live trial. A crash leaves an unmatched start, never a retry."""
    if output is None:
        yield None
        return

    # The samples file is exclusive. A pre-existing companion is not this
    # campaign's journal. Offsets link receipts to rows without their contents.
    offset = output.tell()
    ledger = Path(output.name + ".attempts.jsonl")
    identity = dict(case=name, offset=offset)
    with ledger.open("x" if not offset else "a", encoding="utf-8") as journal:
        durable_line(journal, dict(identity, state="started"))
        rows = []
        try:
            signal.alarm(seconds)
            try:
                yield rows.append
                (sample,) = rows
            finally:
                signal.alarm(0)
        except (Exception, KeyboardInterrupt) as exc:
            # Do not log exception text, account details or raw dialogue.
            # This marker is not a scoreable sample or a zero-cost POST.
            evidence = getattr(exc, "dispatch_evidence", dict(dispatch="unknown"))
            if evidence["dispatch"] == "posted":
                durable_line(journal, dict(identity, state="dispatched", **evidence))
            marker = dict(
                identity, **evidence, record=score.INTERRUPTION, passed=False,
                state="not_sent" if evidence["dispatch"] == "not_sent" else "interrupted_unknown",
                status="timeout" if isinstance(exc, TimeoutError) else "interrupted",
                cost=None,
            )
            durable_line(journal, marker)
            durable_line(output, marker)
            raise
        durable_line(output, sample)
        durable_line(journal, dict(identity, state="settled"))


class TextChat(replay.Workspace):
    def open(self):
        env = {
            k: os.environ[k]
            for k in ("HOME", "USER", "TMPDIR", "LANG", "LOGNAME", "PATH", "SystemRoot")
            if k in os.environ
        }
        policy = self.effort_budget or {}
        if policy.get("verifyCalculation"):
            check(not self.workspace)
            env["NEVERD_HARNESS_CHAT_COMPUTE_ONLY"] = json.dumps(policy)
        elif not self.workspace:
            env["NEVERD_HARNESS_CHAT_TEXT_ONLY"] = "1"
        # Legacy text/recovery campaigns have fixed POST budgets. Only
        # the separate effort comparison opts in to billable routing.
        if not self.effort_judge:
            env["NEVERD_HARNESS_LOCAL_EFFORT_ONLY"] = "1"
        if policy and not policy.get("verifyCalculation"):
            name = (
                "NEVERD_HARNESS_HIGH_BUDGET"
                if "reviewTokens" in policy or "nativeEffort" in policy
                else "NEVERD_HARNESS_EFFORT_BUDGET"
            )
            env[name] = json.dumps(policy)
        super().open(env=env, cwd=self.root, stderr=subprocess.DEVNULL)
        try:
            while self.state.get("credentialBusy"):
                self.read()
        except TimeoutError:
            # A pending system dialog also blocks normal stdio shutdown.
            # Reap only this temporary client; preserve the original cause.
            self.close(crash=True)
            raise TimeoutError("Waiting for the system credential store before sending") from None
        if not self.server:
            settings = self.state["modelSettings"]
            check(settings["hasKey"] and not self.state.get("credentialStatus"))
            check(route(settings, self.service) == self.endpoint)
            check(settings["model"] == self.model)


def seed(c, turns=BASE_TURNS):
    # A public synthetic v1 transcript, never read from an existing project.
    directory = c.book / ".nd-harness"
    session = c.state["activeProject"]["sessionId"]
    if session:
        directory = directory / "sessions" / session
    path = directory / "router/context.json"
    check(not path.exists() and c.book in path.resolve().parents)
    path.parent.mkdir(exist_ok=True, parents=True)
    groups = [
        dict(
            prompt=q,
            answer=a,
            plainChat=True,
            items=[dict(role="user", content=q), dict(role="assistant", content=a)],
        )
        for q, a in turns
    ]
    path.write_text(
        json.dumps(dict(version=1, profile="synthetic", groups=groups)), encoding="utf-8"
    )
    return path


@contextmanager
def project(
    cli,
    model,
    service,
    cap,
    server,
    *,
    join=False,
    adaptive=False,
    workspace=False,
    effort_judge=None,
    effort_budget=None,
    window=WINDOW,
    timeout=TIMEOUT,
):
    with tempfile.TemporaryDirectory(prefix="nd-text-quality-") as root:
        c = TextChat(cli, server, Path(root).resolve())
        c.workspace = workspace
        c.effort_judge = effort_judge
        c.effort_budget = effort_budget
        c.join_test = join
        c.adaptive_test = adaptive
        c.service = service
        c.protocol = model["protocol"]
        c.model = model["model"]
        c.endpoint = route(model, service)
        settings = dict(
            protocol=model["protocol"],
            model=c.model,
            contextTokens=window,
            outputTokens=cap,
            timeoutSeconds=timeout,
            useModelDefaults=False,
            followModelContext=False,
        )
        # Explicit local-only controls need the very same capability catalog
        # as hybrid Auto. None retains the legacy campaign's fixed profile.
        if effort_judge is not None:
            settings["reasoningEffort"] = model.get("reasoningEffort", "")
            settings["capabilities"] = model.get("capabilities", {})
        ready = False
        try:
            # The title can enter workbench instructions. Exercise the
            # identical synthetic workspace in both transports.
            title = "Park notes"
            if server:
                settings["url"] = (
                    f"http://127.0.0.1:{server.server_port}/" + c.endpoint.split("/v1/")[-1]
                )
                c.create(settings, title=title)
                if workspace:
                    check(c.invoke("updateToolAccess", "read-only"))
            else:
                # The app, not this test, resolves the saved credential. Never
                # copy the source config, projects, sharing or provider list.
                settings.update(
                    url=model["url"],
                    credentialId=model["credentialId"],
                    reasoningEffort=model.get("reasoningEffort", ""),
                )
                for field in ("anthropicVersion", "completionTokenField"):
                    if field in model:
                        settings[field] = model[field]
                check(
                    settings["credentialId"]
                    and settings["reasoningEffort"]
                    in ("", "auto", "off", "low", "medium", "high", "xhigh", "max")
                )
                home = c.root / "home"
                home.mkdir(mode=0o700)
                config = dict(
                    version=1,
                    model=settings,
                    projects=[],
                    useMemory=False,
                    generateMemory=False,
                    sharing=False,
                )
                if workspace:
                    config["toolAccess"] = "read-only"
                (home / "config.json").write_text(json.dumps(config), encoding="utf-8")
                c.open()
                check(c.invoke("createProject", title, str(c.book)))
            current = c.state["modelSettings"]
            check(
                all(
                    current[k] == settings[k]
                    for k in (
                        "protocol",
                        "model",
                        "contextTokens",
                        "outputTokens",
                        "timeoutSeconds",
                    )
                )
            )
            ready = True
            yield c
        except (Exception, KeyboardInterrupt) as exc:
            if not server:
                # Snapshot the temporary project's own receipts before close.
                # An empty log after handing out the project proves nothing.
                if not ready:
                    exc.dispatch_evidence = dict(dispatch="not_sent")
                else:
                    try:
                        exc.dispatch_evidence = interrupted_dispatch(c.book)
                    except OSError:
                        pass  # Preserve the original failure and unknown status.
            raise
        finally:
            c.close()


def ask(c, prompt, side=False):
    start = time.monotonic()
    rows, state = (c.side_rows, c.side) if side else (c.rows, c.state)
    size = len(rows)
    c.submit(prompt, side)
    while len(rows) < size + 2 or rows[-1]["status"] == "running" or state["running"]:
        c.read()
    row = rows[-1]
    elapsed = round((time.monotonic() - start) * 1000)
    first = row.get("turnUsage", {}).get("phases", {}).get("firstTextMs")
    events = [e for e in c.events() if e.get("runId") == row.get("runId")]
    return row, elapsed, first, events


def chat_cache(usage, inp):
    # Match ContextUsage's exact, nonnegative JSON counters. A boolean is
    # not a counter even though Python compares True equal to 1.
    def count(value):
        if type(value) is float and value.is_integer():
            value = int(value)
        if type(value) is int and 0 <= value <= 2**53 - 1:
            return value
        return None

    details = usage.get("prompt_tokens_details", {})
    if not isinstance(details, dict):
        return None
    alias = count(usage.get("prompt_cache_hit_tokens"))
    hits = count(details.get("cached_tokens", alias))
    if "prompt_cache_hit_tokens" in usage and alias != hits:
        return None
    if hits is None or hits > inp:
        return None
    if (
        "prompt_cache_miss_tokens" in usage
        and count(usage["prompt_cache_miss_tokens"]) != inp - hits
    ):
        return None
    return hits


def posts(events, model, prices, protocol=None, *, workspace=False):
    # Export hashes and numeric counters only, never audit payloads, text,
    # private reasoning, credential references or provider error strings.
    result = []
    for event in events:
        kind = event["kind"]
        if kind in ("model_request", "context_summary_request"):
            body = event["request"]
            tools = body.get("tools", [])
            check(isinstance(tools, list) and (workspace or not tools) and body["model"] == model)
            fingerprint = hashlib.sha256(
                json.dumps(body, sort_keys=True, separators=(",", ":")).encode()
            ).hexdigest()
            tag = (
                "summary"
                if kind == "context_summary_request"
                else "continuation"
                if event.get("phase") == "continue_text"
                else "answer"
            )
            cap = body.get(
                "max_output_tokens", body.get("max_tokens", body.get("max_completion_tokens"))
            )
            effort = body.get("reasoning", body.get("output_config", {})).get(
                "effort", body.get("reasoning_effort")
            )
            thinking = body.get("thinking", {}).get("type")
            direct = (
                effort == "none"
                if protocol == "responses" or "reasoning" in body
                else thinking == "disabled"
            )
            result.append(
                dict(
                    fingerprint=fingerprint,
                    kind=tag,
                    toolCount=len(tools),
                    cap=cap,
                    requestedEffort=effort,
                    requestedThinking=thinking,
                    estimatedInput=event.get("estimatedInput"),
                    thinkingOff=direct,
                    reasoningEvidence="unknown",
                    reportedModelHash=None,
                    cost=None,
                    receipt=False,
                )
            )
            if event.get("coldContext") and not tools:
                result[-1].update(
                    coldContext=event["coldContext"], textShape=calibration.text_shape(body),
                    structure=calibration.structure(body),
                )
        if kind == "source_boundary_retry":
            # Bind the runtime decision to the rejected POST. A completed
            # response alone is never proof that a retry was warranted.
            check(result and result[-1]["kind"] == "continuation" and "limited" in result[-1])
            if not result[-1]["limited"]:
                check("boundaryRetry" not in result[-1])
                result[-1]["boundaryRetry"] = event["attempt"]
            continue
        if kind not in ("model_response", "context_summary_response"):
            continue
        check(result and "limited" not in result[-1])
        post = result[-1]
        check((post["kind"] == "summary") == (kind == "context_summary_response"))
        post["providerStop"] = event.get("providerStop")
        if event.get("contextExceeded"):
            post["contextExceeded"] = True
        post["reportedModelChanged"] = event.get("reportedModelChanged", False)
        reported = event.get("reportedModelHash")
        if reported:
            check(re.fullmatch("[0-9a-f]{64}", reported))
            post["reportedModelHash"] = reported
        usage = event.get("usage", {})
        inp = usage.get("input_tokens", usage.get("prompt_tokens"))
        out = usage.get("output_tokens", usage.get("completion_tokens"))
        post["limited"] = bool(event.get("outputLimited"))
        if event.get("error") and not post["limited"]:
            post["failed"] = True
        if event.get("usageIncomplete") or not all(type(n) is int and n >= 0 for n in (inp, out)):
            continue
        if protocol == "messages":
            read = usage.get("cache_read_input_tokens", 0)
            created = usage.get("cache_creation_input_tokens", 0)
            if not all(type(n) is int and n >= 0 for n in (read, created)):
                continue
            inp += read + created
            if "cache_creation_input_tokens" in usage:
                post["cacheWrite"] = created
        post.update(receipt=True, input=inp, output=out)
        details = usage.get("output_tokens_details", usage.get("completion_tokens_details"))
        reasoning = details.get("reasoning_tokens") if isinstance(details, dict) else None
        if type(reasoning) is int and 0 <= reasoning <= out:
            post["reasoning"] = reasoning
            post["reasoningEvidence"] = "positive" if reasoning else "zero"
        if protocol == "messages":
            cache = usage.get("cache_read_input_tokens")
        elif protocol == "chat-completions" or (protocol is None and "prompt_tokens" in usage):
            cache = chat_cache(usage, inp)
        else:
            details = usage.get("input_tokens_details")
            cache = details.get("cached_tokens") if isinstance(details, dict) else None
        if type(cache) is int and 0 <= cache <= inp:
            post["cached"] = cache
            # The three-rate tariff cannot value a separate cache write.
            if prices and (protocol != "messages" or post.get("cacheWrite") == 0):
                hit_rate, miss_rate, output_rate = prices
                post["cost"] = (
                    hit_rate * cache + miss_rate * (inp - cache) + output_rate * out
                ) / 1_000_000
    return result


def sequence(last):
    return " ".join(map(str, range(1, last + 1))) + " END"


def judge_posts(events, prices=None):
    """One optional routing call per turn, separate from the answer budget."""
    requests = [e for e in events if e["kind"] == "effort_judge_request"]
    replies = [e for e in events if e["kind"] == "effort_judge_response"]
    check(len(replies) <= len(requests) <= 1)
    if not requests:
        return []
    request = requests[0]
    reply = replies[0] if replies else {}
    usage = reply.get("usage", {})
    check(0 < request["cap"] <= 128)
    post = dict(
        kind="judge",
        toolCount=0,
        cost=None,
        cap=request["cap"],
        reportedModelHash=reply.get("reportedModelHash"),
        # This identifies a billed phase, not an identical provider body.
        fingerprint=hashlib.sha256(("judge:" + request["runId"]).encode()).hexdigest(),
        fingerprintSource="phase",
        receipt=False,
    )
    if usage and not usage["incomplete"] and not usage["estimated"]:
        check(usage["output"] <= request["cap"] and usage["requests"] == 1)
        post.update(receipt=True, input=usage["input"], output=usage["output"])
        hit = usage.get("cached")
        if type(hit) is int and 0 <= hit <= usage["input"]:
            post["cached"] = hit
            if prices:
                post["cost"] = (
                    hit * prices[0] + (usage["input"] - hit) * prices[1]
                    + usage["output"] * prices[2]
                ) / 1_000_000
    return [post]


def preflight_trace(events):
    """Retain the last known phase even when no summary receipt is emitted."""
    return [
        {key: event[key] for key in ("stage", "deadline", "budgetMs", "requestMs", "queueMs")}
        for event in events
        if event["kind"] == "context_preflight_timeout"
    ]


def summary_wait(events):
    """Whole foreground compaction spans, including corrections and backoff."""
    start, total = None, 0
    for event in events:
        if event["kind"] == "context_compaction_started" and start is None:
            start = replay.compaction_start_ms(event)
        if start is not None and event["kind"] in (
            "context_compacted",
            "context_compaction_skipped",
        ):
            total += event["elapsedMs"] - start
            start = None
    # A failed/cancelled request may not have a terminal compaction event.
    return total if start is None else None


def answer_digest(text):
    return hashlib.sha256(" ".join(text.split()).encode()).hexdigest()


def public_response_digest(events):
    # A restart stage expects one answer. Compare the decoded provider
    # output before delivery with the transcript, never with reasoning or
    # an ID-dependent hash of the entire envelope.
    outputs = [e.get("output", []) for e in events if e["kind"] == "model_response"]
    if len(outputs) != 1:
        return None
    parts = [text for role, text in replay.public_turns(outputs[0]) if role == "assistant"]
    return answer_digest("".join(parts)) if parts else None


def task(name):
    check(name in CASES)
    joint = name == JOINT
    cap, last = budget(name)
    history = JOINT_TURNS if joint else BASE_TURNS if name == "compaction" else []
    prompt = SHORT if name == "marker" else QUESTION
    wanted = MARK
    if last:
        tail = "the corrected park name" if joint else "END"
        prompt = f"Print the integers 1 through {last} in order, separated by spaces, then {tail}. Nothing else."
        wanted = sequence(last).replace("END", MARK) if joint else sequence(last)
    fault = "cutoff" if last else name
    digest = score.task_digest(
        prompt,
        history or ([REMEMBER] if name == "reopen" else []),
        wanted,
        dict(case=name, fault=fault, cap=cap, verification=CHECK if name == "compaction" else None),
    )
    return prompt, history, wanted, digest


def bill(c, tariff):
    # Do not export account/credential identifiers or the user's schedule.
    report = c.invoke("usageReport", False, tariff)
    check("session" in report)
    return dict(
        **report["session"],
        revisions=sorted({p["priceRevision"] for p in report["posts"] if "priceRevision" in p}),
    )


def trial(cli, version, model, service, name, server=None, prices=None, *, tariff=None):
    joint = name == JOINT
    cap, last = budget(name)
    prompt, history, wanted, digest = task(name)
    protocol = model["protocol"]
    with project(cli, model, service, cap, server) as c:
        turns, attempts = {}, []

        def run(stage, question):
            row, elapsed, first, events = ask(c, question)
            turns[stage] = dict(
                elapsedMs=elapsed,
                firstTextMs=first,
                summaryWaitMs=summary_wait(events),
                preflightTimeouts=preflight_trace(events),
                status=row["status"],
                answerDigest=answer_digest(row["text"]) if row["status"] == "succeeded" else None,
                capacityStarts=sum(
                    e["kind"] == "context_compaction_started" and e.get("trigger") == "capacity"
                    for e in events
                ),
                compacted=sum(e["kind"] == "context_compacted" for e in events),
            )
            if name == "reopen":
                turns[stage]["providerAnswerDigest"] = public_response_digest(events)
            attempts.extend(dict(p, stage=stage) for p in posts(events, c.model, prices, protocol))
            return row, events

        if history:
            path = seed(c, history)
        start = time.monotonic()
        valid = True
        if joint:
            c.reopen()
        if name == "reopen":
            row, _ = run("setup", REMEMBER)
            valid = row["status"] == "succeeded" and row["text"].strip() == "OK"
            if valid:
                # Full-body fingerprints can change across runs. Compare the
                # actual public turns locally; only export the two verdicts.
                before = [("user", REMEMBER), ("assistant", row["text"])]
                c.reopen()
                restored = [(m["role"], m["text"]) for m in c.rows]
                turns["setup"]["snapshotMatches"] = restored == before
        if valid:
            row, events = run("primary", prompt)
            if name == "reopen":
                wires = [e["request"] for e in events if e["kind"] == "model_request"]
                matched = len(wires) == 1 and replay.public_turns(
                    wires[0].get("input", wires[0].get("messages"))
                ) == [*before, ("user", prompt)]
                turns["primary"]["historyMatches"] = matched
                valid = turns["setup"]["snapshotMatches"] and matched and all(
                    t["providerAnswerDigest"] == t["answerDigest"] for t in turns.values()
                )

        summary_kept = correction = consistent = None
        if name == "compaction":
            context = json.loads(path.read_bytes())
            checkpoint = context.get("checkpoint", "")
            turns["primary"]["compactionQuality"] = quality.observe(
                events, checkpoint, prompt, row, MARK, OLD_NAME, MARK
            )
            summary_kept = turns["primary"]["compactionQuality"].get("summary") in (
                "current",
                "both",
            )
            # Automatic retention can now save a complete pair instead of
            # just its request. Keep the same request-only ablation: take
            # only saved history, never the primary turn or a model answer.
            retained = []
            for g in context["groups"]:
                if g.get("requestOnly"):
                    retained.append(g)
                elif (g["prompt"], g["answer"]) in history:
                    retained.append(dict(g, requestOnly=True, answer="", items=g["items"][:1]))
            valid = (
                row["status"] == "succeeded"
                and row["text"].strip() == MARK
                and c.usage.get("compactions") == 1
                and any(MARK in g["prompt"] for g in retained)
                and any(
                    e["kind"] == "context_compaction_started" and e.get("trigger") == "capacity"
                    for e in events
                )
            )
            if valid:
                # Remove the answer and neutralize the summary in this disposable
                # fixture only, leaving the requests retained by the application.
                c.close()
                context["groups"] = retained
                # Rebuild the canonical historical wrappers on open.
                context["profile"] = "synthetic"
                context["checkpoint"] = replay.SUMMARY.replace("Keep BLUE-KITE", "Park notes")
                context["usage"]["measured"] = False
                context["usage"].pop("checkpointPreview", None)
                context.pop("chatInputHash", None)
                path.write_text(json.dumps(context), encoding="utf-8")
                c.open()
                row, _ = run("verification", CHECK)

        answer = row["text"].strip()
        exact = " ".join(answer.split()) == wanted
        if name == "compaction":
            correction = valid and exact and row["status"] == "succeeded"
        if joint:
            # Check the actual requests, not just the scripted answer. The new
            # name is absent from the question and must survive every retry.
            wires = [json.dumps(e["request"]) for e in events if e["kind"] == "model_request"]
            correction = bool(
                wires
                and STORY in wires[0]
                and 0 <= wires[0].find(OLD) < wires[0].find(UPDATE)
                and all(UPDATE in w for w in wires)
                and answer.endswith(MARK)
            )
            valid = correction
        if last:
            # The normalized digest alone cannot distinguish a dropped
            # separator from a short model reply. Retain counts only.
            delivered = row["text"]
            mismatch = next(
                (i for i, (a, b) in enumerate(zip(delivered, wanted)) if a != b),
                min(len(delivered), len(wanted)),
            )
            turns["primary"]["cutoffDelivery"] = dict(
                publicLengths=[
                    sum(
                        len(text)
                        for role, text in replay.public_turns(e.get("output", []))
                        if role == "assistant"
                    )
                    for e in events
                    if e["kind"] == "model_response"
                ],
                length=len(delivered),
                firstDifference=None if delivered == wanted else mismatch,
            )
            exact = delivered == wanted
        if last and row["status"] == "succeeded":
            # Check the delivered reply after a restart, not only the live widget.
            c.reopen()
            saved = c.rows[-1]["text"].strip() if c.rows else ""
            if saved and c.rows[-1]["text"] == row["text"] and c.export().count(saved) == 1:
                turns["primary"]["persistedDigest"] = answer_digest(saved)
            else:
                valid = False

        primary = turns.get("primary", {})
        elapsed = max(
            sum(t["elapsedMs"] for t in turns.values()), round((time.monotonic() - start) * 1000)
        )
        totals = c.usage.get("sessionTotals", {})
        error = re.search(r"HTTP (\d{3})", row["text"]) if row["status"] != "succeeded" else None
        good = (
            valid
            and row["status"] == "succeeded"
            and not c.state["queuePaused"]
            and primary.get("firstTextMs") is not None
            and all(t["firstTextMs"] is not None for t in turns.values())
            and within_budget(attempts, cap)
            and len(attempts) == totals.get("requests")
            and totals.get("unknown") == 0
            and sum(p["input"] for p in attempts) == totals.get("input")
            and sum(p["output"] for p in attempts) == totals.get("output")
        )
        if last:
            replies = [p for p in attempts if p["kind"] != "summary"]
            consistent = bool(
                exact
                and replies
                and replies[0].get("limited")
                and any(p["kind"] == "continuation" for p in replies[1:])
                and verified_stops(replies)
            )
            good = good and consistent
        settings = c.state["modelSettings"]
        return dict(
            source="mock" if server else "live",
            suite=SUITE,
            contract=CONTRACT,
            **(dict(billing=bill(c, tariff)) if tariff is not None else {}),
            sessionReceipt={k: totals.get(k) for k in ("requests", "input", "output", "unknown")},
            track="matched",
            model=c.model,
            protocol=protocol,
            currency="USD" if prices else "unknown",
            cache="uncontrolled",
            language="en",
            length="long" if history else "short",
            product="NeverD",
            version=version,
            route=("loopback:" if server else "") + c.endpoint,
            context=settings["contextTokens"],
            output=settings["outputTokens"],
            timeoutSeconds=settings["timeoutSeconds"],
            effort=score.effort_policy(settings),
            case=name,
            fault="cutoff" if last else name,
            taskDigest=digest,
            repeat=1,
            status=row["status"],
            draftRestored=c.state.get("draft")
            == dict(setup=REMEMBER, primary=prompt, verification=CHECK)[next(reversed(turns))],
            passed=bool(good and exact),
            manual=False,
            correctionKept=correction,
            draftConsistent=consistent,
            summaryKept=summary_kept,
            firstTextMs=primary.get("firstTextMs"),
            primaryElapsedMs=primary.get("elapsedMs"),
            summaryWaitMs=primary.get("summaryWaitMs"),
            verificationMs=turns.get("verification", {}).get("elapsedMs"),
            turns=turns,
            elapsedMs=elapsed,
            posts=attempts,
            http=int(error[1]) if error else None,
        )


def verified_turns(sample):
    """Replay the public task contract from the ordered POSTs and transcript digests."""
    name = sample["case"]
    cap, last = budget(name)
    _, _, expected, digest = task(name)
    if sample.get("taskDigest") != digest or sample["fault"] != ("cutoff" if last else name):
        return False
    stages = {
        "reopen": ["setup", "primary"],
        "compaction": ["primary", "verification"],
    }.get(name, ["primary"])
    turns = sample.get("turns", {})
    if set(turns) != set(stages):
        return False
    attempts = sample["posts"]
    ordered = []
    for stage in stages:
        turn = turns[stage]
        wanted = answer_digest("OK" if stage == "setup" else expected)
        compact = name == "compaction" and stage == "primary"
        if (
            turn.get("status") != "succeeded"
            or turn.get("answerDigest") != wanted
            or not score.number(turn.get("firstTextMs"))
            or not score.number(turn.get("elapsedMs"))
            or turn["firstTextMs"] > turn["elapsedMs"]
            or any(
                type(turn.get(k)) is not int or turn[k] != int(compact)
                for k in ("capacityStarts", "compacted")
            )
        ):
            return False
        group = [p for p in attempts if p.get("stage") == stage]
        summaries = [p for p in group if p.get("kind") == "summary"]
        if bool(summaries) != compact or (summaries and summaries[-1].get("limited") is not False):
            return False
        replies = group[len(summaries) :]
        if (
            group[: len(summaries)] != summaries
            or not replies
            or replies[0].get("kind") != "answer"
        ):
            return False
        if last:
            # An empty, reasoning-only first window permits one shorter
            # answer before the real text continuation. Never restart later.
            if "cutoffDelivery" in turn:
                delivery = turn["cutoffDelivery"]
                if (
                    not isinstance(delivery, dict)
                    or delivery.get("length") != len(expected)
                    or delivery.get("firstDifference", -1) is not None
                    or not isinstance(delivery.get("publicLengths"), list)
                    or len(delivery["publicLengths"]) != len(replies)
                    or not all(type(n) is int and n >= 0 for n in delivery["publicLengths"])
                ):
                    return False
            kinds = [p.get("kind") for p in replies]
            if (
                not 2 <= len(kinds) <= 1 + MAX_FOLLOWUPS
                or kinds[-1] != "continuation"
                or any(k != "continuation" for k in kinds[2:])
                or kinds[1] not in ("answer", "continuation")
                or turn.get("persistedDigest") != wanted
            ):
                return False
        elif len(replies) != 1:
            return False
        if any("boundaryRetry" in p for p in summaries) or not verified_stops(replies):
            return False
        if any(p.get("thinkingOff") is not True for p in replies[1:]):
            return False
        ordered.extend(group)
    primary = turns["primary"]
    if name == "reopen":
        # Archived trials have either no restart checks or just the
        # snapshot/wire pair. A new provider receipt must cover both stages.
        provider = any("providerAnswerDigest" in t for t in turns.values())
        if provider and any(
            t.get("providerAnswerDigest") != t["answerDigest"] for t in turns.values()
        ):
            return False
        setup = turns["setup"]
        if provider or "snapshotMatches" in setup or "historyMatches" in primary:
            if setup.get("snapshotMatches") is not True or primary.get("historyMatches") is not True:
                return False
    return (
        ordered == attempts
        and sample["output"] == cap
        and sample["firstTextMs"] == primary["firstTextMs"]
        and sample.get("primaryElapsedMs") == primary["elapsedMs"]
        and sample.get("summaryWaitMs") == primary.get("summaryWaitMs")
        and sample.get("verificationMs") == turns.get("verification", {}).get("elapsedMs")
        and sum(t["elapsedMs"] for t in turns.values()) <= sample["elapsedMs"]
    )


def measured_post(post, protocol):
    # Do not promote an absent reasoning counter to measured zero.
    effort = post.get("requestedEffort")
    thinking = post.get("requestedThinking")
    off = effort == "none" if protocol == "responses" else thinking == "disabled"
    reasoning = post.get("reasoning")
    if reasoning is not None and (
        type(reasoning) is not int or not 0 <= reasoning <= post.get("output", -1)
    ):
        return False
    return (
        "requestedEffort" in post
        and "requestedThinking" in post
        and effort in (None, "none", "low", "medium", "high", "xhigh", "max")
        and thinking in (None, "enabled", "disabled")
        and post.get("thinkingOff") is off
        and post.get("reasoningEvidence")
        == ("unknown" if reasoning is None else "positive" if reasoning else "zero")
        and post.get("failed", False) is False
        and type(post.get("limited")) is bool
        and type(post.get("toolCount")) is int
        and post["toolCount"] == 0
        and post.get("providerStop") == replay.CHAT_STOPS[protocol][post["limited"]]
        and bool(re.fullmatch("[a-f0-9]{64}", post["fingerprint"]))
    )


def session_matches(sample):
    receipt = sample.get("sessionReceipt", {})
    posts = sample["posts"]
    return (
        all(type(receipt.get(k)) is int for k in ("requests", "input", "output", "unknown"))
        and receipt["unknown"] == 0
        and receipt["requests"] == len(posts)
        and all(receipt[k] == sum(p.get(k, -1) for p in posts) for k in ("input", "output"))
    )


def observations(samples):
    # Within one qualified build/route/reported revision only. A delivered
    # task is not evidence that the provider honored every requested knob.
    groups = defaultdict(list)
    for row in samples:
        for p in row["posts"]:
            groups[p["kind"], p["cap"], p["requestedEffort"], p["requestedThinking"]].append(
                (row["case"], p)
            )
    for (kind, cap, effort, thinking), group in groups.items():
        posts = [p for _, p in group]
        yield dict(
            kind=kind,
            cap=cap,
            effort=effort,
            thinking=thinking,
            deliveredCases=sorted({case for case, _ in group}),
            requests=len(posts),
            limited=sum(p["limited"] for p in posts),
            input=sum(p["input"] for p in posts),
            output=sum(p["output"] for p in posts),
            reasoning=sum(p["reasoning"] for p in posts)
            if all("reasoning" in p for p in posts)
            else None,
            cached=sum(p["cached"] for p in posts) if all("cached" in p for p in posts) else None,
            absoluteInputError=sum(abs(p["estimatedInput"] - p["input"]) for p in posts)
            if all(type(p.get("estimatedInput")) is int for p in posts)
            else None,
        )


def release_gate(samples, model, service):
    """One selected route and one complete, unassisted campaign, not a provider ranking."""
    endpoint = route(model, service)
    try:
        for row in samples:
            score.validate(row)
            if row["case"] not in CASES or row.get("unsupported"):
                raise ValueError("unexpected trial")
        return campaign(samples, model, service, endpoint)
    except (KeyError, TypeError, ValueError, AttributeError):
        # A malformed imported sample is never a successful measurement.
        return dict(passed=False, checks=dict(validSamples=False), observations=[])


def campaign(samples, model, service, endpoint):
    posts = [p for row in samples for p in row["posts"]]
    continuations = [p for p in posts if p.get("kind") == "continuation"]
    disabled = [p for p in posts if p.get("thinkingOff")]
    versions = score.reported_models(posts)
    compact = next((s for s in samples if s["case"] == "compaction"), None)
    receipt = (
        compact.get("turns", {}).get("primary", {}).get("compactionQuality") if compact else None
    )
    link = quality.evidence(
        receipt,
        origin="foreground",
        requests=sum(
            p.get("stage") == "primary" and p.get("kind") == "answer" for p in compact["posts"]
        )
        if compact
        else 0,
    )
    checks = dict(
        complete=[s["case"] for s in samples] == list(CASES),
        pinned=all(
            s["source"] == "live"
            and s["suite"] == SUITE
            and s.get("contract") == CONTRACT
            and s["product"] == "NeverD"
            and s["track"] == "matched"
            and s["repeat"] == 1
            and s["model"] == model["model"]
            and s["route"] == endpoint
            and s["protocol"] == model["protocol"]
            and s["context"] == WINDOW
            and s["timeoutSeconds"] == TIMEOUT
            and re.fullmatch("[a-f0-9]{64}", s["version"])
            for s in samples
        )
        and len({(s["version"], s["effort"]) for s in samples}) == 1,
        stableReportedModel=len(versions) == 1
        and all(
            p.get("reportedModelHash") and p.get("reportedModelChanged") is False for p in posts
        ),
        qualified=all(
            s["passed"]
            and not s["manual"]
            and s["status"] == "succeeded"
            and s.get("draftRestored") is False
            and s.get("http") is None
            for s in samples
        ),
        receipts=bool(posts)
        and all(p.get("receipt") is True and measured_post(p, model["protocol"]) for p in posts)
        and all(session_matches(s) for s in samples),
        budget=all(
            s["output"] == budget(s["case"])[0] and within_budget(s["posts"], s["output"])
            for s in samples
        ),
        delivery=all(verified_turns(s) for s in samples),
        compactionQuality=link == "verified"
        and receipt["answerCorrect"]
        and receipt["retained"] in ("both", "current")
        and compact.get("summaryKept") is (receipt["summary"] in ("both", "current")),
        continuation=all(s.get("draftConsistent") is True for s in samples if budget(s["case"])[1]),
        thinkingSwitch=bool(continuations)
        and all(p.get("thinkingOff") for p in continuations)
        and not any(p.get("reasoningEvidence") == "positive" for p in disabled),
        correction=all(
            s.get("correctionKept") is True for s in samples if s["case"] in ("compaction", JOINT)
        ),
        timing=all(
            s["firstTextMs"] is not None
            and (
                s["case"] != "compaction"
                or (s["summaryWaitMs"] is not None and s["verificationMs"] is not None)
            )
            for s in samples
        ),
    )
    passed = all(checks.values())
    measured = [p for p in posts if p.get("receipt") and "cached" in p]
    covered = sum(p["input"] for p in measured)
    cached = sum(p["cached"] for p in measured) if measured else None
    return dict(
        passed=passed,
        checks=checks,
        compactionEvidence=link,
        contract=CONTRACT,
        scope="text-only",
        workspaceEvidence="unknown",
        build=samples[0]["version"] if checks["pinned"] else None,
        effort=samples[0]["effort"] if checks["pinned"] else None,
        observations=list(observations(samples)) if passed else [],
        service=service,
        route=endpoint,
        model=model["model"],
        protocol=model["protocol"],
        reportedModelHashes=versions,
        missingReportedModel=sum(not p.get("reportedModelHash") for p in posts),
        changedReportedModel=sum(bool(p.get("reportedModelChanged")) for p in posts),
        context=WINDOW,
        timeoutSeconds=TIMEOUT,
        cases=[s["case"] for s in samples],
        posts=len(posts),
        providerStops={
            code: sum(p.get("providerStop") == code for p in posts)
            for code in replay.CHAT_STOPS[model["protocol"]]
        },
        continuations=len(continuations),
        thinkingOffRequests=len(disabled),
        thinkingOffEvidence={
            key: sum(p.get("reasoningEvidence") == key for p in disabled)
            for key in ("positive", "zero", "unknown")
        },
        missingUsage=sum(not p.get("receipt") for p in posts),
        missingCache=len(posts) - len(measured),
        cached=cached,
        cacheMeasuredInput=covered if measured else None,
        cacheHitRate=cached / covered if covered else None,
        missingCosts=sum(p["cost"] is None for p in posts),
    )


def workspace_recovery(cli, version, model, service, server=None, prices=None):
    """A separate read-only arm. Never submit it as a text quality campaign."""
    protocol = model["protocol"]
    cap = 128
    history = []
    stages = []
    # A range can be abbreviated into a single short response. Provide
    # literal source text so even the saved prefixes can be verified.
    originals = [" ".join(map(str, range(n, n + 400))) + " END" for n in (1, 501)]
    prompts = [
        *(
            "Copy the entire line below verbatim, including every number. No omissions, no ellipses. Only the line, no tools:\n"
            + line
            for line in originals
        ),
        "Stop listing numbers. Reply only with OK.",
        "New question. Reply only with READY. No tools.",
    ]
    with project(cli, model, service, cap, server, workspace=True) as c:
        for i, question in enumerate(prompts):
            check(c.state["toolAccess"] == "read-only")
            row, _, _, events = ask(c, question, side=i > 0)
            attempts = posts(events, c.model, prices, protocol, workspace=True)
            request = next(e["request"] for e in events if e["kind"] == "model_request")
            sent = replay.public_turns(request.get("input", request.get("messages")))
            history.append(("user", question))
            expected_tools = i == 0 or (i == 3 and protocol != "chat-completions")
            ok = (
                history == sent
                and within_budget(attempts, cap)
                and len(attempts) <= 1 + MAX_FOLLOWUPS
                and all(
                    not p.get("failed")
                    and p["providerStop"] == replay.CHAT_STOPS[protocol][p["limited"]]
                    and bool(p["toolCount"]) == (j == 0 and expected_tools)
                    for j, p in enumerate(attempts)
                )
                and not any(e["kind"] == "tool_receipt" for e in events)
            )
            stage = dict(
                status=row["status"],
                posts=attempts,
                publicMessages=len(sent),
                historyMatches=history == sent,
                historyDigest=hashlib.sha256(json.dumps(sent).encode()).hexdigest(),
                promptDigest=hashlib.sha256(question.encode()).hexdigest(),
            )
            stages.append(stage)
            if i < 2:
                ok &= (
                    row["status"] == "interrupted"
                    and row["turnUsage"].get("recovery") == "prefix"
                    and attempts[-1]["limited"]
                )
                if ok:
                    check(c.invoke("prepareReplyRecovery", row["id"], i > 0, True))
                    c.reopen()
                    saved = c.side["inheritedMessages"]
                    prefix = saved[-1]["text"]
                    history.append(("assistant", prefix))
                    stage["prefixChars"] = len(prefix)
                    stage["prefixDigest"] = hashlib.sha256(prefix.encode()).hexdigest()
                    stage["matchedChars"] = len(os.path.commonprefix([originals[i], prefix]))
                    stage["prefixMatches"] = originals[i].startswith(prefix)
                    stage["snapshotMatches"] = (
                        bool(prefix)
                        and row["text"].startswith(prefix)
                        and [(m["role"], m["text"]) for m in saved] == history
                        and all(m["status"] == "snapshot" for m in saved[1::2])
                    )
                    # A provider copy error is not a corrupt snapshot. Still
                    # check the next turn, but require both for a pass.
                    ok &= stage["snapshotMatches"]
            else:
                stage["answerMatches"] = row["text"].strip() == ("OK" if i == 2 else "READY")
                ok &= row["status"] == "succeeded"
                history.append(("assistant", row["text"]))
            if not ok:
                break
        billed = sum(e["kind"] in ("model_request", "context_summary_request") for e in c.events())
        ok &= billed == sum(len(stage["posts"]) for stage in stages)
        return dict(
            scope="read-only-recovery",
            source="mock" if server else "live",
            version=version,
            service=service,
            protocol=protocol,
            model=c.model,
            cap=cap,
            stages=stages,
            requests=billed,
            passed=bool(
                ok
                and len(stages) == len(prompts)
                and all(s["prefixMatches"] for s in stages[:2])
                and all(s["answerMatches"] for s in stages[2:])
            ),
        )


def route_tests(cli, version, server):
    count = 0
    for spec in capabilities():
        service, protocol = spec["service"], spec["protocol"]
        model = dict(url=spec["endpoint"], protocol=protocol, model=spec["model"])
        prefix = f"quality_{service}_{protocol}_{model['model']}"

        def run(case, label, plan):
            nonlocal count
            print("RUN", prefix + "_" + label, flush=True)
            server.requests, server.times, server.plan = [], [], plan
            sample = trial(cli, version, model, service, case, server, (1, 10, 20))
            score.validate(sample)
            assert len(sample["posts"]) == len(server.requests) == len(plan)
            count += 1
            return sample

        def reply(text, limited=False):
            return replay.protocol_reply(protocol, text, limited=limited)

        print("RUN", prefix + "_workspace_recovery", flush=True)
        server.requests, server.times = [], []
        server.plan = [
            reply(" ".join(map(str, range(n, n + 10))) + " ", True)
            for first in (1, 501)
            for n in range(first, first + 40, 10)
        ]
        server.plan.extend([reply("OK"), reply("READY")])
        observation = workspace_recovery(cli, version, model, service, server, (1, 10, 20))
        assert observation["passed"] and observation["requests"] == len(server.requests) == 10, (
            observation
        )
        count += 1
        if service == "morph":
            print("RUN", prefix + "_workspace_echo", flush=True)
            server.requests, server.times = [], []
            server.plan[2] = reply("18 19 20 21 22 23 24 25 ", True)
            observation = workspace_recovery(cli, version, model, service, server)
            first = observation["stages"][0]
            assert not observation["passed"] and observation["requests"] == 10
            assert first["snapshotMatches"] and not first["prefixMatches"]
            assert first["matchedChars"] < first["prefixChars"]
            assert all(s["historyMatches"] for s in observation["stages"])
            count += 1

        # A revision on a streamed response is evidence, not the configured ID.
        raw = reply(MARK)
        field = {
            "responses": b'"response": {',
            "chat-completions": b"data: {",
            "messages": b'"message": {',
        }[protocol]
        raw = raw.replace(field, field + b'"model":"revision-test",', 1)
        sample = run("marker", "reported", [raw])
        assert sample["passed"]
        post = sample["posts"][0]
        assert post["reportedModelHash"] == hashlib.sha256(b"revision-test").hexdigest()
        assert "revision-test" not in str(sample)
        if protocol == "messages":
            assert (
                post["input"] == 112
                and post["cached"] == 90
                and post["cacheWrite"] == 2
                and post["cost"] is None
            )

        # The first completed continuation echoes the last field. The
        # corrected POST is not a second answer or a provider length stop.
        numbers = sequence(300)
        split = numbers.index("74 ")
        sample = run(
            "limit-512",
            "boundary_retry",
            [reply(numbers[:split], True), reply("73 " + numbers[split:]), reply(numbers[split:])],
        )
        cut, disputed, final = sample["posts"]
        assert sample["passed"] and verified_stops(sample["posts"])
        assert cut["limited"] and not disputed["limited"] and not final["limited"]
        assert disputed.pop("boundaryRetry") == 2 and not verified_stops(sample["posts"])
        for invalid in (True, 1, 3, "2", None):
            disputed["boundaryRetry"] = invalid
            assert not verified_stops(sample["posts"])
        disputed["boundaryRetry"] = 2
        final["fingerprint"] = disputed["fingerprint"]
        assert not verified_stops(sample["posts"])

        numbers = sequence(100).replace("END", MARK)
        split = numbers.index(" 51")
        limited = reply(numbers[:split], True)
        if isinstance(limited, dict):
            limited["model"] = "revision-test"
        else:
            limited = limited.replace(field, field + b'"model":"revision-test",', 1)
        cut = run(JOINT, "revision_cutoff", [limited, reply(numbers[split:])])
        assert cut["passed"] and cut["posts"][0]["reportedModelHash"] == post["reportedModelHash"]
        assert cut["posts"][1]["reportedModelHash"] is None
        for label, plan, expected in (
            ("joint", [reply(numbers[:split], True), reply(numbers[split:])], True),
            (
                "stale",
                [reply(numbers[:split], True), reply(numbers[split:].replace(MARK, "MAPLE-4378"))],
                False,
            ),
            (
                "gap",
                # The first wrong suffix must now be rejected before
                # delivery. Repeat the same omission on the bounded retry.
                [reply(numbers[:split], True)] + [reply(numbers[split:].replace(" 54 ", " "))] * 2,
                False,
            ),
            ("no_cut", [reply(numbers)], False),
        ):
            sample = run(JOINT, label, plan)
            assert sample["passed"] == expected, (label, sample)
            if label == "gap":
                assert sample["status"] == "interrupted" and not sample["correctionKept"]
                assert sample["posts"][1]["boundaryRetry"] == 2
                assert all(UPDATE in str(body) for body in server.requests)
            else:
                assert sample["correctionKept"] == (label != "stale")
            assert all(p["cap"] == 128 and not p["thinkingOff"] for p in sample["posts"])
            assert all(p["reportedModelHash"] is None for p in sample["posts"])

        if model["model"] not in (replay.MORPH_FLASH, "deepseek-v4-pro"):
            continue
        for delay in ("primary", "verification"):

            class Delayed(list):
                def __getitem__(self, index):
                    body = server.requests[-1]
                    last = body.get("input", body.get("messages"))[-1]["content"]
                    if (index == 0 and delay == "primary") or (
                        last == CHECK and delay == "verification"
                    ):
                        time.sleep(0.120)
                    return reply(MARK if last in (QUESTION, CHECK) else replay.SUMMARY)

            # Summary chunk counts vary by protocol.
            print("RUN", prefix + "_delayed_" + delay, flush=True)
            server.requests, server.times, server.plan = [], [], Delayed([0] * 8)
            sample = trial(cli, version, model, service, "compaction", server)
            score.validate(sample)
            assert sample["passed"], sample
            first, second = (sample["turns"][t] for t in ("primary", "verification"))
            assert sample["firstTextMs"] == first["firstTextMs"]
            assert sample["elapsedMs"] >= first["elapsedMs"] + second["elapsedMs"]
            assert sample["verificationMs"] == second["elapsedMs"]
            if delay == "primary":
                assert sample["summaryWaitMs"] >= 110 and sample["firstTextMs"] >= 110
            else:
                assert sample["verificationMs"] >= 110
            count += 1
    return count


def self_test(cli, version):
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        count = 0
        try:
            for service, alias, protocol in (
                ("morph", replay.MORPH_FLASH, "responses"),
                ("deepseek", "deepseek-v4-flash", "responses"),
                ("deepseek", "deepseek-v4-pro", "chat-completions"),
            ):
                host = "api.morphllm.com" if service == "morph" else "api.deepseek.com"
                model = dict(url="https://" + host + "/v1", protocol=protocol, model=alias)

                def ok(text, limited=False):
                    return replay.protocol_reply(protocol, text, limited=limited)

                class Plan(list):
                    def __getitem__(self, index):
                        body = server.requests[-1]
                        last = body.get("input", body.get("messages"))[-1]["content"]
                        if last in (QUESTION, CHECK):
                            return ok(MARK)
                        return super().__getitem__(index)

                cases = [
                    ("marker", [ok(MARK)], True),
                    ("reopen", [ok("OK"), ok(MARK)], True),
                    ("compaction", Plan([ok(replay.SUMMARY)] * 6), True),
                    ("marker", [ok("wrong")], False),
                    ("reopen", [ok("OK"), ok("wrong")], False),
                    ("marker", [(402, "payment")], False),
                ]
                for name, (_, last) in LIMITS.items():
                    numbers = sequence(last)
                    split = numbers.index(" 51")
                    cases.extend(
                        [
                            (name, [ok(numbers[:split], True), ok(numbers[split:])], True),
                            (name, [ok(numbers)], False),
                            (name, [ok("", True), ok("", True)], False),
                        ]
                    )
                if protocol == "responses":
                    cases += [
                        (
                            "marker",
                            [replay.packet(type="response.output_text.delta", delta=MARK)],
                            False,
                        ),
                        (
                            "marker",
                            [dict(status="completed", output=[replay.response_item(MARK)])],
                            False,
                        ),
                    ]
                if protocol == "chat-completions":
                    # Even an exact answer doesn't count if the server exceeded
                    # the requested budget on a continuation.
                    for name, (cap, last) in LIMITS.items():
                        numbers = sequence(last)
                        split = numbers.index(" 51")
                        over = replay.chat(numbers[split:])
                        over["usage"]["completion_tokens"] = cap + 1
                        cases.append((name, [ok(numbers[:split], True), over], False))
                for name, plan, expected in cases:
                    label = f"quality_{service}_{protocol}_{name}_{count}"
                    print("RUN", label, flush=True)
                    server.requests, server.times, server.plan = [], [], plan
                    sample = trial(cli, version, model, service, name, server, (1, 10, 20))
                    score.validate(sample)
                    assert sample["passed"] == expected, (label, sample)
                    if name == "reopen":
                        turns = sample["turns"]
                        assert (
                            turns["setup"]["snapshotMatches"] and turns["primary"]["historyMatches"]
                        )
                        assert verified_turns(sample) is expected
                        if expected:
                            for stage, key in (
                                ("setup", "snapshotMatches"),
                                ("primary", "historyMatches"),
                            ):
                                changed = {**turns, stage: {**turns[stage], key: False}}
                                assert not verified_turns(dict(sample, turns=changed))
                    assert len(sample["posts"]) == len(server.requests)
                    if name == "compaction":
                        assert sample["correctionKept"] and not sample["summaryKept"]
                        last = str(server.requests[-1])
                        assert "Park notes" in last and MARK in last and "BLUE-KITE" not in last
                    if expected:
                        assert all(p["cost"] is not None for p in sample["posts"])
                    count += 1
            assert count == 42
            count += route_tests(cli, version, server)
        finally:
            server.shutdown()
    assert count == 131
    print("Passed", count, "quality replays")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--self-test", action="store_true")
    action.add_argument("--live", choices=("morph", "deepseek"))
    action.add_argument("--capabilities", action="store_true")
    action.add_argument(
        "--calibration",
        action="store_true",
        help="review matched cold input receipts offline; never send requests",
    )
    parser.add_argument(
        "--verify-scope",
        type=Path,
        help="offline: match a current deployment JSON against one text-only campaign and this CLI",
    )
    parser.add_argument("--samples", type=Path)
    parser.add_argument("--report", type=Path)
    parser.add_argument(
        "--workspace-recovery",
        action="store_true",
        help="separate read-only workspace probe with --live; not a release gate",
    )
    parser.add_argument(
        "--usd-per-million", type=float, nargs=3, metavar=("CACHED", "UNCACHED", "OUTPUT")
    )
    args = parser.parse_args()
    if args.verify_scope and not (args.capabilities and args.samples):
        parser.error("--verify-scope requires --capabilities and --samples")
    if args.workspace_recovery and (not args.live or args.report):
        parser.error("--workspace-recovery requires --live and --samples, without --report")
    if args.calibration:
        if not args.samples:
            parser.error("--calibration needs --samples")
        rows = [json.loads(line) for line in args.samples.read_bytes().splitlines()]
        if any(row.get("record") == score.INTERRUPTION for row in rows):
            parser.error("interrupted campaign: no calibration")
        print(json.dumps(calibration.report(rows), indent=2))
        return 0
    if args.capabilities:
        rows = (
            [json.loads(line) for line in args.samples.read_bytes().splitlines()]
            if args.samples
            else []
        )
        if args.verify_scope:
            target = json.loads(args.verify_scope.read_bytes())
            matched = matches_scope(rows, target, hashlib.sha256(args.cli.read_bytes()).hexdigest())
            print(json.dumps(dict(evidence="verified" if matched else "unknown")))
            return 0 if matched else 1
        print(json.dumps(list(capabilities(rows)), indent=2))
        return 0
    cli = args.cli.resolve()
    version = hashlib.sha256(cli.read_bytes()).hexdigest()
    if not __debug__:
        parser.error("quality checks require assertions")
    if args.self_test:
        self_test(cli, version)
        return 0
    if not args.samples or not hasattr(signal, "alarm"):
        parser.error("live runs require --samples and a POSIX deadline")
    if args.report and (
        args.report.exists() or args.report.resolve() in (
            args.samples.resolve(), Path(str(args.samples) + ".attempts.jsonl").resolve()
        )
    ):
        parser.error("use a fresh report path distinct from the samples")
    if args.usd_per_million and not all(math.isfinite(p) and p >= 0 for p in args.usd_per_million):
        parser.error("prices must be finite nonnegative USD rates")

    def expired(*_):
        raise TimeoutError()

    signal.signal(signal.SIGALRM, expired)
    try:
        model = json.loads((Path.home() / ".nd_harness/config.json").read_bytes())["model"]
        route(model, args.live)
        samples = []
        with args.samples.open("x", encoding="utf-8") as out:
            if args.workspace_recovery:
                with attempt(out, "workspace-recovery", 300) as save:
                    item = workspace_recovery(
                        cli, version, model, args.live, prices=args.usd_per_million
                    )
                    save(item)
                print(
                    item["scope"],
                    "passed" if item["passed"] else "failed",
                    "posts",
                    item["requests"],
                )
                return 0 if item["passed"] else 1
            for name in CASES:
                with attempt(out, name, 150) as save:
                    sample = trial(cli, version, model, args.live, name, prices=args.usd_per_million)
                    score.validate(sample)
                    save(sample)
                samples.append(sample)
                print(
                    name,
                    "passed" if sample["passed"] else "failed",
                    "posts",
                    len(sample["posts"]),
                    "http",
                    sample["http"],
                    flush=True,
                )
                if sample["http"] in (401, 402, 403, 429) or (
                    name == "marker" and not sample["passed"]
                ):
                    break
        gate = release_gate(samples, model, args.live)
        if args.report:
            with args.report.open("x", encoding="utf-8") as out:
                print(json.dumps(gate, indent=2), file=out)
        print("Release checks:", json.dumps(gate["checks"]))
        return 0 if gate["passed"] else 1
    except Exception as exc:
        # Workspace errors can carry provider text; keep them out of logs.
        print("Live trial blocked:", type(exc).__name__, file=sys.stderr)
        return 2
    finally:
        signal.alarm(0)


if __name__ == "__main__":
    sys.exit(main())
