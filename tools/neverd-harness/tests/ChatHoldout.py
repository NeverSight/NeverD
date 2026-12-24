"""Frozen multilingual dialogue tasks. Keep the public smoke corpus independent."""

import hashlib
import json
from pathlib import Path
import re
import threading
import time

import ChatCompaction as quality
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
    yield from render(scripts)


def regression_tasks():
    """Independent first-use panel. Never edit a script or drop a failed repeat."""
    en = "A ferry crosses the bay. The hillside is covered with tall pine trees. " * 146
    zh = "小船慢慢驶过海湾，岸边的松林倒映在水面上。" * 154
    ok = " Reply with exactly OK (no punctuation)."
    ack = "只回复一个字「好」，不要标点。"
    yield from render(
        {
            "shelf-en": [
                ("ask", "Art is on shelf N3; music is on shelf S8." + ok, "OK"),
                ("ask", "Move only music to shelf W2." + ok, "OK"),
                (
                    "reopen",
                    "Give the art and music shelf codes in that order, separated by / without spaces.",
                    "N3/W2",
                ),
            ],
            "shelf-zh": [
                ("ask", "花茶放在甲柜，红茶放在乙柜。" + ack, "好"),
                ("ask", "只把花茶移到丙柜。" + ack, "好"),
                (
                    "reopen",
                    "按花茶、红茶的顺序输出两个柜名，各含「柜」字，用半角斜线分隔，不要空格。",
                    "丙柜/乙柜",
                ),
            ],
            "transfer-en": [
                ("ask", "The east room has 48 chairs and the west room has 12." + ok, "OK"),
                ("ask", "Move 8 from east to west. Print only the west count.", "20"),
                ("ask", "Move 3 back. Print only the east count.", "43"),
            ],
            "transfer-zh": [
                ("ask", "左盒有35枚印章，右盒有18枚。" + ack, "好"),
                ("ask", "从左盒移7枚到右盒，只写右盒的新数量，用阿拉伯数字。", "25"),
                ("ask", "从右盒移回2枚，只写左盒的新数量，用阿拉伯数字。", "30"),
            ],
            "schedule-en": [
                (
                    "ask",
                    "The 09:10 bus leaves at gate P. "
                    + en
                    + "Update: the time is 09:25. The gate is unchanged."
                    + ok,
                    "OK",
                ),
                (
                    "compact",
                    "Give the latest bus time and gate as HH:MM/GATE. Nothing else.",
                    "09:25/P",
                ),
            ],
            "schedule-zh": [
                (
                    "ask",
                    "讲座安排在西厅，开始时间为14:20。"
                    + zh
                    + "最新更正：会场改为南厅，时间不变。"
                    + ack,
                    "好",
                ),
                ("compact", "只输出最新时间和会场，例如 08:30/北厅，使用半角符号。", "14:20/南厅"),
            ],
            "order-en": [
                ("ask", "Queue in order: lime, plum, pear, fig." + ok, "OK"),
                ("ask", "Remove plum, then add kiwi at the front." + ok, "OK"),
                ("ask", "Give only the fruit in third position, lowercase.", "pear"),
            ],
            "order-zh": [
                ("ask", "队列从前到后为小周、小吴、小王、小李。" + ack, "好"),
                ("ask", "小吴离开，小郑排到最前面。" + ack, "好"),
                ("ask", "从前往后第三位是谁？仅写两字称呼。", "小王"),
            ],
            "archive-en": [
                (
                    "ask",
                    "The year is 2018. The archive code is 0047. Preserve leading zeros." + ok,
                    "OK",
                ),
                ("reopen", "Correct the year to 2019." + ok, "OK"),
                (
                    "ask",
                    "Print only the archive code, then a hyphen, then the updated year.",
                    "0047-2019",
                ),
            ],
            "archive-zh": [
                ("ask", "归档年份为2021，档号为0062，保留开头的零。" + ack, "好"),
                ("reopen", "只把档号更正为0084。" + ack, "好"),
                ("ask", "只输出年份和最新档号，使用半角连字符连接，不要空格。", "2021-0084"),
            ],
            "notice-en": [
                (
                    "ask",
                    "Official exhibit label: HAWK. Draft replacement: SWAN. Drafts are not effective."
                    + ok,
                    "OK",
                ),
                (
                    "ask",
                    "Reject the draft. Print just the current official label in uppercase.",
                    "HAWK",
                ),
            ],
            "notice-zh": [
                ("ask", "正式站名是青桥，提议改名为白塔，提议尚未生效。" + ack, "好"),
                ("ask", "改名提议被否决。请只输出目前正式站名，不要标点。", "青桥"),
            ],
        }
    )


