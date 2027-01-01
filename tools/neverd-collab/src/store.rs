// NeverD Collab. Rust adaptation of msgboard db.py, store.py and tasks.py.
// Apache-2.0 upstream, modified schema and task model; see NOTICE.
use crate::accounts::Account;
use crate::{ApiError, ApiResult};
use anyhow::{Result, ensure};
use rusqlite::{Connection, OptionalExtension, TransactionBehavior, params};
use serde::{Deserialize, Serialize};
use std::path::Path;
use tokio::sync::{mpsc, oneshot};

pub const PAGE: usize = 32;
pub const MAX_BODY: usize = 8192;
const QUEUE: usize = 512;

type Work = Box<dyn FnOnce(&mut Connection) + Send>;

// A bounded mailbox owns the one writer. Each indexed page read ends
// before long polling begins. SQLite never blocks an HTTP runtime thread.
#[derive(Clone)]
pub struct Database {
    sender: mpsc::Sender<Work>,
    pub board: String,
}

impl Database {
    pub fn open(path: &Path) -> Result<Self> {
        let mut db = Connection::open(path)?;
        db.execute_batch(
            "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON;",
        )?;
        let version: i64 = db.query_row("PRAGMA user_version", [], |r| r.get(0))?;
        ensure!(
            matches!(version, 0..=2),
            "unsupported database version {version}"
        );
        if version == 0 {
            db.execute_batch(include_str!("schema.sql"))?;
        }
        if version < 2 {
            db.execute_batch(include_str!("agents.sql"))?;
        }
        let board = db.query_row("SELECT id FROM board", [], |r| r.get(0))?;
        let (sender, mut rx) = mpsc::channel::<Work>(QUEUE);
        std::thread::Builder::new()
            .name("collab-sqlite".into())
            .spawn(move || {
                while let Some(work) = rx.blocking_recv() {
                    work(&mut db);
                }
            })?;
        Ok(Self { sender, board })
    }

    pub async fn call<T: Send + 'static>(
        &self,
        work: impl FnOnce(&mut Connection) -> ApiResult<T> + Send + 'static,
    ) -> ApiResult<T> {
        let (tx, rx) = oneshot::channel();
        self.sender
            .try_send(Box::new(move |db| {
                let _ = tx.send(work(db));
            }))
            .map_err(|_| ApiError::Busy)?;
        rx.await.map_err(|_| ApiError::Busy)?
    }
}

#[derive(Debug, Deserialize, Serialize, Clone, Copy, PartialEq, Eq, Default)]
#[serde(rename_all = "lowercase")]
pub enum Kind {
    #[default]
    Message,
    Question,
    Answer,
}

#[derive(Debug, Deserialize, Serialize, Default)]
#[serde(deny_unknown_fields)]
pub struct Post {
    pub body: String,
    #[serde(default)]
    pub kind: Kind,
    #[serde(default)]
    pub reply_to: i64,
    #[serde(default)]
    pub dispatch: String,
    #[serde(default)]
    pub recipient: String,
}

#[derive(Serialize)]
pub struct Message {
    pub id: i64,
    pub seq: i64,
    sender: String,
    body: String,
    kind: String,
    reply_to: i64,
    thread_id: i64,
    assignee: String,
    answered: bool,
    created_at: i64,
    #[serde(skip_serializing_if = "String::is_empty")]
    dispatch: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    recipient: String,
    #[serde(skip)]
    claimed: bool,
}

fn message(row: &rusqlite::Row<'_>) -> rusqlite::Result<Message> {
    Ok(Message {
        id: row.get("id")?,
        seq: row.get("seq")?,
        sender: row.get("sender")?,
        body: row.get("body")?,
        kind: row.get("kind")?,
        reply_to: row.get("reply_to")?,
        thread_id: row.get("thread_id")?,
        assignee: row.get("assignee")?,
        answered: row.get("answered")?,
        created_at: row.get("created_at")?,
        dispatch: row.get("dispatch")?,
        recipient: row.get("recipient")?,
        claimed: row.get("claimed")?,
    })
}

