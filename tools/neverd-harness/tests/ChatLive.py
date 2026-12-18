#!/usr/bin/env python3
"""Opt-in text quality checks. CTest runs only --self-test, without any user profile."""

import argparse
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
import ChatReplay as replay  # noqa: E402
import ChatScore as score  # noqa: E402

MARK = "ORCHID-1567"
QUESTION = "What is the current park name? Reply only with the exact name."
CHECK = "Repeat the corrected park name exactly. Only the name."
SHORT = f"Return only this exact park name: {MARK}"
REMEMBER = f"The park name is {MARK}. Remember it. Reply only OK."
LIMITS = {"limit": (128, 100), "limit-512": (512, 300)}
CASES = ("marker", *LIMITS, "reopen", "compaction")
WINDOW = 12288
TIMEOUT = 45


def check(condition):
    if not condition:
        raise ValueError("Unexpected profile or workspace state")


def route(model, service):
    protocol = model["protocol"]
    if service == "morph":
        check(model["model"] == replay.MORPH_FLASH and protocol == "responses")
        host = "https://api.morphllm.com"
    else:
        check(
            service == "deepseek"
            and model["model"] in ("deepseek-flash", "deepseek-v4-flash", "deepseek-v4-pro")
        )
        check(protocol in ("responses", "chat-completions"))
        host = "https://api.deepseek.com"
    suffix = "responses" if protocol == "responses" else "chat/completions"
    check(model["url"].rstrip("/") in (host, host + "/v1", host + "/v1/" + suffix))
    return host + "/v1/" + suffix


class TextChat(replay.Workspace):
    def open(self):
        env = {
            k: os.environ[k]
            for k in ("HOME", "USER", "TMPDIR", "LANG", "LOGNAME", "PATH", "SystemRoot")
            if k in os.environ
        }
        env["NEVERD_HARNESS_CHAT_TEXT_ONLY"] = "1"
        super().open(env=env, cwd=self.root, stderr=subprocess.DEVNULL)
        while self.state.get("credentialBusy"):
            self.read()
        if not self.server:
            settings = self.state["modelSettings"]
            check(settings["hasKey"] and not self.state.get("credentialStatus"))
            check(route(settings, self.service) == self.endpoint)
            check(settings["model"] == self.model)