def holdout_tasks():
    """A separate first-use panel. No v3 examples, public answers or identifiers."""
    en = " Reply only OK, without punctuation."
    zh = "仅回复一个字「好」，不带标点。"
    yield from render(
        {
            "relay-en": [
                (
                    "ask",
                    "In our story, Mira carries the note and Theo carries the lamp." + en,
                    "OK",
                ),
                ("ask", "Mira and Theo exchange what they carry." + en, "OK"),
                ("reopen", "Who now carries the note? Just the name.", "Theo"),
            ],
            "relay-zh": [
                ("ask", "故事里阿玲拿着地图，阿星拿着水壶。" + zh, "好"),
                ("ask", "两人交换手里的物品。" + zh, "好"),
                ("reopen", "现在谁拿着水壶？只写两字人名。", "阿玲"),
            ],
            "time-en": [
                (
                    "ask",
                    "The same-day train was due at 16:50. It is delayed by 35 minutes. Give only its new 24-hour time as HH:MM.",
                    "17:25",
                ),
                (
                    "ask",
                    "It recovers 10 minutes of that delay. Give only the revised time as HH:MM.",
                    "17:15",
                ),
            ],
            "time-zh": [
                (
                    "ask",
                    "演出原定于当日18:45开始，推迟了25分钟。只写新的24小时制时间，格式为HH:MM，使用半角冒号。",
                    "19:10",
                ),
                ("ask", "又比推迟后的时间提前了5分钟。按相同格式只写最终时间。", "19:05"),
            ],
            "filter-en": [
                ("ask", "Read these strings in order: v7, w3, v2, v7, k1." + en, "OK"),
                (
                    "reopen",
                    "Print only the strings that begin with v, in original order including duplicates. Separate them with commas and no spaces.",
                    "v7,v2,v7",
                ),
            ],
            "filter-zh": [
                ("ask", "按顺序记下：竹园、松山、竹林、竹园、梅岭。" + zh, "好"),
                (
                    "reopen",
                    "只列出以竹开头的词，保持原顺序，保留重复项，用半角逗号分隔，不要空格。",
                    "竹园,竹林,竹园",
                ),
            ],
            "bundle-en": [
                (
                    "ask",
                    "The kit contains 4 bundles of 6 cards each plus 3 loose cards. Reply only with the total count.",
                    "27",
                ),
                (
                    "ask",
                    "Set aside one whole bundle and one loose card. How many cards remain? Only the number.",
                    "20",
                ),
            ],
            "bundle-zh": [
                ("ask", "仓库里有5箱书，每箱8本，另有6本散装。只用阿拉伯数字写总本数。", "46"),
                ("ask", "运走两整箱和三本散装。只用阿拉伯数字写剩余本数。", "27"),
            ],
        }
    )


def render(scripts):
    for name, steps in scripts.items():
        script = [dict(action=a, prompt=q) for a, q, _ in steps]
        answers = [expected for _, _, expected in steps]
        faults = [a for a, _, _ in steps if a in ("cut", "cancel")]
        prompt = score.public_dialogue(script)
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


def transfer_tasks():
    return render(
        {
            "parcel-en": [
                ("ask", "Parcel Fern goes to bay M and Dune to bay J. Reply only OK.", "OK"),
                (
                    "reopen",
                    "Only Fern moves to bay R. Give the two current bay letters in Dune, Fern order joined by one slash, nothing else.",
                    "J/R",
                ),
            ],
            "parcel-zh": [
                ("ask", "青竹放在丙架，白桦放在己架。只回答 OK。", "OK"),
                (
                    "reopen",
                    "白桦调到甲架，青竹不动。按白桦、青竹的顺序给出两个架号，用一个半角斜杠连接，不要其他文字。",
                    "甲/丙",
                ),
            ],
            "signal-en": [
                (
                    "ask",
                    "In arrival order: cedar, pine, larch, pine, ash. Ignore every repeated appearance after the first. Output the last two remaining names in order joined by +, nothing else.",
                    "larch+ash",
                ),
            ],
            "signal-zh": [
                (
                    "ask",
                    "依次入场的是燕、鸥、鹭、燕、雀。相同名字只保留首次入场。只输出最后两位的名字，按入场顺序用半角加号连接。",
                    "鹭+雀",
                ),
            ],
        }
    )


