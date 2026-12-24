"""Run approved series through the real CLI, local scripts and a loopback provider."""

from hashlib import sha256
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from expert_batch import (
    EXAMPLE,
    contents,
    path_json,
    run,
    run_cases,
    settings,
    setup,
    submit,
    write,
)
from expert_team import chat, last_user, tool_reply


def final_write(**values):
    """One complete tool reply uses all the authorized tokens."""
    reply = submit("complete", **values)
    remaining = 20000 - reply["usage"]["completion_tokens"]
    reply["usage"] = chat(None, tokens=remaining)["usage"]
    return reply


def series_last_request(w, server, width=5):
    """Do not ask the provider to acknowledge a staged proposal."""
    setup(w)
    w.close()
    path = w.book / "series.json"
    manifest = path_json(path)
    write(path, dict(manifest, batches=manifest["batches"][:1]))
    server.respond = lambda body: final_write(field="width", value=width)
    correct = width == 5
    result = run(
        w,
        "series.json",
        "--attempts",
        "2",
        "--expert-tokens",
        "20000",
        code=0 if correct else 1,
    )
    assert len(server.requests) == result["attempts"] == 1
    assert result["tokens"] == 20000
    assert result["accepted"] == correct
    if correct:
        assert result["round"] == 2 and result["passed"] == 1
        assert result["release"] == contents(w)[0]["release"]
    else:
        assert result["status"] == "exhausted"
        assert result["items"][0]["last_failure"]["stage"] == "checker"
        assert not result["releases"] and not (w.book / "delivery").exists()


def series_last_request_rejected(w, server):
    series_last_request(w, server, width=4)


def series(w, server, *, supervisor=()):
    setup(w)
    preview = w.invoke("previewBatch", "series.json")
    assert preview["batches"] == ["first", "second", "fresh"]
    assert preview["count"] == 4
    w.close()
    first = None

    def respond(body):
        nonlocal first
        last = body["messages"][-1]
        if last["role"] == "tool":
            value = json.loads(last["content"])
            if "previous_repair" in value:
                prior = value["previous_repair"]
                assert value["content"] == "{}"  # not an implicit submission
                assert json.loads(prior["content"]) == {"field": "width", "value": 5}
                assert prior["release"] == first["release"]
                assert prior["toolchain_sha256"] == first["toolchain_sha256"]
                assert prior["batch"] == "first"
                return submit("new_separator", field="separator", value="|")
            return chat("Staged.")
        if "00042" in last_user(body):
            assert not (w.book / "delivery/current.json").exists()
            return submit("first_width", field="width", value=5)
        assert "7|2" in last_user(body)
        assert "first_width" in str(body["messages"])
        first, rules, output = contents(w)
        assert path_json(rules / "widths.json")["south"] == 5
        assert (output / "first/inventory/row.csv").is_file()
        return tool_reply(("recall", "read_candidate", {}))

    server.respond = respond
    result = run(
        w,
        "series.json",
        "--attempts",
        "2",
        "--expert-tokens",
        "60000",
        "--repair-reserve-tokens",
        "40000",
        supervisor=supervisor,
    )
    assert result.get("resumptions", 0) == int(bool(supervisor))
    assert result["accepted"] and result["batch_index"] == result["batch_count"] == 3
    assert result["count"] == result["passed"] == result["initial_passed"] == 4
    assert result["attempts"] == 2 and len(server.requests) == 3
    assert len(list(w.book.rglob("subagent-*.json"))) == 1
    assert result["tokens"] == sum(r["tokens"] for r in result["items"])
    a, b, c = result["releases"]
    assert a["release"] == first["release"] == result["series_id"]
    assert [r["batch"] for r in (a, b, c)] == ["first", "second", "fresh"]
    assert a["previous"] == "" and b["previous"] == a["release"]
    assert c["previous"] == b["release"] and c["release"] == result["release"]
    assert a["toolchain_sha256"] != b["toolchain_sha256"] == c["toolchain_sha256"]
    assert [r["count"] for r in (a, b, c)] == [1, 2, 4]
    for step in (a, b, c):
        receipt = path_json(
            Path(result["report"]).parents[1] / step["release"] / "batch.json"
        )
        assert receipt["accepted"] and receipt["release"] == step["release"]
        assert receipt["toolchain_sha256"] == step["toolchain_sha256"]
        assert receipt["revision"] == result["revision"]
        assert all(row["checks"] == {"files": 2} for row in receipt["items"])
        if step == b:
            assert receipt["base_sha256"] == a["toolchain_sha256"]
            carry = receipt["items"][1]["previous_repair"]
            assert carry["release"] == a["release"] and carry["read"]
            assert carry["job_id"] == receipt["items"][0]["job_id"]
            assert "content" not in carry
    live, rules, output = contents(w)
    assert live["release"] == c["release"] and live["files"] == 8
    assert {str(p.relative_to(output).as_posix()) for p in output.rglob("row.csv")} == {
        "first/inventory/row.csv",
        "second/inventory/row.csv",
        "fresh/new-south/row.csv",
        "fresh/new-west/row.csv",
    }
    rolled = run(w, "series.json", "--rollback-release", c["release"])
    assert rolled["release"] == b["release"] == contents(w)[0]["release"]
    assert len(server.requests) == 3