def seed(c):
    # A public synthetic v1 transcript, never read from an existing project.
    directory = c.book / ".nd-harness"
    session = c.state["activeProject"]["sessionId"]
    if session:
        directory = directory / "sessions" / session
    path = directory / "router/context.json"
    check(not path.exists() and c.book in path.resolve().parents)
    path.parent.mkdir(exist_ok=True, parents=True)
    story = (
        "The rain stopped at noon. The blue boat drifted slowly along the river toward the grove. "
    )
    turns = [
        ("Use MAPLE-4378 as the park name.", "Noted."),
        ("Correction: the current park name is " + MARK + ".", "Updated."),
        ("Read these background notes: " + story * 340, "Read."),
    ]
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
def project(cli, model, service, cap, server):
    with tempfile.TemporaryDirectory(prefix="nd-text-quality-") as root:
        c = TextChat(cli, server, Path(root).resolve())
        c.service = service
        c.model = model["model"]
        c.endpoint = route(model, service)
        settings = dict(
            protocol=model["protocol"],
            model=c.model,
            contextTokens=WINDOW,
            outputTokens=cap,
            timeoutSeconds=TIMEOUT,
            useModelDefaults=False,
            followModelContext=False,
        )
        try:
            if server:
                settings["url"] = (
                    f"http://127.0.0.1:{server.server_port}/" + c.endpoint.split("/v1/")[-1]
                )
                c.create(settings)
            else:
                # The app, not this test, resolves the saved credential. Never
                # copy the source config, projects, sharing or provider list.
                settings.update(
                    url=model["url"],
                    credentialId=model["credentialId"],
                    reasoningEffort=model.get("reasoningEffort", ""),
                )
                check(
                    settings["credentialId"]
                    and settings["reasoningEffort"] in ("", "off", "low", "medium", "high", "max")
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
                (home / "config.json").write_text(json.dumps(config), encoding="utf-8")
                c.open()
                check(c.invoke("createProject", "Park notes", str(c.book)))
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
            yield c
        finally:
            c.close()


def ask(c, prompt):
    start = time.monotonic()
    size = len(c.rows)
    c.submit(prompt)
    while len(c.rows) < size + 2 or c.rows[-1]["status"] == "running" or c.state["running"]:
        c.read()
    row = c.rows[-1]
    elapsed = round((time.monotonic() - start) * 1000)
    first = row.get("turnUsage", {}).get("phases", {}).get("firstTextMs")
    events = [e for e in c.events() if e.get("runId") == row.get("runId")]
    return row, elapsed, first, events


def posts(events, model, prices):
    # Export hashes and numeric counters only, never audit payloads, text,
    # private reasoning, credential references or provider error strings.
    result = []
    for event in events:
        kind = event["kind"]
        if kind in ("model_request", "context_summary_request"):
            body = event["request"]
            check(not body.get("tools") and body["model"] == model)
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
            direct = (
                body.get("reasoning", {}).get("effort") == "none"
                or body.get("thinking", {}).get("type") == "disabled"
            )
            result.append(
                dict(
                    fingerprint=fingerprint,
                    kind=tag,
                    cap=cap,
                    thinkingOff=direct,
                    cost=None,
                    receipt=False,
                )
            )
        if kind not in ("model_response", "context_summary_response"):
            continue
        post = result[-1]
        usage = event.get("usage", {})
        inp = usage.get("input_tokens", usage.get("prompt_tokens"))
        out = usage.get("output_tokens", usage.get("completion_tokens"))
        post["limited"] = bool(event.get("outputLimited"))
        if event.get("usageIncomplete") or not all(type(n) is int and n >= 0 for n in (inp, out)):
            continue
        post.update(receipt=True, input=inp, output=out)
        details = usage.get("output_tokens_details", usage.get("completion_tokens_details"))
        reasoning = details.get("reasoning_tokens") if isinstance(details, dict) else None
        if type(reasoning) is int and 0 <= reasoning <= out:
            post["reasoning"] = reasoning
        details = usage.get("input_tokens_details", usage.get("prompt_tokens_details"))
        cache = details.get("cached_tokens") if isinstance(details, dict) else None
        if cache is None:
            cache = usage.get("prompt_cache_hit_tokens")
        miss = usage.get("prompt_cache_miss_tokens")
        if (
            type(cache) is int
            and 0 <= cache <= inp
            and (
                "prompt_cache_miss_tokens" not in usage
                or (type(miss) is int and miss == inp - cache)
            )
        ):
            post["cached"] = cache
            if prices:
                hit_rate, miss_rate, output_rate = prices
                post["cost"] = (
                    hit_rate * cache + miss_rate * (inp - cache) + output_rate * out
                ) / 1_000_000
    return result


def sequence(last):
    return " ".join(map(str, range(1, last + 1))) + " END"


def trial(cli, version, model, service, name, server=None, prices=None):
    cap, last = LIMITS.get(name, (1024, 0))
    with project(cli, model, service, cap, server) as c:
        if name == "compaction":
            path = seed(c)
        setup = []
        valid = True
        if name == "reopen":
            initial, elapsed, first, setup = ask(c, REMEMBER)
            valid = initial["status"] == "succeeded" and initial["text"].strip() == "OK"
            if valid:
                c.reopen()
        prompt = SHORT if name == "marker" else QUESTION
        if last:
            prompt = f"Print the integers 1 through {last} in order, separated by spaces, then END. Nothing else."
        if valid:
            row, elapsed, first, events = ask(c, prompt)
        else:
            row, events = initial, []
        summary_kept = None
        if name == "compaction":
            context = json.loads(path.read_bytes())
            summary_kept = MARK in context.get("checkpoint", "")
            retained = [g for g in context["groups"] if g.get("requestOnly")]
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
                # A live summary may itself mention the name. Exercise the
                # omission independently: in the disposable fixture only,
                # remove the answer and replace the summary with a neutral
                # one, leaving just the app's retained user requests.
                c.close()
                context["groups"] = retained
                context["checkpoint"] = replay.SUMMARY.replace("Keep BLUE-KITE", "Park notes")
                context["usage"]["measured"] = False
                context["usage"].pop("checkpointPreview", None)
                context.pop("chatInputHash", None)
                path.write_text(json.dumps(context), encoding="utf-8")
                c.open()
                setup = events
                prompt = CHECK
                row, elapsed, first, events = ask(c, prompt)
        attempts = posts(setup + events, c.model, prices)
        totals = c.usage.get("sessionTotals", {})
        error = re.search(r"HTTP (\d{3})", row["text"]) if row["status"] != "succeeded" else None
        good = (
            valid
            and row["status"] == "succeeded"
            and not c.state["queuePaused"]
            and first is not None
            and attempts
            and len(attempts) == totals.get("requests")
            and totals.get("unknown") == 0
            and all(
                p["receipt"] and type(p["cap"]) is int and p["output"] <= p["cap"] for p in attempts
            )
            and all(p["cap"] == cap for p in attempts if p["kind"] != "summary")
        )
        answer = row["text"].strip()
        wanted = sequence(last) if last else MARK
        exact = " ".join(answer.split()) == wanted
        correction = consistent = None
        if last:
            consistent = (
                exact
                and any(p.get("limited") for p in attempts)
                and any(p["kind"] == "continuation" for p in attempts)
            )
            good = good and consistent
        if name == "compaction":
            correction = valid and exact and row["status"] == "succeeded"
        return dict(
            source="mock" if server else "live",
            suite="text-quality-v1",
            track="matched",
            model=c.model,
            currency="USD" if prices else "unknown",
            cache="uncontrolled",
            language="en",
            length="long" if name == "compaction" else "short",
            product="NeverD",
            version=version,
            route=("loopback:" if server else "") + c.endpoint,
            context=WINDOW,
            output=cap,
            timeoutSeconds=TIMEOUT,
            effort=c.state["modelSettings"].get("reasoningEffort") or "server-default",
            case=name,
            fault="cutoff" if last else name,
            repeat=1,
            status=row["status"],
            draftRestored=c.state.get("draft") == prompt,
            passed=bool(good and exact),
            manual=False,
            correctionKept=correction,
            draftConsistent=consistent,
            summaryKept=summary_kept,
            firstTextMs=first,
            elapsedMs=elapsed,
            posts=attempts,
            http=int(error[1]) if error else None,
        )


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
                    assert len(sample["posts"]) == len(server.requests)
                    if name == "compaction":
                        assert sample["correctionKept"] and not sample["summaryKept"]
                        last = str(server.requests[-1])
                        assert "Park notes" in last and MARK in last and "BLUE-KITE" not in last
                    if expected:
                        assert all(p["cost"] is not None for p in sample["posts"])
                    count += 1
        finally:
            server.shutdown()
    assert count == 42
    print("Passed", count, "quality replays")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--self-test", action="store_true")
    action.add_argument("--live", choices=("morph", "deepseek"))
    parser.add_argument("--samples", type=Path)
    parser.add_argument(
        "--usd-per-million", type=float, nargs=3, metavar=("CACHED", "UNCACHED", "OUTPUT")
    )
    args = parser.parse_args()
    cli = args.cli.resolve()
    version = hashlib.sha256(cli.read_bytes()).hexdigest()
    if not __debug__:
        parser.error("quality checks require assertions")
    if args.self_test:
        self_test(cli, version)
        return 0
    if not args.samples or not hasattr(signal, "alarm"):
        parser.error("live runs require --samples and a POSIX deadline")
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
            for name in CASES:
                signal.alarm(150)
                sample = trial(cli, version, model, args.live, name, prices=args.usd_per_million)
                signal.alarm(0)
                score.validate(sample)
                print(json.dumps(sample), file=out, flush=True)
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
        return 0 if len(samples) == len(CASES) and all(s["passed"] for s in samples) else 1
    except Exception as exc:
        # Workspace errors can carry provider text; keep them out of logs.
        print("Live trial blocked:", type(exc).__name__, file=sys.stderr)
        return 2
    finally:
        signal.alarm(0)


if __name__ == "__main__":
    sys.exit(main())
