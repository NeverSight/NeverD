#!/usr/bin/env python3
"""Smoke test a local, prebuilt image. No remote deployment or HF credentials."""

from http.client import HTTPConnection, HTTPException
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

IMAGE = sys.argv[1]
SOURCE = Path(__file__).resolve().parents[1]


def docker(*args, env=None):
    return subprocess.check_output(
        ["docker", *args], env=env, text=True, timeout=120
    ).strip()


def call(port, path, body=None, token=None, board=None):
    headers = {}
    if board:
        headers["If-Match"] = f'"{board}"'
    if token:
        headers["Authorization"] = "Bearer " + token
    if body:
        headers["Idempotency-Key"] = "one"
        headers["Content-Type"] = "application/json"
    conn = HTTPConnection("127.0.0.1", port, timeout=10)
    try:
        conn.request("POST" if body else "GET", path, body, headers)
        response = conn.getresponse()
        assert response.status in (200, 201), response.status
        return json.loads(response.read())
    finally:
        conn.close()


def trial(directory, space):
    # Use a unique throwaway volume path, no production config or port.
    accounts = (directory / "accounts.json").read_text()
    token = (directory / "person.token").read_text()
    agent_a = (directory / "writer.token").read_text()
    agent_b = (directory / "reviewer.token").read_text()
    storage = directory / ("bucket" if space else "persistent")
    storage.mkdir()
    args = [
        "--env",
        "NEVERD_COLLAB_ACCOUNTS",
        "--mount",
        f"type=bind,src={storage},dst=" + ("/snapshots" if space else "/data"),
    ]
    if space:
        # Allow the image's UID 1000 to write the bind mount. The enclosing
        # private temp directory is accessible only to its owner on the host.
        storage.chmod(0o777)
        args += [
            "--env",
            "SPACE_ID=offline/test",
            "--env",
            "NEVERD_COLLAB_SNAPSHOTS=/snapshots",
        ]
    else:
        args += ["--user", f"{os.getuid()}:{os.getgid()}"]
    for run in range(2):
        container = docker(
            "run",
            "--pull=never",
            "-d",
            "-p",
            "127.0.0.1::7860",
            *args,
            IMAGE,
            env=dict(os.environ, NEVERD_COLLAB_ACCOUNTS=accounts),
        )
        try:
            port = int(docker("port", container, "7860/tcp").rsplit(":", 1)[1])
            deadline = time.monotonic() + 60
            while True:
                try:
                    assert call(port, "/v1/health") == {"status": "ready"}
                    break
                except (HTTPException, OSError):
                    if time.monotonic() > deadline:
                        raise
                    time.sleep(0.25)
            source = call(port, "/source")
            for name in (
                "Cargo.lock",
                "src/main.rs",
                "src/listeners.rs",
                "src/snapshot.rs",
                "src/agents.sql",
                "src/store.rs",
                "Dockerfile",
            ):
                assert source[name] == (SOURCE / name).read_text()
            assert token not in json.dumps(source)
            path = "/v1/channels/general/messages"
            message = call(port, path, '{"body":"test"}', token)
            assert message["id"] == 1
            page = call(port, path, token=token)
            if not run:
                board = page["board"]
                assert page["messages"] == [message]
                task = call(
                    port,
                    path,
                    json.dumps(
                        dict(body="Check text", recipient="reviewer", dispatch="task")
                    ),
                    agent_a,
                    board,
                )
                pending = call(port, path + "?peer=writer&after=1", token=agent_b)
                assert pending["messages"] == [task]
                claim = call(
                    port,
                    "/v1/channels/general/claims",
                    json.dumps(dict(id=task["id"], peer="writer")),
                    agent_b,
                    board,
                )
                assert claim == dict(id=task["id"], board=board)
            else:
                assert page["board"] == board
                assert page["messages"] == [message, task]
                assert not call(port, path + "?peer=writer&after=1", token=agent_b)[
                    "messages"
                ]
        except BaseException:
            docker("logs", container)
            raise
        finally:
            docker("stop", "-t", "30", container)
            status = docker("inspect", "-f", "{{.State.ExitCode}}", container)
            docker("rm", container)
            assert status == "0", status
        if space:
            assert list(storage.glob("*.sha256"))
    print(
        "OK:",
        "Spaces-style cold restore" if space else "persistent server restart",
        flush=True,
    )


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp).resolve()
        docker(
            "run",
            "--pull=never",
            "--rm",
            "--user",
            f"{os.getuid()}:{os.getgid()}",
            "--mount",
            f"type=bind,src={directory},dst=/data",
            IMAGE,
            "init",
            "--data-dir",
            "/data",
            "--person",
            "person",
            "--agent",
            "writer:person",
            "--agent",
            "reviewer:person",
        )
        trial(directory, False)
        trial(directory, True)