def series_supervised(w, server):
    series(w, server, supervisor=(sys.executable, "-IB", EXAMPLE / "restart_series.py"))


def series_interleaved(w, server):
    """An intervening expert's publication is the new base, not my last fix."""
    setup(w)
    w.close()
    path = w.book / "series.json"
    spec = path_json(path)
    first, middle, last = spec["batches"]
    middle["items"][0].update(id="split", expert="delimiter")
    last["items"] = [dict(first["items"][0], input="inputs/north.json")]
    north = w.book / "inputs/north.json"
    write(north, dict(path_json(north), code="0009"))
    write(path, spec)

    def respond(body):
        last_message = body["messages"][-1]
        if last_message["role"] == "tool":
            prior = json.loads(last_message["content"]).get("previous_repair")
            if prior:
                assert prior["batch"] == "first"
                assert json.loads(prior["content"]) == {"field": "width", "value": 5}
                return submit("north_width", field="width", value=4)
            return chat("Staged.")
        prompt = last_user(body)
        if "00042" in prompt:
            return submit("south_width", field="width", value=5)
        if "7|2" in prompt:
            assert "south_width" not in str(body["messages"])
            return submit("west_split", field="separator", value="|")
        assert "0009" in prompt
        assert "south_width" in str(body["messages"])
        assert "west_split" not in str(body["messages"])
        return tool_reply(("recall", "read_candidate", {}))

    server.respond = respond
    result = run(w, "series.json", "--attempts", "2", "--expert-tokens", "60000")
    assert result["accepted"] and result["attempts"] == 3
    a, b, c = result["releases"]
    assert result["base_sha256"] == b["toolchain_sha256"] != a["toolchain_sha256"]
    assert c["previous"] == b["release"]
    old, peer, new = result["items"]
    assert "previous_repair" not in peer
    prior = new["previous_repair"]
    assert prior["read"] and prior["job_id"] == old["job_id"]
    assert prior["release"] == a["release"]
    assert prior["toolchain_sha256"] == a["toolchain_sha256"]