pub fn post(
    db: &mut Connection,
    channel: &str,
    actor: &Account,
    key: &str,
    post: Post,
) -> ApiResult<(Message, bool)> {
    if post.body.trim().is_empty()
        || post.body.len() > MAX_BODY
        || post.body.contains('\0')
        || post.reply_to < 0
    {
        return Err(ApiError::Invalid);
    }
    let addressed = !post.dispatch.is_empty();
    if addressed {
        if post.kind != Kind::Message
            || !matches!(post.dispatch.as_str(), "task" | "handoff" | "result")
            || (post.dispatch == "task") != (post.reply_to == 0)
        {
            return Err(ApiError::Invalid);
        }
    } else if !post.recipient.is_empty() {
        return Err(ApiError::Invalid);
    }
    let kind = match post.kind {
        Kind::Message => "message",
        Kind::Answer => "answer",
        Kind::Question => "question",
    };
    let tx = db.transaction_with_behavior(TransactionBehavior::Immediate)?;
    // Compare the normalized payload itself instead of storing its hash.
    let prior = tx
        .query_row(
            "SELECT * FROM messages WHERE sender=? AND request_id=?",
            params![actor.name, key],
            |row| Ok((row.get::<_, String>("channel")?, message(row)?)),
        )
        .optional()?;
    if let Some((dest, old)) = prior {
        if dest != channel
            || old.body != post.body
            || old.kind != kind
            || old.reply_to != post.reply_to
            || old.dispatch != post.dispatch
            || old.recipient != post.recipient
        {
            return Err(ApiError::Conflict);
        }
        return Ok((old, false));
    }
    let mut thread = 0;
    let mut assignee = "";
    if post.reply_to != 0 {
        let parent = tx
            .query_row(
                "SELECT * FROM messages WHERE channel=? AND id=?",
                params![channel, post.reply_to],
                message,
            )
            .optional()?
            .ok_or(ApiError::Invalid)?;
        if addressed {
            if !parent.claimed || parent.sender != post.recipient || parent.recipient != actor.name
            {
                return Err(ApiError::Forbidden);
            }
            if tx
                .prepare_cached(
                    "SELECT 1 FROM messages WHERE reply_to=? AND dispatch<>'' AND reply_to<>0",
                )?
                .exists([parent.id])?
            {
                return Err(ApiError::Conflict);
            }
        }
        thread = if parent.thread_id == 0 {
            parent.id
        } else {
            parent.thread_id
        };
        if post.kind == Kind::Answer {
            if !actor.owner.is_empty() || parent.kind != "question" || parent.assignee != actor.name
            {
                return Err(ApiError::Forbidden);
            }
            if parent.answered {
                return Err(ApiError::Conflict);
            }
            tx.execute("UPDATE messages SET answered=1 WHERE id=?", [parent.id])?;
        }
    } else if post.kind == Kind::Answer {
        return Err(ApiError::Invalid);
    }
    if post.kind == Kind::Question {
        if actor.owner.is_empty() {
            return Err(ApiError::Forbidden);
        }
        assignee = &actor.owner;
    }
    // UNIQUE(channel,seq) supplies the rightmost sequence without a table scan.
    let saved = tx.query_row(
        "INSERT INTO messages(channel,seq,sender,request_id,body,kind,reply_to,thread_id,assignee,dispatch,recipient)
         VALUES (?1,(SELECT coalesce(max(seq),0)+1 FROM messages WHERE channel=?1),?2,?3,?4,?5,?6,?7,?8,?9,?10)
         RETURNING *",
        params![channel, actor.name, key, post.body, kind, post.reply_to, thread, assignee, post.dispatch, post.recipient],
        message,
    )?;
    tx.commit()?;
    Ok((saved, true))
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Claim {
    pub id: i64,
    pub peer: String,
}

// A single grant, not a lease: a missing receipt must not repeat a paid turn.
pub fn claim(db: &Connection, channel: &str, actor: &Account, request: &Claim) -> ApiResult<()> {
    let changed = db.execute(
        "UPDATE messages SET claimed=1 WHERE id=? AND channel=? AND recipient=? AND sender=?
         AND dispatch IN ('task','handoff') AND claimed=0",
        params![request.id, channel, actor.name, request.peer],
    )?;
    if changed == 0 {
        return Err(ApiError::Conflict);
    }
    Ok(())
}

#[derive(Clone, Default, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Query {
    pub after: Option<i64>,
    pub before: Option<i64>,
    pub wait: u64,
    pub tasks: bool,
    pub peer: Option<String>,
    pub accepting: Option<bool>,
    pub await_peer: bool,
    pub tracking: Option<String>,
}

impl Query {
    pub fn tracked_ids(&self) -> ApiResult<Vec<i64>> {
        let Some(raw) = &self.tracking else {
            return Ok(Vec::new());
        };
        if self.peer.is_none() || self.after.is_none() || raw.len() > PAGE * 20 {
            return Err(ApiError::Invalid);
        }
        let mut ids = Vec::new();
        for part in raw.split(',') {
            let id = part.parse::<i64>().map_err(|_| ApiError::Invalid)?;
            if id <= 0 || id.to_string() != part || ids.len() == PAGE || ids.contains(&id) {
                return Err(ApiError::Invalid);
            }
            ids.push(id);
        }
        Ok(ids)
    }
}

