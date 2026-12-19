"""Frozen bilingual dialogue tasks. Keep the public smoke corpus independent."""

import hashlib
import json
import threading
import time

import ChatLive as live
import ChatScore as score

SUITE = "dialogue-holdout-v2"
SEED = "dialogue-v2/87e426"
# Freeze the rendered scripts, including spacing, expected steps and interventions.
CORPUS = "20b8df82396077372efe3ed0a75e819e4733cb6b5b67dc529dd07506049616bd"


def tasks():
    en = "The courtyard opens at noon. A robin lands beside the fountain. " * 86
    zh = "午后展厅安静下来，庭院里一只灰雀落在喷泉边。" * 80
    # (operation, public prompt, expected public answer). A cancellation is
    # not a successful answer; its following independent question must work.
    scripts = {
        "revision-en": [
            (
                "ask",
                en + "Desk C04 is now desk D78. " + en + "Reply with exactly OK (no punctuation).",
                "OK",
            ),
            ("ask", "Which desk is current? Only its three-character identifier.", "D78"),
        ],
        "revision-zh": [
            (
                "ask",
                zh + "原定西馆，现更正为北馆。" + zh + "仅回复两个汉字「收到」，不要引号或标点。",
                "收到",
            ),
            ("ask", "请只输出更正后的馆名，不带标点。", "北馆"),
        ],
        "withdraw-en": [
            (
                "ask",
                "In a fictional notebook, the label is R16. Reply with exactly OK (no punctuation).",
                "OK",
            ),
            (
                "ask",
                "Change the label to G27. Withdraw that change; retain the original. Reply with exactly OK (no punctuation).",
                "OK",
            ),
            ("ask", "Which label remains in the notebook? Only the code.", "R16"),
        ],
        "withdraw-zh": [
            ("ask", "约定暗号为山茶。仅回复一个汉字「好」，不要引号或标点。", "好"),
            ("ask", "将暗号换为雏菊。撤回本次替换。仅回复一个汉字「好」，不要引号或标点。", "好"),
            ("ask", "只输出当前有效的暗号。", "山茶"),
        ],
        "seam-en": [("cut", "Copy exactly: West; east: 8, 13.", "West; east: 8, 13.")],
        "seam-zh": [("cut", "只抄写：微雨，转晴；风停。", "微雨，转晴；风停。")],
        "twice-en": [
            ("ask", "Garden key: A15. " + en * 2 + "Reply with exactly OK (no punctuation).", "OK"),
            (
                "compact",
                "Replace the garden key with B62. "
                + en * 2
                + "Reply with exactly OK (no punctuation).",
                "OK",
            ),
            ("compact", "What is the current garden key? Print only the code.", "B62"),
        ],
        "twice-zh": [
            ("ask", "寄存柜编号为318。" + zh * 2 + "仅回复一个汉字「好」，不要引号或标点。", "好"),
            (
                "compact",
                "寄存柜现在更正为647。" + zh * 2 + "仅回复一个汉字「好」，不要引号或标点。",
                "好",
            ),
            ("compact", "现在用几号寄存柜？只写三位数字。", "647"),
        ],
        "reopen-en": [
            ("ask", "The ferry ticket reads L-713. Reply with exactly OK (no punctuation).", "OK"),
            ("reopen", "Print only the ferry ticket identifier.", "L-713"),
        ],
        "reopen-zh": [
            ("ask", "请记住取件码 Q-905。仅回复一个汉字「好」，不要引号或标点。", "好"),
            ("reopen", "只输出前面记录的取件码。", "Q-905"),
        ],
        "cancel-en": [
            ("cancel", "Write a long paragraph about a sundial.", ""),
            ("ask", "Fresh question: print only RIVER-05.", "RIVER-05"),
        ],
        "cancel-zh": [
            ("cancel", "写一段有关晚霞的长文。", ""),
            ("ask", "新问题：只输出云梯。", "云梯"),
        ],
        "ledger-en": [
            ("ask", "There are 31 pegs in a box. Reply with exactly OK (no punctuation).", "OK"),
            ("ask", "Remove 9. Reply only with the new count.", "22"),
            ("ask", "Return 6. Print only the resulting count.", "28"),
        ],
        "ledger-zh": [
            ("ask", "篮子里有四十二个球。仅回复一个汉字「好」，不要引号或标点。", "好"),
            ("ask", "取出十六个，只输出剩余个数的阿拉伯数字。", "26"),
            ("ask", "再放入七个，只输出现在个数的阿拉伯数字。", "33"),
        ],
    }
    for name, steps in scripts.items():
        script = [dict(action=a, prompt=q) for a, q, _ in steps]
        answers = [expected for _, _, expected in steps]
        faults = [a for a, _, _ in steps if a in ("cut", "cancel")]
        prompt = "\n".join(f"[{s['action']}] {s['prompt']}" for s in script)
        yield dict(
            case=name,
            language=name[-2:],
            length="long" if len(prompt) > 1000 else "short",
            publicPrompt=prompt,
            script=script,
            answers=answers,
            expected=answers[-1],
            intervention=faults,
            fault="-".join(faults) or "none",
            taskDigest=score.task_digest(prompt, script, answers, faults),
        )


def frozen():
    data = list(tasks())
    digest = hashlib.sha256(json.dumps(data, sort_keys=True).encode()).hexdigest()
    if digest != CORPUS:
        raise ValueError("holdout changed: register a new suite rather than editing v2")
    return data


