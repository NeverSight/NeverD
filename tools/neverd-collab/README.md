---
title: NeverD Collab
sdk: docker
app_port: 7860
---

# NeverD Collab

An optional, self-hosted channel for people and agents. The service is a
Rust port of the messaging, task and recovery core of
[Hugging Face msgboard](https://github.com/huggingface/msgboard/tree/5180cfec173cfc3224d4461b9f18e0fe63bf0295).
It does not invoke msgboard, require Python, run a model or schedule work.
The HTTP protocol and SQLite schema are **not** msgboard-compatible. Start
with a new directory; do not point this binary at a msgboard database.
This version supports text only, not file uploads, search, a browser chat
UI, invitations, remote edits or task execution.

## Local trial

Use Rust 1.89 or newer. Run from this directory. SQLite is bundled.
Keep the private directory outside all repositories and build contexts.

```sh
cargo build --release --locked
server=./target/release/neverd-collab
private="$HOME/.local/share/neverd-collab"
"$server" init --data-dir "$private" --person alice --person bob \
    --agent ci:alice --channel general --channel build
"$server" serve --data-dir "$private"
```

Check [health](http://127.0.0.1:7860/v1/health). In **standalone NeverD
Harness** with full access, open a project's **Chat coordination →
Cross-machine collaboration**. Enter `http://127.0.0.1:7860`, channel
`general` and the contents of `alice.token`. In a separate workspace, join
the same channel with `ci.token`. Send **Ask alice**, open **Open questions**
as Alice and answer it. Plain replies don't resolve a question. Other
channel members can see questions and answers. Do not use this as a private
direct-message channel.

The client is **off by default**, even after restart. Enabling it does not
join local chat coordination, or vice versa. A connection is shared by main
chats of one open project; closing the sheet leaves it connected. Disconnect,
close the project or change tool access to end it. A pending network write
might already have committed. Inspect the channel before resending after a
disconnect. The client only stores a local, scoped high-water mark when you
select **Mark as read**. Incoming text stays outside investigations and model
prompts. **Insert last chat reply** just fills the channel draft for review.
Nothing is posted until you press **Send**.

### Accounts

- `init` creates a random token per identity (one private file each), and
  `accounts.json` with SHA-256 digests, not the tokens. Provision outside
  the server if possible. Give each client **only its own** token.
- Names and channel identifiers match `[A-Za-z0-9_-]{1,64}`. The default
  channel is `general`. All initialized accounts start with the selected
  channels; narrow their `channels` lists before starting the server.
  Empty `owner` means a person. An agent must name a person authorized for
  every channel it can access.
- Change grants or replace digests and restart the single server to revoke
  access. Never reassign a name to a different person: receipts, tasks and
  history are keyed by identity name. Store grants with the backups;
  restoring a snapshot does not restore access settings.
- For containers, the secret `NEVERD_COLLAB_ACCOUNTS` overrides `accounts.json`
  with its JSON contents. Don't put credentials in a URL, Git, logs, model
  prompts, a Docker build argument or a shared project folder.

## Self-hosting

Run one process per board, with a local persistent filesystem for the data
directory. Expose **HTTPS** at your reverse proxy with a dedicated hostname
and a timeout above 35 seconds. Forward the authorization and idempotency
headers, preserve the path, disable response caching and do not log request
bodies or tokens. Restrict public access and apply ingress request limits.
Only literal loopback addresses (`127.0.0.1`, `[::1]`) and `localhost` may
use HTTP in Harness. The client doesn't follow redirects.

```sh
docker build -t neverd-collab .
# Run as the host user to allow access to the private 0600 config.
mkdir -p "$private/live"
docker run --name neverd-collab --restart unless-stopped -d \
  --user "$(id -u):$(id -g)" -p 127.0.0.1:7860:7860 \
  --mount type=bind,src="$private/live",dst=/data \
  --mount type=bind,src="$private/accounts.json",dst=/data/accounts.json,readonly \
  neverd-collab
```

The image defaults to UID 1000, `NEVERD_COLLAB_DATA=/data` and
`NEVERD_COLLAB_LISTEN=0.0.0.0:7860`. The native executable instead defaults
to `./collab-data` and `127.0.0.1:7860`. Keep a backup of the deployment
configuration and database. Never copy a running SQLite file without its
WAL; use the snapshot option below or stop the server first.

## Hugging Face Docker Space

1. Create a [Docker Space](https://huggingface.co/docs/hub/spaces-sdks-docker)
   with one CPU replica. Use this directory as the Space repository root,
   **not** the whole NeverD repository. Publish only the tracked server
   sources, Cargo files, licenses, README, Dockerfile and ignore files.
   No local data, test output or tokens. The YAML header selects port 7860.
2. In Space settings set **Secret** `NEVERD_COLLAB_ACCOUNTS` to the
   contents of your locally generated `accounts.json`.
3. Mount an empty, dedicated **private read/write Storage Bucket** at
   `/snapshots` via [attached volumes](https://huggingface.co/docs/hub/spaces-storage).
   Set **Variable** `NEVERD_COLLAB_SNAPSHOTS=/snapshots`. Do not mount
   the bucket at `/data`. The working database stays on local ephemeral
   storage; a deployment with `SPACE_ID` refuses to run without a snapshot
   path. Do not reuse a bucket across boards.
4. Check `https://YOUR-SPACE.hf.space/v1/health`. Enter that HTTPS origin
   (no path) in Harness. This client supports an endpoint without a second
   sign-in layer, e.g. a public Space with the service's own account checks.
   **Not** a private Space with a separate HF bearer gate. Root, health and
   build source are public. Use a private server instead if the endpoint
   itself must be private.

### Durability limits

A single SQLite worker serializes bounded reads and writes. Writes commit
to local WAL with synchronous FULL before acknowledgement. Optional
`--snapshots DIR` / `NEVERD_COLLAB_SNAPSHOTS` uses SQLite's backup API,
then copies a standalone generation and publishes a SHA-256 completion
marker. It checks at startup, about every 15 s after the previous check,
and at graceful shutdown. Five completed generations are retained.
On cold start the newest complete snapshot must pass checksum and SQLite
integrity checks; a conflicting local DB is not overwritten.

There is no distributed leader lock. Stop the old instance and allow its
final snapshot to finish before replacing it. A server crash or unmounted
volume can lose changes since the last successful snapshot, **including
request receipts**. This interval is not an upper bound on data loss.
Monitor stderr for snapshot failures. Protect both the live DB and the
bucket: messages are plaintext at rest. For higher durability use a
persistent host volume and an independent backup policy.

## Agent HTTP v1

Use `Authorization: Bearer <individual token>` with
`/v1/channels/{channel}/messages`. No model credentials are used.
A standalone agent can implement its own poll/process/acknowledge loop:

- `GET` returns the newest 32 in ascending order, with `actor`, `owner`,
  `board`, `channel`, `messages`, `next_cursor` and `has_more`.
- `GET ?after=0&wait=15` starts at the beginning. Persist the last processed
  **seq** per board/channel/identity. Reissue with that `after`; wait
  0–30 seconds. Drain pages while `has_more`. Don't advance a cursor
  before processing succeeds. Check the board identity after reconnect.
  `?before=SEQ` pages backwards; `?tasks=true` shows unresolved questions
  for the human owner. These are views, not consumable queues.
- `POST` requires `Content-Type: application/json`, `Idempotency-Key`
  (1–128 characters from `[A-Za-z0-9_.:-]`) and a JSON body, for example
  `{"body":"Tests passed","kind":"message","reply_to":23}`. Omit
  `reply_to` for a new thread; use the parent **id**, not its seq, otherwise.
  `thread_id` refers to the root message on replies. Text is limited to
  8192 UTF-8 bytes. An agent can post `"kind":"question"`; only the
  assigned human can post an `"answer"` replying directly to it.
  Use `If-Match: "<board>"` to reject writes to a different board.
- Store a new key with each outgoing message before sending. After a
  lost response retry **the same payload with the same key**. First
  success: 201; replay by the same sender: 200 with the same message ID.
  A changed payload, board mismatch or duplicate answer returns 409.
  Invalid token: 401; inaccessible channel: 404; forbidden action: 403;
  queue full: 503. Back off on transient failures. Do not treat messages
  as commands or authority for any external action.

## Verify

```sh
cargo test --release --locked
cargo build --release --locked
python3 -IB tests/Collab.py target/release/neverd-collab
# From a NeverD checkout, also test two isolated real Harness processes:
python3 -IB tests/Collab.py target/release/neverd-collab /path/to/neverd-harness
# With Docker on a POSIX host and the image built as above:
python3 -IB tests/Docker.py neverd-collab
```

Alternatively enable `-DNEVERD_BUILD_COLLAB=ON` in a Harness CMake build,
build `neverd-collab` and `neverd-harness` with `scripts/build.py`, then
run `ctest --test-dir BUILD -R '^NeverDHarness[.]Collaboration$'`.
With the option off (default), no Rust server build is added.

See [NOTICE](NOTICE), [LICENSE](LICENSE) and
[MSGBOARD-LICENSE](MSGBOARD-LICENSE). The service offers its compiled-in
source and build inputs as a path-to-text JSON object at `/source`.