def series_replay(w, server, *, restart=False):
    """A new rule breaks the old row and also fails a late, exact check."""
    setup(w)
    w.close()
    path = w.book / "series.json"
    spec = path_json(path)
    first, second = spec["batches"][:2]
    for group in (first, second):
        group["items"][0]["replay_checks"] = {"exact": 1}
    write(path, dict(spec, batches=[first, second]))
    west = w.book / "inputs/west.json"
    write(west, dict(path_json(west), code="00007"))
    checker = w.book / "accept.py"
    checker.write_text(
        """import json, sys
from pathlib import Path
source, out = map(Path, sys.argv[1:3])
if sys.argv[3:] == ["--replay"]:
    row = json.loads(source.read_text())
    if (out / "row.csv").read_text().splitlines()[1].split(",")[0] != row["code"]:
        sys.exit("Wrong width at " + row["source"])
    print(json.dumps({"exact": 1}))
else:
    print(json.dumps({"files": len(list(out.iterdir()))}))
""",
        encoding="utf-8",
    )
    updater = w.book / "update.py"
    updater.write_text(
        updater.read_text(encoding="utf-8").replace(
            'rules["separator"][site] = value',
            'rules["separator"][site] = value\n        rules["width"]["south"] = 2',
        ),
        encoding="utf-8",
    )
    prompts = []
    # A large published proposal is identified by its exact digest. Never
    # splice a truncated JSON prefix into a later read_candidate result.
    initial = json.dumps({"field": "width", "value": 5}) + " " * 4096

    def respond(body):
        last = body["messages"][-1]
        if last["role"] == "tool":
            prior = json.loads(last["content"]).get("previous_repair")
            if prior:
                assert prior["truncated"] and "content" not in prior
                assert prior["candidate_sha256"] == sha256(initial.encode()).hexdigest()
                return submit("delimiter", field="separator", value="|")
            return chat("Staged.")
        prompt = last_user(body)
        prompts.append(prompt)
        if len(prompts) == 1:
            assert "Wrong width at south" in prompt
            return tool_reply(("initial", "write_candidate", dict(content=initial)))
        assert "initial" in str(body["messages"])
        # An individually valid submission may not become the next base.
        _, rules, out = contents(w)
        assert not (out / "second").exists()
        assert path_json(rules / "widths.json")["south"] == 5
        if len(prompts) == 2:
            assert "Split error at west" in prompt
            return tool_reply(("recall", "read_candidate", {}))
        site = "south" if len(prompts) == 3 else "west"
        assert f"Wrong width at {site}" in prompt and "replay" in prompt
        assert "prior_job_id" in prompt
        return submit("correct_" + site, field="width", value=5)

    server.respond = respond
    limits = ("--attempts", "4", "--expert-tokens", "90000")
    if restart:
        result = resume_replays(w, server, limits)
    else:
        result = run(w, "series.json", *limits)
    assert result["accepted"] and len(prompts) == result["attempts"] == 4
    assert result["round"] == 4 and len(result["releases"]) == 2
    assert len(list(w.book.rglob("subagent-*.json"))) == 1
    assert result["items"][1]["previous_repair"]["read"]
    root = Path(result["report"]).parent
    # Both inputs of the same expert failed together. Repair the first
    # once, replay all, and only then dispatch any remaining failure.
    scan = path_json(root / "scan-2.json")
    assert scan["failed"] == 2 and scan["passed"] == 0
    assert path_json(root / "scan-3.json")["failed"] == 1
    for i, site in enumerate(("west", "south", "west"), 1):
        (fix,) = path_json(root / f"fixes-{i}.json")["fixes"]
        assert Path(fix["input"]).stem == site
    for row in result["items"]:
        assert row["attempts"] == 2 and row["replay_checks"] == {"exact": 1}
    assert contents(w)[0]["previous"] == result["series_id"]


def resume_replays(w, server, limits):
    """Each run() is a different process, not another turn of the original one."""
    args = ()
    previous = []
    for index in range(1, 4):
        offset = len(server.requests)
        result = run(w, "series.json", *limits, *args, "--pause-before-repair", code=3)
        assert not result["accepted"] and not result["active"]
        assert result["status"] == "paused" and result["attempts"] == index
        assert result["round"] == index and result["batch_index"] == 2
        assert contents(w)[0]["release"] == result["series_id"]
        if index > 1:
            assert result["batch_id"] == batch and result["tokens"] > tokens
            assert server.requests[offset]["messages"][1:-1] == previous
        batch, tokens = result["batch_id"], result["tokens"]
        (transcript,) = w.book.rglob("subagent-*.json")
        previous = [m for g in path_json(transcript)["groups"] for m in g["items"]]
        calls = [c["id"] for m in previous for c in m.get("tool_calls", [])]
        assert calls == [m["tool_call_id"] for m in previous if m["role"] == "tool"]
        expected = ["initial", "recall", "delimiter", "correct_south"]
        assert calls == expected[: (1, 3, 4)[index - 1]]
        args = ("--resume-series", result["resume_sha256"])
    offset = len(server.requests)
    final = run(w, "series.json", *limits, *args)
    assert server.requests[offset]["messages"][1:-1] == previous
    assert final["batch_id"] == batch and final["tokens"] > tokens
    assert final["resumptions"] == 3
    assert not run(w, "series.json", *limits, *args, code=1)
    return final


def series_restarted(w, server):
    series_replay(w, server, restart=True)


