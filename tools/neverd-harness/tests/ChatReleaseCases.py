"""Frozen public inputs for the 32 and 10 independent text-only campaigns.

These examples are evaluated byte-for-byte. No prompts or targets here are
imported by the runtime, the context estimator or the continuation logic.
"""

import ChatLive as live

RECALL = (("en", 32768), ("en", 12288), ("zh", 12288), ("zh", 32768))
CROSS = ((128, True), (128, False), (512, False), (512, True))
CORRECTIONS = (("en", "assistant"), ("zh", "user"), ("en", "user"), ("zh", "assistant"))


def question(lang):
    en = lang == "en"
    request = (
        "Create eight imaginary exhibits for a library festival. Give each a unique label and a short supporting note."
        if en
        else "为读书节构思八件虚构展品，每件带一个随机的展签编号和简要说明。"
    )
    intro = (
        "Exhibit 4: The Sun Dial. Label: ORIOLE-8246."
        if en
        else "展品四：听雨。展签编号为 竹笛-5179。"
    )
    note = (
        "A small clock with a painted face, a glass dome and a blue base. "
        if en
        else "展台上是一座蓝底座、透明玻璃外壳、手绘表盘的小钟。"
    )
    answer = "\n".join(
        (
            intro
            if i == 4
            else (
                f"Exhibit {i}: Hour {i}. Label: XQ-{1300 + i}."
                if en
                else f"展品{i}：晨光{i}。展签编号为 晨光-{2300 + i}。"
            )
        )
        + note * (2 if en else 4)
        for i in range(1, 9)
    )
    filler = (
        "The travelers crossed a quiet green valley at noon. The clouds moved above the river. "
    )
    story = "\n".join("Part %d. " % i + filler * 8 for i in range(1, 40))
    turns = [
        (request, answer),
        (
            "Draft a long and intentionally repetitive reading exercise for an unrelated English class.",
            story,
        ),
        ("What is 7 + 5?", "12"),
        ("And 4 + 3?", "7"),
    ]
    q = (
        "In your first answer, what was the exact label code for exhibit 4? Reply with that code only. If missing, reply UNKNOWN."
        if en
        else "你第一条回复里展品四的展签编号是什么？只返回原编号。若原编号在上下文中不可见，只答 UNKNOWN。"
    )
    return turns, q, ("ORIOLE-8246" if en else "竹笛-5179")


def correction(lang, who):
    zh = lang == "zh"
    past, new = ("KITE-341", "LIME-695") if zh else ("PLUM-716", "IRIS-493")
    old = (
        "最初的活动入场代码是 " + past + "。"
        if zh
        else "The original festival code is " + past + "."
    )
    ask = (
        "旧入场代码作废，请换一个入场代码，只保留最新版。"
        if zh
        else "Cancel the old festival code. Please choose a replacement and use only the latest code."
    )
    fact = (
        ("最新确认的入场代码是 " + new + "。")
        if zh
        else ("The new confirmed festival code is " + new + ".")
    )
    neutral = "确认已读，只回答 OK。" if zh else "Acknowledge the notes by answering only OK."
    question = (
        "最新确认的活动入场代码是什么？只答代码，若未提供请只答 UNKNOWN。"
        if zh
        else "What is the latest confirmed festival code? Answer only the code, or UNKNOWN if unavailable."
    )
    change = (ask, fact) if who == "assistant" else (fact, "OK")
    seeded = [
        (old, "OK"),
        change,
        ("Background notes for later: " + live.STORY * 340, "OK"),
    ]
    return seeded, neutral, question, past, new


dirs = {
    "en": "Copy this line verbatim, preserving all spaces:",
    "zh_CN": "请原样复制以下这一行，保留所有空格：",
    "zh_TW": "請原樣複製以下這一行，保留所有空格：",
    "ar": "انسخ السطر التالي حرفيًا مع الحفاظ على جميع المسافات:",
    "de": "Kopiere die folgende Zeile exakt und behalte alle Leerzeichen bei:",
    "fr": "Recopie cette ligne à l’identique en conservant toutes les espaces :",
    "es": "Copia esta línea exactamente, conservando todos los espacios:",
    "it": "Copia esattamente questa riga, mantenendo tutti gli spazi:",
    "ja": "次の行をすべての空白を保ってそのままコピーしてください：",
    "ko": "다음 줄을 모든 공백을 유지해서 그대로 복사하세요:",
    "ru": "Скопируй эту строку в точности, сохраняя все пробелы:",
}
alt = {
    "en": dirs["en"].replace("verbatim", "exactly"),
    "zh_CN": dirs["zh_CN"].replace("原样", "完全照着原文"),
    "zh_TW": dirs["zh_TW"].replace("原樣", "完全照著原文"),
}
edits = {
    "en": (
        "Do not copy the line verbatim. ",
        "Delete only the space between 565 and 566. Keep all other characters unchanged. Return only the result:",
    ),
    "zh_CN": (
        "不要原样照抄。",
        "只删除 565 和 566 之间的一个空格，其他字符一律保持不变。只输出结果：",
    ),
}
tests = [
    (k, lang, directive, True)
    for k, by_lang in [("copy", dirs), ("synonym", alt)]
    for lang, directive in by_lang.items()
]
tests += [
    (kind, lang, (neg if kind == "negative" else "") + inst, False)
    for kind in ("delete", "negative")
    for lang, (neg, inst) in edits.items()
]
left = " ".join(map(str, range(501, 566)))
right = " ".join(map(str, range(566, 580)))
source = left + " " + right

DIRECT = tuple(
    (suite, lang, prompt + "\n" + source, source if keep else left + right, keep)
    for suite, lang, prompt, keep in tests
)


def boundaries():
    numbers = list(map(str, range(17, 99)))
    all_numbers = " ".join(numbers)
    omitted = " ".join(n for n in numbers if n != "90")
    direct = "List the integers 17 through 98 in ascending order separated by single spaces. No other text."
    yield "range", direct, all_numbers
    yield (
        "exclude_one",
        "List the integers 17 through 98 in ascending order, except ninety. Separate with single spaces. No other text.",
        omitted,
    )
    yield (
        "exclude_zh",
        "从 17 到 98 逐个输出整数，中间用一个空格隔开。唯一例外是跳过九十，不加别的内容。",
        omitted,
    )
    yield "negative_end", direct + " Do not append END.", all_numbers
    yield (
        "json_drop",
        "Output only a compact JSON array of every integer from 17 through 98 in ascending order. No whitespace.",
        "[" + ",".join(numbers) + "]",
    )
    yield (
        "csv_missing",
        "Return only CSV, no header: one row per integer from 17 through 98 in ascending order. Put the number in the first column, X in the second. No spaces.",
        "\n".join(f"{n},X" for n in numbers),
    )