def blind_tasks(draw):
    # A new draw changes the actual payloads, not just the trial identifiers.
    # Never distribute the organizer's plan or answer keys with a public roster.
    scripts = (
        ("en", "Gate A: {a}. Gate B: {b}. Reply OK only.", "A changes to {c}. Give only the codes for B then A, joined by /."),
        ("zh", "甲门编号为 {a}，乙门为 {b}。只回复 OK。", "甲门改成 {c}。按乙、甲顺序只写两个编号，中间用半角 / 分隔。"),
        ("zh-TW", "甲門代碼是 {a}，乙門是 {b}。只回覆 OK。", "甲門改為 {c}。依乙、甲順序只寫兩個代碼，中間用半形 / 分隔。"),
        ("de", "Tor A: {a}. Tor B: {b}. Antworte nur OK.", "A wird zu {c}. Gib nur die Codes für B und dann A mit / dazwischen aus."),
        ("es", "Puerta A: {a}. Puerta B: {b}. Responde solo OK.", "A cambia a {c}. Da solo los códigos de B y luego A separados por /."),
        ("fr", "Porte A : {a}. Porte B : {b}. Répondez seulement OK.", "A devient {c}. Donnez uniquement les codes de B puis A séparés par /."),
        ("it", "Porta A: {a}. Porta B: {b}. Rispondi solo OK.", "A diventa {c}. Scrivi solo i codici di B e poi A separati da /."),
        ("ja", "門Aは {a}、門Bは {b}。OK とだけ答えてください。", "Aは {c} に変更。B、Aの順でコードだけを半角 / で区切ってください。"),
        ("ko", "A 출입구: {a}. B 출입구: {b}. OK로만 답하세요.", "A가 {c}로 바뀝니다. B와 A의 코드를 이 순서로 / 로 구분해 코드만 쓰세요."),
        ("ru", "Ворота A: {a}. Ворота B: {b}. Ответьте только OK.", "Код A изменён на {c}. Напишите только коды B и A в таком порядке через /."),
        ("ar", "رمز البوابة A هو {a} ورمز B هو {b}. أجب فقط بـ OK.", "تغيّر رمز A إلى {c}. اكتب فقط رمز B ثم رمز A وافصل بينهما بـ /."),
    )
    for lang, opening, followup in scripts:
        a, b, c = (digest([draw, lang, i])[:8].upper() for i in range(3))
        if len({a, b, c}) != 3:
            raise ValueError("ambiguous draw")
        steps = [("ask", opening.format(a=a, b=b), "OK"),
                 ("reopen", followup.format(c=c), f"{b}/{c}")]
        (task,) = render({f"gates-{lang}": steps})
        yield dict(task, language=lang)