def series_checkpoint_identity(w, server):
    setup(w)
    profile = dict(w.state["modelSettings"])
    w.close()
    limits = ("--attempts", "2", "--expert-tokens", "40000")
    server.respond = lambda _: submit("rule1", field="width", value=5)
    first = run(w, "series.json", *limits, "--pause-before-repair", code=3)
    assert first["attempts"] == 1 and len(server.requests) == 1
    token = first["resume_sha256"]
    folder = Path(first["report"]).parent / "round-1"
    checkpoint = folder / "resume.json"
    assert sha256(checkpoint.read_bytes()).hexdigest() == token
    pointer = w.book / "delivery/current.json"
    original = pointer.read_bytes()
    (thread,) = w.book.rglob("subagent-*.json")

    def denied(key=token, budget=limits):
        assert not run(w, "series.json", *budget, "--resume-series", key, code=1)
        assert len(server.requests) == 1 and pointer.read_bytes() == original

    denied("0" * 64)
    denied(budget=("--attempts", "3", "--expert-tokens", "40000"))
    for path in (
        thread,
        checkpoint,
        w.book / "inputs/next-west.json",
        w.book / "accept.py",
        folder / "toolchain/widths.json",
    ):
        data = path.read_bytes()
        try:
            path.write_bytes(data + b" ")
            denied()
        finally:
            path.write_bytes(data)

    def use(settings):
        w.open()
        assert w.invoke("openProject", str(w.book))
        assert w.invoke("updateModelSettings", settings, "", False, "")
        w.close()

    # Changing just the route would normally project old calls to public
    # text. A resumed series may not silently fall back to that projection.
    use(dict(profile, url=profile["url"].replace("127.0.0.1", "localhost")))
    denied()
    use(profile)
    server.respond = lambda _: submit("rule2", field="separator", value="|")
    done = run(w, "series.json", *limits, "--resume-series", token)
    assert done["accepted"] and done["series_id"] == first["series_id"]
    assert done["resumptions"] == 1 and len(done["releases"]) == 3
    assert done["attempts"] == 2 and len(server.requests) == 2
    assert not checkpoint.exists() and (folder / "resume.consumed.json").exists()


def series_cutoff(w, server):
    """A reply limit is not permission to use a previously written candidate."""
    setup(w)
    w.close()
    path = w.book / "series.json"
    spec = path_json(path)
    write(path, dict(spec, batches=spec["batches"][:1]))
    calls = []

    def respond(body):
        calls.append(body)
        assert not (w.book / "delivery/current.json").exists()
        if len(calls) == 1:
            # A mixed tool turn is not a final submission.
            proposal = json.dumps(dict(field="width", value=5))
            return tool_reply(
                ("before_cutoff", "write_candidate", dict(content=proposal)),
                ("inspect", "read_candidate", {}),
            )
        if len(calls) in (2, 3):
            # Includes the loop's normal shorter-reply request.
            return chat("unfinished draft", "length")
        if len(calls) == 4:
            assert "output limit" in last_user(body)
            assert "unfinished draft" not in str(body["messages"])
            return chat("Staged.")
        if len(calls) == 5:
            assert "missing_candidate" in last_user(body)
            return submit("replacement", field="width", value=5)
        return chat("Staged.")

    server.respond = respond
    result = run(
        w,
        "series.json",
        "--attempts",
        "3",
        "--expert-tokens",
        "60000",
        "--repair-reserve-tokens",
        "24000",
    )
    assert result["accepted"] and result["attempts"] == 3 and len(calls) == 5
    (row,) = result["items"]
    assert row["output_cutoffs"] == 1 and not row.get("reserve_released")
    assert row["tokens"] == result["tokens"] and row["tokens"] >= 5 * 112
    assert len(list(w.book.rglob("subagent-*.json"))) == 1


def series_first_cutoff(w, server):
    """No tools or answer made it through the first attempt."""
    setup(w)
    w.close()

    def respond(body):
        if len(server.requests) <= 2:
            return chat("unfinished draft", "length")
        assert "unfinished draft" not in str(body["messages"])
        assert "output limit" in last_user(body)
        return chat("No proposal.")

    server.respond = respond
    result = run(
        w,
        "series.json",
        "--attempts",
        "2",
        "--expert-tokens",
        "60000",
        "--repair-reserve-tokens",
        "24000",
        code=1,
    )
    assert result["status"] == "exhausted" and len(server.requests) == 3, result
    assert result["attempts"] == 2 and "inventory" in result["issue"]
    (row,) = result["items"]
    assert row["output_cutoffs"] == 1 and not row.get("reserve_released")
    assert row["last_failure"]["missing_candidate"]
    assert not result["releases"] and not (w.book / "delivery/current.json").exists()


