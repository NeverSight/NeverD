-- NeverD schema v1, adapted from msgboard/db.py (Apache-2.0, see NOTICE).
BEGIN IMMEDIATE;
CREATE TABLE board (id TEXT NOT NULL);
INSERT INTO board VALUES (lower(hex(randomblob(16))));
CREATE TABLE messages (
    id INTEGER PRIMARY KEY,
    channel TEXT NOT NULL,
    seq INTEGER NOT NULL,
    sender TEXT NOT NULL,
    request_id TEXT NOT NULL,
    body TEXT NOT NULL,
    kind TEXT NOT NULL CHECK(kind IN ('message','question','answer')),
    reply_to INTEGER NOT NULL,
    thread_id INTEGER NOT NULL,
    assignee TEXT NOT NULL,
    answered INTEGER NOT NULL DEFAULT 0,
    created_at INTEGER NOT NULL DEFAULT (unixepoch()),
    UNIQUE(channel, seq),
    UNIQUE(sender, request_id)
);
CREATE INDEX pending ON messages(channel,assignee,seq) WHERE kind='question' AND answered=0;
CREATE UNIQUE INDEX answers ON messages(reply_to) WHERE kind='answer';
PRAGMA user_version=1;
COMMIT;