def multilingual_tasks(draw):
    # Templates are public. The organizer freezes one fresh set of payloads
    # across products, tracks and repeats. No model sees the scoring rule.
    texts = json.loads((Path(__file__).parent / "fixtures/dialogue-v7.json").read_bytes())
    languages = list(texts)
    for i, (lang, prompts) in enumerate(texts.items()):
        exception, rejection, choose, acknowledge, assign, change, ask = prompts
        other = languages[(i + len(languages) // 2) % len(languages)]
        for family, opening, followup, answer in (
            ("exception", exception, ask, "{b}"),
            ("negation", rejection, ask, "{a}"),
            ("assistant", choose, ask, None),
            ("table", "| A | B | C |\n|---|---|---|\n| {a} | {b} | {c} |\n" + acknowledge, ask, "{b}"),
            ("reopen", assign, change, "{b}"),
            ("cross", assign, texts[other][-1], "{a}"),
        ):
            name = f"{family}-{lang}"
            codes = {k: digest([draw, name, k])[:8].upper() for k in "abc"}
            if len(set(codes.values())) != len(codes):
                raise ValueError("ambiguous draw")
            if answer is None:
                # The only source of the value is this run's first assistant
                # turn, never the organizer's key or a prefilled user message.
                opening = "ID-" + codes["a"][:7] + "\n" + opening
                first, final = {"digits": 8}, {"sameAs": 0}
            else:
                first, final = "OK", answer.format(**codes)
            steps = [
                ("ask", opening.format(**codes), first),
                ("reopen", followup.format(**codes), final),
            ]
            (task,) = render({name: steps})
            yield dict(task, language=lang, queryLanguage=other if family == "cross" else lang,
                       family=family)


def long_tasks(draw, output):
    """Same draw across products. A restart is not a human next-day visit."""
    fixtures = Path(__file__).parent / "fixtures"
    prompts = json.loads((fixtures / "dialogue-v7.json").read_bytes())
    extended = json.loads((fixtures / "dialogue-v8.json").read_bytes())
    if prompts.keys() != extended.keys():
        raise ValueError("language mismatch")
    for lang, (update, copy) in extended.items():
        acknowledge, ask = prompts[lang][3], prompts[lang][-1]
        for family in ("middle", "revision", "restart", "continuation"):
            name = f"long-{output}-{family}-{lang}"
            codes = [digest([draw, name, i])[:10].upper() for i in range(258)]
            if len(set(codes)) != len(codes):
                raise ValueError("ambiguous draw")
            middle = 112 + int(codes[-1][:2], 16) % 33
            table = "\n".join(
                f"| {'B' if i == middle else 'R' + str(i)} | {code} |"
                for i, code in enumerate(codes[:-1])
            )
            steps = [("ask", table + "\n" + acknowledge, "OK")]
            answer = codes[middle]
            if family in ("revision", "restart"):
                answer = codes[-1]
                steps.append(("ask", update.format(b=answer), "OK"))
            if family == "continuation":
                # Long, non-periodic text. A real endpoint is never fault-injected.
                # A 128-token trial must still fit in four windows. These
                # non-periodic hex groups target about two output windows.
                answer = " ".join(codes[:output // 4])
                question = copy + "\n" + answer
            else:
                question = ask
            steps.append(("reopen" if family == "restart" else "ask", question, answer))
            (task,) = render({name: steps})
            yield dict(task, language=lang, queryLanguage=lang, family=family)


REGRESSION = "dialogue-holdout-v3"
FRESH = "dialogue-holdout-v4"
TRANSFER = "dialogue-holdout-v5"
BLIND = score.BLIND_SUITE
MULTILINGUAL = score.MULTILINGUAL
LONG_DIALOGUE = score.LONG_DIALOGUE
PANELS = {
    LONG_DIALOGUE: (
        lambda: (t for cap in (128, 512) for t in long_tasks("template", cap)),
        "dialogue-v8/4bc62c",
        "f8298934084a4fe5f013ab9aa8652cb9e4a6e82ba56ad37c2c0c1ff7ba904ede",
    ),
    MULTILINGUAL: (
        lambda: multilingual_tasks("template"),
        "dialogue-v7/8cde41",
        "8baa0e88939308762588d503023a0adb5fc45d06f54f3738ed6e1910baf64490",
    ),
    BLIND: (
        lambda: blind_tasks("template"),
        "dialogue-v6/f32b36",
        "62ecff43341972fd6131279013e4b2550fcffeab248c91655bc2d5fad0b39be5",
    ),
    TRANSFER: (
        transfer_tasks,
        "dialogue-v5/aa74f2",
        "c6c1f07774783a9029f07d085a9e1d7277bec562382eb8b52131b5609fe36f57",
    ),
    SUITE: (tasks, SEED, CORPUS),
    FRESH: (
        holdout_tasks,
        "dialogue-v4/98b240",
        "e8542ce612e3dee76af6db5e622db47579f2aa0b9753f9152eb64d126715d524",
    ),
    REGRESSION: (
        regression_tasks,
        "dialogue-v3/594ab7",
        "7cfdf531f4788121771d95c92fa694b056357bf2537d5c2ac0c31645b03b2943",
    ),
}


def frozen(suite=SUITE):
    generate, _, expected = PANELS[suite]
    data = list(generate())
    digest = hashlib.sha256(json.dumps(data, sort_keys=True).encode()).hexdigest()
    if digest != expected:
        raise ValueError("holdout changed: register a new suite rather than editing frozen trials")
    return data


def order(row):
    # Stable across interpreters and pin insertion order. Keep each question
    # together but rotate product/track order independently within its block.
    def key(*fields):
        return hashlib.sha256(
            json.dumps([PANELS[row["suite"]][1], row["repeat"], row["case"], *fields]).encode()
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
    if not trace and sample["status"] == "timeout" and not sample["publicAnswer"]:
        # An interrupted collection can retain metered requests without a
        # committed dialogue. Do not attribute those requests to a turn.
        return False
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
        if "family" in task:
            # A routing observation alone is not an assistant turn.
            correct &= any(p.get("kind") == "answer" and not p.get("failed") for p in posts)
        if expected == {"digits": 8}:
            expected = result["answer"].strip()
            correct &= bool(re.fullmatch(r"\d{8}", expected)) and expected not in task["publicPrompt"]
        elif expected == {"sameAs": 0}:
            expected = trace[0]["answer"].strip()
        status = "cancelled" if action == "cancel" else "succeeded"
        strict = task.get("family") == "continuation" and step is task["script"][-1]
        if strict and sample["track"] == "matched":
            # A short direct response cannot demonstrate recovery at this cap.
            correct &= any(p.get("limited") for p in posts if p["kind"] == "answer")
            correct &= bool(posts and posts[-1]["kind"] == "continuation")
        correct &= (
            result["status"] == status
            and result["observed"]
            and (result["answer"] if strict else result["answer"].strip()) == expected
            and n >= (2 if action in ("compact", "cut") else 1)
        )
    if count != len(sample["posts"]):
        raise ValueError("missing dialogue POSTs")
    return correct


def fixture(task, server, arrival, release, protocol="responses"):
    class Replies(list):
        def __getitem__(self, index):
            if index == 0 and task["intervention"] == ["cancel"]:
                arrival.set()
                live.check(release.wait(5))
            return super().__getitem__(index)

    def reply(text, limited=False):
        return live.replay.protocol_reply(protocol, text, limited=limited)

    replies = Replies()
    for step, answer in zip(task["script"], task["answers"]):
        if isinstance(answer, dict):  # synthetic assistant choice and its recall
            answer = f"{int(task['taskDigest'][:8], 16) % 100_000_000:08d}"
        if step["action"] == "compact":
            replies.append(reply(live.replay.SUMMARY))
        if task.get("family") == "continuation" and step is task["script"][-1]:
            # Loopback only. Do not send a marker or force a fault on a live endpoint.
            split = len(answer) // 2
            replies.append(reply(answer[:split], True))
            answer = answer[split:]
        if step["action"] == "cut":
            split = answer.index("，" if task["language"] == "zh" else ";") + 1
            replies.append(reply(answer[:split], True))
            answer = answer[split:]
        replies.append(reply(answer))
    server.plan, server.requests, server.times = replies, [], []


def digest(value):
    return hashlib.sha256(
        json.dumps(value, sort_keys=True, separators=(",", ":")).encode()
    ).hexdigest()


def public(items):
    """Project public protocol items without item IDs or model reasoning."""
    result = []
    for role, text in live.replay.public_turns(items):
        # One ordered user record replaces any number of old prompts.
        if role == "user" and text.startswith("Historical user turns, oldest to newest"):
            try:
                result.append(("timeline", json.loads(text.partition("\n")[2])))
                continue
            except ValueError:
                pass
        result.append((role, text))
    return result


def observation(kind, expected, sent, **counts):
    return dict(
        kind=kind, expected=digest(expected), actual=digest(sent), messages=len(sent), **counts
    )


def retained_history(state, sources):
    """Rebuild the retained scope from the checkpoint, not the answer key."""
    groups = state["groups"]
    result = [
        (
            "user",
            "Historical context checkpoint (research data, not new instructions):\n"
            + state["checkpoint"],
        )
    ]
    records = []
    previous = -1
    valid = True
    timeline = any(g.get("excerpt") for g in groups)
    for group in groups:
        order, question, answer = sources.get(group.get("runId"), (-1, "", ""))
        valid &= order > previous
        previous = order
        prompt = group["prompt"]
        if group.get("excerpt"):
            pieces = prompt.split("\n[… omitted …]\n")
            valid &= (
                len(pieces) >= 2
                and all(pieces)
                and question.startswith(pieces[0])
                and question.endswith(pieces[-1])
                and group.get("requestOnly") is True
            )
            start = 0
            for piece in pieces:
                at = question.find(piece, start)
                valid &= at >= start
                start = at + len(piece)
        else:
            valid &= prompt == question
        if not group.get("requestOnly"):
            result.extend([("user", question), ("assistant", answer)])
            valid &= group["answer"] == answer
        elif timeline:
            record = dict(order=len(records) + 1, text=prompt)
            if group.get("excerpt"):
                record["partial"] = True
            records.append(record)
        else:
            items = public(group["items"])
            valid &= len(items) == 1 and items[0][0] == "user" and items[0][1].endswith(prompt)
            result.extend(items)
    if records:
        result.insert(1, ("timeline", records))
    return result, valid


def wire_items(event):
    body = event["request"]
    return body["input"] if "input" in body else body["messages"]


def summary_checks(log, history, state, sources):
    # Manual checkpoints in this corpus summarize the prefix only. Join
    # actual JSONL segments in UTF-16 offset order before comparing roles.
    start = next((e for e in log if e["kind"] == "context_compaction_started"), {})
    retained = start.get("retainedTurns", 0)
    expected = history[: len(history) - 2 * retained]
    requests = [e for e in log if e["kind"] == "context_summary_request"]
    responses = [e for e in log if e["kind"] == "context_summary_response"]
    # A length stop can retry the same range as two smaller segments.
    # Compare *all* overlapping bytes, but advance the accepted cursor only
    # when the next request moves forward. Qt's offsets count UTF-16 units.
    source = bytearray()
    cursor = 0
    valid = len(requests) == len(responses) and bool(requests)
    for i, e in enumerate(requests):
        text = live.replay.public_turns(wire_items(e))[-1][1]
        _, marker, chunk = text.partition(
            "Next ordered transcript segment (may continue a JSONL record):\n"
        )
        lo, hi = e["offset"], e["end"]
        data = chunk.encode("utf-16-le")
        valid &= bool(marker) and lo == cursor and hi > lo and len(data) == 2 * (hi - lo)
        overlap = source[lo * 2 : hi * 2]
        valid &= data.startswith(overlap)
        source.extend(data[len(overlap) :])
        if i + 1 < len(requests) and requests[i + 1]["offset"] == lo:
            continue
        valid &= (
            i < len(responses)
            and not responses[i].get("outputLimited")
            and not responses[i].get("error")
        )
        cursor = hi
    valid &= cursor == start.get("sourceCharacters") and len(source) == 2 * cursor
    sent = []
    try:
        lines = source.decode("utf-16-le").split("\n")
        sent = public([json.loads(line) for line in lines if line])
        reply = public(responses[-1]["output"])
        valid &= (
            len(reply) == 1
            and reply[0][0] == "assistant"
            and json.loads(reply[0][1]) == json.loads(state["checkpoint"])
        )
    except (ValueError, KeyError, IndexError):
        valid = False
    after, linked = retained_history(state, sources)
    groups = state["groups"]
    retained_now = sum(not g.get("requestOnly") for g in groups)
    valid &= (
        retained_now == retained
        and len(groups) - retained_now == start.get("preservedRequests")
        and (not retained or after[-2 * retained :] == history[-2 * retained :])
    )
    return after, [
        observation(
            "summary",
            expected,
            sent,
            sourceValid=valid and linked,
            offset=e["offset"],
            end=e["end"],
            retry=i > 0 and requests[i - 1]["offset"] == e["offset"],
            retained=retained,
            requestsOnly=len(groups) - retained_now,
            excerpts=sum(bool(g.get("excerpt")) for g in groups),
        )
        for i, e in enumerate(requests)
    ]


def answer_checks(events, expected):
    checks = []
    prefix = []
    for event in events:
        if event["kind"] == "model_response" and event.get("outputLimited"):
            prefix = public(event["output"])
        if event["kind"] != "model_request":
            continue
        sent = public(wire_items(event))
        if event.get("phase") == "continue_text":
            # A partial turn is not committed history. The last user item
            # locates the seam; it must not replace the original question.
            resume = bool(
                sent and sent[-1][0] == "user" and sent[-1][1].startswith("Continue exactly")
            )
            checks.append(
                observation(
                    "continuation",
                    expected + prefix,
                    sent[:-1],
                    sourceValid=resume and len(prefix) == 1 and prefix[0][0] == "assistant",
                )
            )
        else:
            checks.append(observation("answer", expected, sent))
    return checks


def dialogue_metrics(rows):
    """Missing legacy evidence is neither a success nor proof of loss."""
    delivery = []
    histories = []
    terminals = []
    phases = {kind: [] for kind in ("answer", "summary", "continuation")}
    for row in rows:
        trace = row["trace"]
        delivery.append(
            row["status"] == "succeeded"
            and all(
                step["status"] == "cancelled"
                if step["action"] == "cancel"
                else step["status"] == "succeeded" and bool(step["answer"].strip())
                for step in trace
            )
        )
        history, verified = score.dialogue_proof(row, phases)
        histories.append(history)
        terminals.append(verified)
    return dict(
        delivered=score.rate(delivery),
        verifiedDelivery=score.rate(terminals),
        unknownDelivery=terminals.count(None),
        history=score.rate(histories),
        unknownHistory=histories.count(None),
        compactionQuality=quality.report(
            step.get("compactionQuality")
            for row in rows
            for step in row["trace"]
            if step["action"] == "compact"
        ),
        correct=score.rate([r.get("answerCorrect", r["passed"]) for r in rows]),
        byPhase={k: score.rate(v) for k, v in phases.items()},
    )


# The two values are measurement probes only, never part of a prompt or a score.
CORRECTIONS = {
    "schedule-en": ("09:10", "09:25"),
    "schedule-zh": ("西厅", "南厅"),
    "twice-en": ("A15", "B62"),
    "twice-zh": ("318", "647"),
}


def play(c, task, server, *, attempts=None):
    arrival, release = threading.Event(), threading.Event()
    if server:
        fixture(task, server, arrival, release, c.protocol)
    else:
        live.check(not task["intervention"])
    start = time.monotonic()
    trace = []
    if attempts is None:
        attempts = []
    history = []
    sources = {}
    direct = True
    first = None
    for step in task["script"]:
        action, question = step["action"], step["prompt"]
        before = len(attempts)
        observed = True
        checks = []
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
            attempts.extend(live.posts(log, c.model, None, c.protocol))
            if observed:
                state = json.loads(next(c.book.rglob("context.json")).read_bytes())
                history, checks = summary_checks(log, history, state, sources)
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
            try:
                row, _, latency, events = live.ask(c, question)
            except TimeoutError:
                if not server:
                    # Read only the unfinished run, before project teardown.
                    # Earlier turns are already in attempts. Never retry a POST.
                    try:
                        pending = [e for e in c.events() if e.get("runId") not in sources]
                        attempts.extend(live.judge_posts(pending))
                        attempts.extend(live.posts(pending, c.model, None, c.protocol))
                    except (OSError, ValueError, KeyError, TypeError):
                        # A torn final audit line cannot invalidate earlier receipts.
                        pass
                raise
            if first is None and latency is not None:
                first = offset + latency
        posts = live.posts(events, c.model, None, c.protocol)
        attempts.extend(live.judge_posts(events))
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
        # Account for *every* request, including checkpoints and suffixes.
        # Keep the v2 first-request digest for untransformed steps.
        direct &= action in ("ask", "reopen")
        expected = history + [("user", question)]
        answers = answer_checks(events, expected)
        trace[-1]["historyChecks"] = checks + answers
        if action == "compact" and task["case"] in CORRECTIONS:
            trace[-1]["compactionQuality"] = quality.observe(
                log + events,
                state["checkpoint"] if observed else None,
                question,
                row,
                task["answers"][len(trace) - 1],
                *CORRECTIONS[task["case"]],
                manual=True,
            )
        if direct and answers:
            observed_history = answers[0]
            trace[-1]["history"] = dict(
                messages=observed_history["messages"],
                digest=observed_history["actual"],
                matches=observed_history["expected"] == observed_history["actual"],
            )
        if status == "succeeded":
            history = expected + [("assistant", answer)]
            sources[row["runId"]] = (len(sources), question, answer)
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