def series_exhausted(w, server, attempts=1, budget=36000):
    setup(w)
    w.close()
    server.respond = lambda b: final_write(field="width", value=5)
    result = run(
        w,
        "series.json",
        "--attempts",
        str(attempts),
        "--expert-tokens",
        str(budget),
        code=1,
    )
    assert not result["accepted"] and result["status"] == "exhausted"
    assert result["tokens"] == 20000 and "inventory" in result["issue"]
    assert result["batch_index"] == 2 and len(server.requests) == 1
    assert result["attempts"] == 1 and len(result["releases"]) == 1
    assert contents(w)[0]["release"] == result["series_id"]
    assert len(list((w.book / "delivery/releases").iterdir())) == 1
    assert not result.get("release")


def series_token_limit(w, server):
    # There are still two attempts; the first correction used every token.
    series_exhausted(w, server, attempts=3, budget=20000)


def series_invalid(w, server):
    setup(w)
    name = "series.json"
    path = w.book / name
    doc = path_json(path)
    spec = settings(w, name)
    for wrong in (dict(attempts=0), dict(tokenBudget=0)):
        assert not w.invoke("startBatch", False, dict(spec, **wrong))
    first, second, last = doc["batches"]
    item = second["items"][0]
    for bad in (
        dict(version=1),
        dict(items=[item]),
        dict(batches=[]),
        dict(batches=[first, first]),
        dict(batches=[first, dict(last, extra=True)]),
        dict(batches=[first, dict(second, items=[])]),
        dict(batches=[first, dict(second, id="../bad")]),
    ):
        write(path, dict(doc, **bad))
        assert not w.invoke("previewBatch", name), bad
    for wrong in (
        dict(expert="other"),
        dict(id="other"),
        dict(input="../outside"),
        dict(input="delivery"),
        dict(checks={}),
    ):
        bad = dict(second, items=[dict(item, **wrong)])
        write(path, dict(doc, batches=[first, bad]))
        assert not w.invoke("previewBatch", name), wrong
    write(path, dict(doc, batches=[first, last]))
    assert not w.invoke("startBatch", False, spec)
    assert not server.requests and not (w.book / "delivery").exists()


def series_missing_expert(w, server):
    """Never replace a lost transcript with a new worker of the same name."""
    setup(w)
    w.close()
    with (w.book / "accept.py").open("a", encoding="utf-8") as checker:
        checker.write(
            """
project = Path(__file__).parent
if (project / "delivery/current.json").exists() and row["source"] == "south":
    (saved,) = project.rglob("subagent-*.json")
    saved.rename(saved.with_suffix(".lost"))
"""
        )
    server.respond = lambda b: (
        chat("Staged.")
        if b["messages"][-1]["role"] == "tool"
        else submit("first", field="width", value=5)
    )
    failed = run(
        w, "series.json", "--attempts", "2", "--expert-tokens", "32000", code=1
    )
    assert failed["status"] == "blocked" and "transcript" in failed["issue"]
    assert failed["batch_index"] == 2 and len(server.requests) == 1
    assert contents(w)[0]["release"] == failed["series_id"]


def series_changed_input(w, server):
    setup(w)
    w.close()

    def respond(body):
        if body["messages"][-1]["role"] == "tool":
            return chat("Staged.")
        (w.book / "inputs/west.json").write_text("{}")
        return submit("first", field="width", value=5)

    server.respond = respond
    failed = run(
        w, "series.json", "--attempts", "2", "--expert-tokens", "32000", code=1
    )
    assert failed["status"] == "blocked" and "input changed" in failed["issue"]
    assert failed["batch_index"] == 2 and len(server.requests) == 1
    assert contents(w)[0]["release"] == failed["series_id"]


if __name__ == "__main__":
    run_cases(
        (
            series_last_request,
            series_last_request_rejected,
            series,
            series_supervised,
            series_interleaved,
            series_replay,
            series_restarted,
            series_checkpoint_identity,
            series_cutoff,
            series_first_cutoff,
            series_invalid,
            series_exhausted,
            series_token_limit,
            series_missing_expert,
            series_changed_input,
        )
    )