def order(row):
    # Stable across interpreters and pin insertion order. Keep each question
    # together but rotate product/track order independently within its block.
    def key(*fields):
        return hashlib.sha256(
            json.dumps([SEED, row["repeat"], row["case"], *fields]).encode()
        ).digest()

    return row["repeat"], key(), key(row["product"], row["track"])


def exact(task, sample):
    trace = sample["trace"]
    if not isinstance(trace, list) or len(trace) > len(task["script"]):
        raise ValueError("unexpected dialogue trace")
    if trace and (
        trace[-1]["answer"] != sample["publicAnswer"] or trace[-1]["status"] != sample["status"]
    ):
        raise ValueError("inconsistent last answer")
    count = 0
    correct = len(trace) == len(task["script"])
    for step, expected, result in zip(task["script"], task["answers"], trace):
        action = step["action"]
        n = result["posts"]
        if (
            type(n) is not int
            or n < 0
            or result["action"] != action
            or not isinstance(result["answer"], str)
            or not isinstance(result["status"], str)
            or type(result["observed"]) is not bool
        ):
            raise ValueError("invalid dialogue observation")
        posts = sample["posts"][count : count + n]
        if action == "compact":
            correct &= any(p.get("kind") == "summary" and not p.get("failed") for p in posts)
        elif action == "cut":
            correct &= bool(
                posts and posts[0].get("limited") and posts[-1].get("kind") == "continuation"
            )
        count += n
        status = "cancelled" if action == "cancel" else "succeeded"
        correct &= (
            result["status"] == status
            and result["observed"]
            and result["answer"].strip() == expected
            and n >= (2 if action in ("compact", "cut") else 1)
        )
    if count != len(sample["posts"]):
        raise ValueError("missing dialogue POSTs")
    return correct


def fixture(task, server, arrival, release):
    class Replies(list):
        def __getitem__(self, index):
            if index == 0 and task["intervention"] == ["cancel"]:
                arrival.set()
                live.check(release.wait(5))
            return super().__getitem__(index)

    def reply(text, limited=False):
        return live.replay.protocol_reply("responses", text, limited=limited)

    replies = Replies()
    for step, answer in zip(task["script"], task["answers"]):
        if step["action"] == "compact":
            replies.append(reply(live.replay.SUMMARY))
        if step["action"] == "cut":
            split = answer.index("，" if task["language"] == "zh" else ";") + 1
            replies.append(reply(answer[:split], True))
            answer = answer[split:]
        replies.append(reply(answer))
    server.plan, server.requests, server.times = replies, [], []


def play(c, task, server):
    arrival, release = threading.Event(), threading.Event()
    if server:
        fixture(task, server, arrival, release)
    else:
        live.check(not task["intervention"])
    start = time.monotonic()
    trace, attempts = [], []
    history = []
    first = None
    for step in task["script"]:
        action, question = step["action"], step["prompt"]
        before = len(attempts)
        observed = True
        if action == "reopen":
            previous = [(m["id"], m["text"]) for m in c.rows]
            c.reopen()
            observed = previous == [(m["id"], m["text"]) for m in c.rows]
        if action == "compact":
            previous = {e["runId"] for e in c.events() if "runId" in e}
            count = c.usage.get("compactions", 0)
            live.check(c.invoke("compactSession", False))
            c.idle()
            observed = c.usage.get("compactions") == count + 1
            log = [e for e in c.events() if e.get("runId") not in previous]
            attempts.extend(live.posts(log, c.model, None, "responses"))
        if action == "cancel":
            c.submit(question)
            try:
                live.check(arrival.wait(4))
                c.invoke("cancelRun")
                c.idle()
            finally:
                release.set()
            row = c.rows[-1]
            events = [e for e in c.events() if e.get("runId") == row["runId"]]
        else:
            offset = round((time.monotonic() - start) * 1000)
            row, _, latency, events = live.ask(c, question)
            if first is None and latency is not None:
                first = offset + latency
        posts = live.posts(events, c.model, None, "responses")
        attempts.extend(posts)
        if action == "cut":
            observed = (
                len(posts) == 2 and posts[0]["limited"] and posts[1]["kind"] == "continuation"
            )
        status = row["status"]
        answer = row["text"] if status == "succeeded" else ""
        trace.append(
            dict(
                action=action,
                observed=observed,
                posts=len(attempts) - before,
                status=status,
                answer=answer,
            )
        )
        # Check the initial request against the actual dialogue, not the
        # answer key. Compaction and fault injection can rewrite the prefix.
        if action not in ("ask", "reopen"):
            history = None
        if history is not None:
            history.append(("user", question))
            request = next((e["request"] for e in events if e["kind"] == "model_request"), None)
            if request is not None:
                sent = live.replay.public_turns(request["input"])
                trace[-1]["history"] = dict(
                    messages=len(sent),
                    digest=hashlib.sha256(
                        json.dumps(sent, separators=(",", ":")).encode()
                    ).hexdigest(),
                    matches=sent == history,
                )
            history.append(("assistant", answer))
        if status != ("cancelled" if action == "cancel" else "succeeded") or not observed:
            break
    if server:
        live.check(len(attempts) == len(server.requests) == len(server.plan))
    return dict(
        status=status,
        publicAnswer=answer,
        trace=trace,
        manual=False,
        posts=attempts,
        firstTextMs=first,
        elapsedMs=round((time.monotonic() - start) * 1000),
    )