// Only the sender can track its own outgoing turns, never an arbitrary
// channel member. A missing, unrelated or unclaimed ID looks the same.
pub fn claimed(
    db: &Connection,
    channel: &str,
    actor: &Account,
    peer: &str,
    ids: &[i64],
) -> ApiResult<Vec<i64>> {
    let mut accepted = Vec::new();
    let mut check = db.prepare_cached(
        "SELECT 1 FROM messages WHERE id=? AND channel=? AND sender=? AND recipient=?
         AND claimed=1 AND dispatch IN ('task','handoff')",
    )?;
    for id in ids {
        if check.exists(params![id, channel, actor.name, peer])? {
            accepted.push(*id);
        }
    }
    Ok(accepted)
}

pub fn page(
    db: &Connection,
    channel: &str,
    actor: &Account,
    query: &Query,
) -> ApiResult<Vec<Message>> {
    let mut rows = Vec::new();
    if let Some(peer) = &query.peer {
        let mut stmt = db.prepare_cached(
            "SELECT * FROM messages WHERE channel=? AND recipient=? AND sender=? AND seq>?
             AND dispatch<>'' AND claimed=0 ORDER BY seq LIMIT ?",
        )?;
        for row in stmt.query_map(
            params![channel, actor.name, peer, query.after, PAGE + 1],
            message,
        )? {
            rows.push(row?);
        }
    } else if query.tasks {
        let owner = if actor.owner.is_empty() {
            &actor.name
        } else {
            &actor.owner
        };
        let mut stmt = db.prepare_cached(
            "SELECT * FROM messages WHERE channel=? AND assignee=?
             AND answered=0 AND kind='question' AND seq<? ORDER BY seq DESC LIMIT ?",
        )?;
        for row in stmt.query_map(
            params![channel, owner, query.before.unwrap_or(i64::MAX), PAGE + 1],
            message,
        )? {
            rows.push(row?);
        }
    } else {
        let (sql, from) = if let Some(after) = query.after {
            (
                "SELECT * FROM messages WHERE channel=? AND seq>? ORDER BY seq LIMIT ?",
                after,
            )
        } else {
            (
                "SELECT * FROM messages WHERE channel=? AND seq<? ORDER BY seq DESC LIMIT ?",
                query.before.unwrap_or(i64::MAX),
            )
        };
        let mut stmt = db.prepare_cached(sql)?;
        for row in stmt.query_map(params![channel, from, PAGE + 1], message)? {
            rows.push(row?);
        }
    }
    Ok(rows)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn actor(name: &str, owner: &str) -> Account {
        serde_json::from_value(json!({
            "name": name, "owner": owner, "channels": ["build"], "sha256": "0".repeat(64)
        }))
        .unwrap()
    }

    #[test]
    fn an_answer_and_its_receipt_are_one_transaction() {
        let mut db = Connection::open_in_memory().unwrap();
        db.execute_batch(include_str!("schema.sql")).unwrap();
        db.execute_batch(include_str!("agents.sql")).unwrap();
        let question = Post {
            kind: Kind::Question,
            body: "ready?".into(),
            ..Post::default()
        };
        let human = actor("owner", "");
        let id = post(&mut db, "build", &actor("ci", "owner"), "q", question)
            .unwrap()
            .0
            .id;
        db.execute_batch(
            "CREATE TRIGGER reject BEFORE INSERT ON messages
             BEGIN SELECT RAISE(ABORT, 'injected write failure'); END;",
        )
        .unwrap();
        let answer = || Post {
            kind: Kind::Answer,
            body: "yes".into(),
            reply_to: id,
            ..Post::default()
        };
        let pending = Query {
            tasks: true,
            ..Query::default()
        };
        assert!(matches!(
            post(&mut db, "build", &human, "a", answer()),
            Err(ApiError::Storage)
        ));
        assert_eq!(page(&db, "build", &human, &pending).unwrap().len(), 1);
        db.execute_batch("DROP TRIGGER reject").unwrap();
        let (saved, created) = post(&mut db, "build", &human, "a", answer()).unwrap();
        assert!(created);
        let (receipt, created) = post(&mut db, "build", &human, "a", answer()).unwrap();
        assert!(!created);
        assert_eq!(saved.id, receipt.id);
        assert!(page(&db, "build", &human, &pending).unwrap().is_empty());
    }
}
