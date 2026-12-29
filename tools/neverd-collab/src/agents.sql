-- Existing channel messages remain passive. No body, mention or manual reply
-- becomes an agent event when upgrading a v1 board.
BEGIN IMMEDIATE;
ALTER TABLE messages ADD COLUMN dispatch TEXT NOT NULL DEFAULT ''
    CHECK(dispatch IN ('','task','handoff','result'));
ALTER TABLE messages ADD COLUMN recipient TEXT NOT NULL DEFAULT '';
ALTER TABLE messages ADD COLUMN claimed INTEGER NOT NULL DEFAULT 0;
CREATE INDEX inbox ON messages(channel,recipient,sender,seq)
    WHERE dispatch<>'' AND claimed=0;
CREATE UNIQUE INDEX successor ON messages(reply_to)
    WHERE dispatch<>'' AND reply_to<>0;

-- A claim changes recovery state even when there has been no new post.
ALTER TABLE board ADD COLUMN generation INTEGER NOT NULL DEFAULT 0;
UPDATE board SET generation=(SELECT coalesce(max(id),0) FROM messages);
CREATE TRIGGER posted AFTER INSERT ON messages
    BEGIN UPDATE board SET generation=generation+1; END;
CREATE TRIGGER claimed AFTER UPDATE OF claimed ON messages
    BEGIN UPDATE board SET generation=generation+1; END;
PRAGMA user_version=2;
COMMIT;
