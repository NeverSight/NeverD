// NeverD Collab. Port of the message / long-poll subset of msgboard/server.py.
// Modified 2026-12-29, see NOTICE and MSGBOARD-LICENSE.
mod accounts;
mod listeners;
mod snapshot;
mod store;

use accounts::{Account, Accounts};
use anyhow::{Context, Result, ensure};
use axum::{
    Json, Router,
    extract::{DefaultBodyLimit, Path, Query, State},
    http::{HeaderMap, StatusCode},
    response::{IntoResponse, Response},
    routing::{get, post},
};
use clap::{Parser, Subcommand};
use serde_json::{Value, json};
use std::{collections::HashMap, fs, net::SocketAddr, path::PathBuf, sync::Arc, time::Duration};
use store::{Database, Post};
use tokio::sync::{Semaphore, watch};

const MAX_POLLS: usize = 2000;
const MAX_WAIT: u64 = 30;

#[derive(Parser)]
#[command(version, about = "Self-hosted NeverD collaboration service")]
struct Cli {
    #[command(subcommand)]
    action: Action,
}
#[derive(Subcommand)]
enum Action {
    /// Generate accounts.json and separate private token files. Never overwrites.
    Init {
        #[arg(long)]
        data_dir: PathBuf,
        #[arg(long, required = true)]
        person: Vec<String>,
        #[arg(long, value_name = "NAME:OWNER")]
        agent: Vec<String>,
        #[arg(long, default_value = "general")]
        channel: Vec<String>,
    },
    /// Run one writer. Remote clients require HTTPS at the ingress.
    Serve {
        #[arg(long, env = "NEVERD_COLLAB_DATA", default_value = "collab-data")]
        data_dir: PathBuf,
        #[arg(long, env = "NEVERD_COLLAB_LISTEN", default_value = "127.0.0.1:7860")]
        listen: SocketAddr,
        #[arg(long, env = "NEVERD_COLLAB_SNAPSHOTS")]
        snapshots: Option<PathBuf>,
    },
}

#[derive(Debug)]
enum ApiError {
    Unauthorized,
    Hidden,
    Forbidden,
    Invalid,
    Conflict,
    Busy,
    Storage,
}
type ApiResult<T> = Result<T, ApiError>;
impl From<rusqlite::Error> for ApiError {
    fn from(e: rusqlite::Error) -> Self {
        eprintln!("SQLite: {e}");
        Self::Storage
    }
}
impl IntoResponse for ApiError {
    fn into_response(self) -> Response {
        let (status, code) = match self {
            Self::Unauthorized => (StatusCode::UNAUTHORIZED, "invalid_token"),
            Self::Hidden => (StatusCode::NOT_FOUND, "unknown_channel"),
            Self::Forbidden => (StatusCode::FORBIDDEN, "not_allowed"),
            Self::Invalid => (StatusCode::BAD_REQUEST, "invalid_request"),
            Self::Conflict => (StatusCode::CONFLICT, "conflict"),
            Self::Busy => (StatusCode::SERVICE_UNAVAILABLE, "busy"),
            Self::Storage => (StatusCode::INTERNAL_SERVER_ERROR, "database_error"),
        };
        (status, Json(json!({"error":code}))).into_response()
    }
}

// Only configured channel memberships allocate signals. A manual post
// must not interrupt all the agent listeners on a busy channel.
struct Channel {
    inbox: watch::Sender<()>,
    agents: HashMap<String, watch::Sender<()>>,
}

struct Board {
    accounts: Accounts,
    db: Database,
    changes: HashMap<String, Channel>,
    polls: Semaphore,
    listeners: listeners::Listeners,
    stop: watch::Sender<bool>,
}

impl Board {
    fn authorize(&self, headers: &HeaderMap, channel: &str) -> ApiResult<&Account> {
        let token = headers
            .get("authorization")
            .and_then(|v| v.to_str().ok())
            .and_then(|v| v.strip_prefix("Bearer "))
            .ok_or(ApiError::Unauthorized)?;
        let actor = self
            .accounts
            .get(&accounts::digest(token))
            .ok_or(ApiError::Unauthorized)?;
        if !actor.allows(channel) {
            return Err(ApiError::Hidden);
        }
        Ok(actor)
    }

    fn peer(&self, actor: &Account, channel: &str, name: &str) -> ApiResult<()> {
        if actor.owner.is_empty()
            || actor.name == name
            || !self
                .accounts
                .values()
                .any(|a| a.name == name && !a.owner.is_empty() && a.allows(channel))
        {
            return Err(ApiError::Forbidden);
        }
        Ok(())
    }

    fn check_board(&self, headers: &HeaderMap) -> ApiResult<()> {
        if headers
            .get("if-match")
            .is_none_or(|v| v.as_bytes() != format!("\"{}\"", self.db.board).as_bytes())
        {
            return Err(ApiError::Conflict);
        }
        Ok(())
    }
}

async fn read(
    State(board): State<Arc<Board>>,
    Path(channel): Path<String>,
    headers: HeaderMap,
    Query(q): Query<store::Query>,
) -> ApiResult<Json<Value>> {
    let actor = board.authorize(&headers, &channel)?;
    if q.after.is_some_and(|n| n < 0)
        || q.before.is_some_and(|n| n <= 0)
        || (q.after.is_some() && (q.before.is_some() || q.tasks))
        || (q.peer.is_some() && (q.before.is_some() || q.tasks))
        || ((q.await_peer || q.accepting.is_some()) && (q.peer.is_none() || q.wait == 0))
        || (q.await_peer && q.accepting == Some(false))
        || q.wait > MAX_WAIT
        || (q.wait > 0 && q.after.is_none())
    {
        return Err(ApiError::Invalid);
    }
    let tracked = q.tracked_ids()?;
    if let Some(peer) = &q.peer {
        board.peer(actor, &channel, peer)?;
        if q.after.is_none() {
            // A new authorization starts now, never by replaying old channel history.
            let name = channel.clone();
            let cursor: i64 = board
                .db
                .call(move |db| {
                    Ok(db.query_row(
                        "SELECT coalesce(max(seq),0) FROM messages WHERE channel=?",
                        [name],
                        |r| r.get(0),
                    )?)
                })
                .await?;
            return Ok(Json(
                json!({"board":board.db.board,"channel":channel,"actor":actor.name,
                "owner":actor.owner,"peer":peer,"messages":[],"next_cursor":cursor,"has_more":false,
                "peer_listening":board.listeners.active(&channel, &actor.name, peer)}),
            ));
        }
    }
    // Subscribe before reading: a commit between SELECT and wait must not be lost.
    let signals = &board.changes[&channel];
    let mut changes = if q.peer.is_some() {
        signals.agents[&actor.name].subscribe()
    } else {
        signals.inbox.subscribe()
    };
    let mut stop = board.stop.subscribe();
    let page = || {
        let name = channel.clone();
        let actor = actor.clone();
        let query = q.clone();
        let ids = tracked.clone();
        board.db.call(move |db| {
            let messages = store::page(db, &name, &actor, &query)?;
            let accepted = match &query.peer {
                Some(peer) if !ids.is_empty() => store::claimed(db, &name, &actor, peer, &ids)?,
                _ => Vec::new(),
            };
            Ok((messages, accepted))
        })
    };
    let (mut messages, mut accepted) = page().await?;
    let mut met = false;
    if messages.is_empty() && accepted.is_empty() && q.wait > 0 && !*stop.borrow() {
        let _permit = board.polls.try_acquire().map_err(|_| ApiError::Busy)?;
        let mut listener = q
            .peer
            .as_ref()
            .filter(|_| q.accepting != Some(false))
            .map(|peer| board.listeners.join(&channel, &actor.name, peer));
        // Only an explicit rendezvous wakes on presence. Two idle listeners
        // must not keep each other in a loop of immediate empty responses.
        tokio::select! {
            _ = async { if let Some(poll) = &mut listener { poll.meet().await } }, if q.await_peer => {},
            _ = changes.changed() => {},
            _ = tokio::time::sleep(Duration::from_secs(q.wait)) => {},
            _ = stop.changed() => {},
        }
        met = listener.is_some_and(|poll| poll.met());
        (messages, accepted) = page().await?;
    }
    let more = messages.len() > store::PAGE;
    messages.truncate(store::PAGE);
    if q.after.is_none() {
        messages.reverse();
    }
    let cursor = messages.last().map(|m| m.seq).or(q.after).unwrap_or(0);
    let mut response = json!({"board":board.db.board,"channel":channel,"actor":actor.name,
        "owner":actor.owner,"messages":messages,"next_cursor":cursor,"has_more":more});
    if let Some(peer) = q.peer {
        response["peer_listening"] =
            json!(met || board.listeners.active(&channel, &actor.name, &peer));
        response["peer"] = json!(peer);
        if !tracked.is_empty() {
            response["claimed"] = json!(accepted);
        }
    }
    Ok(Json(response))
}

async fn send(
    State(board): State<Arc<Board>>,
    Path(channel): Path<String>,
    headers: HeaderMap,
    Json(post): Json<Post>,
) -> ApiResult<Response> {
    let actor = board.authorize(&headers, &channel)?.clone();
    let key = headers
        .get("idempotency-key")
        .and_then(|v| v.to_str().ok())
        .filter(|key| {
            !key.is_empty()
                && key.len() <= 128
                && key
                    .bytes()
                    .all(|b| b.is_ascii_alphanumeric() || b"_.:-".contains(&b))
        })
        .ok_or(ApiError::Invalid)?
        .to_string();
    if !post.dispatch.is_empty() {
        board.peer(&actor, &channel, &post.recipient)?;
    }
    if !post.dispatch.is_empty() || headers.contains_key("if-match") {
        board.check_board(&headers)?;
    }
    let signals = &board.changes[&channel];
    let wake = signals.inbox.clone();
    let recipient = signals.agents.get(&post.recipient).cloned();
    let (message, created) = board
        .db
        .call(move |db| {
            let result = store::post(db, &channel, &actor, &key, post)?;
            // Wake even if the HTTP caller disconnected during commit.
            if result.1 {
                wake.send_replace(());
                if let Some(delivery) = recipient {
                    delivery.send_replace(());
                }
            }
            Ok(result)
        })
        .await?;
    Ok((
        if created {
            StatusCode::CREATED
        } else {
            StatusCode::OK
        },
        Json(message),
    )
        .into_response())
}

async fn claim(
    State(board): State<Arc<Board>>,
    Path(channel): Path<String>,
    headers: HeaderMap,
    Json(request): Json<store::Claim>,
) -> ApiResult<Json<Value>> {
    let actor = board.authorize(&headers, &channel)?.clone();
    board.peer(&actor, &channel, &request.peer)?;
    board.check_board(&headers)?;
    let id = request.id;
    if id <= 0 {
        return Err(ApiError::Invalid);
    }
    let wake = board.changes[&channel].agents[&request.peer].clone();
    board
        .db
        .call(move |db| {
            store::claim(db, &channel, &actor, &request)?;
            wake.send_replace(());
            Ok(())
        })
        .await?;
    Ok(Json(json!({"id":id,"board":board.db.board})))
}

// Offer the exact build inputs, not a filesystem browser or a mutable branch.
// No runtime files or deployment variables enter the source offer.
async fn source() -> Json<Value> {
    Json(json!({
        "Cargo.toml": include_str!("../Cargo.toml"),
        "Cargo.lock": include_str!("../Cargo.lock"),
        "Dockerfile": include_str!("../Dockerfile"),
        "LICENSE": include_str!("../LICENSE"),
        "NOTICE": include_str!("../NOTICE"),
        "MSGBOARD-LICENSE": include_str!("../MSGBOARD-LICENSE"),
        "src/main.rs": include_str!("main.rs"),
        "src/accounts.rs": include_str!("accounts.rs"),
        "src/listeners.rs": include_str!("listeners.rs"),
        "src/store.rs": include_str!("store.rs"),
        "src/schema.sql": include_str!("schema.sql"),
        "src/agents.sql": include_str!("agents.sql"),
        "src/snapshot.rs": include_str!("snapshot.rs"),
    }))
}

// Register before advertising readiness. Creating a signal listener in
// axum's shutdown future races immediate container stops and loses the flush.
#[cfg(unix)]
fn shutdown_signal() -> Result<impl Future<Output = ()>> {
    use tokio::signal::unix::{SignalKind, signal};
    let mut term = signal(SignalKind::terminate())?;
    let mut interrupt = signal(SignalKind::interrupt())?;
    Ok(async move {
        tokio::select! {
            _ = term.recv() => {},
            _ = interrupt.recv() => {},
        }
    })
}

#[cfg(not(unix))]
fn shutdown_signal() -> Result<impl Future<Output = ()>> {
    Ok(async {
        let _ = tokio::signal::ctrl_c().await;
    })
}

#[tokio::main(flavor = "multi_thread", worker_threads = 2)]
async fn main() -> Result<()> {
    let (dir, listen, snapshots) = match Cli::parse().action {
        Action::Init {
            data_dir,
            person,
            agent,
            channel,
        } => return accounts::init(&data_dir, person, agent, channel),
        Action::Serve {
            data_dir,
            listen,
            snapshots,
        } => (data_dir, listen, snapshots),
    };
    ensure!(
        std::env::var_os("SPACE_ID").is_none() || snapshots.is_some(),
        "set NEVERD_COLLAB_SNAPSHOTS to a dedicated private volume for Spaces"
    );
    accounts::private_directory(&dir)?;
    let lock = fs::File::create(dir.join("server.lock"))?;
    lock.try_lock()
        .context("only one server per data directory")?;
    let accounts = accounts::load(&dir)?;
    let path = dir.join("collab.db");
    if let Some(root) = &snapshots {
        snapshot::restore(&path, root)?;
    }
    let db = Database::open(&path)?;
    if let Some(root) = &snapshots {
        // Establish a recoverable board identity before accepting the first post.
        snapshot::save(&path, root)?;
    }
    let mut changes = HashMap::new();
    for actor in accounts.values() {
        for channel in &actor.channels {
            let signals = changes.entry(channel.clone()).or_insert_with(|| Channel {
                inbox: watch::channel(()).0,
                agents: HashMap::new(),
            });
            if !actor.owner.is_empty() {
                signals
                    .agents
                    .insert(actor.name.clone(), watch::channel(()).0);
            }
        }
    }
    let shutdown = watch::channel(false).0;
    let state = Arc::new(Board {
        accounts,
        db,
        changes,
        polls: Semaphore::new(MAX_POLLS),
        listeners: listeners::Listeners::default(),
        stop: shutdown.clone(),
    });
    let app = Router::new()
        .route(
            "/",
            get(|| async { "NeverD Collab · v1 · Source (AGPL-3.0-only): /source" }),
        )
        .route("/source", get(source))
        .route(
            "/v1/health",
            get(|| async { Json(json!({"status":"ready"})) }),
        )
        .route("/v1/channels/{channel}/messages", get(read).post(send))
        .route("/v1/channels/{channel}/claims", post(claim))
        .layer(DefaultBodyLimit::max(store::MAX_BODY * 6 + 1024))
        .with_state(state.clone());
    let listener = tokio::net::TcpListener::bind(listen).await?;
    let interval = snapshots.as_ref().map(|root| {
        let dir = root.clone();
        let db = path.clone();
        let mut signal = shutdown.subscribe();
        tokio::spawn(async move {
            loop {
                tokio::select! {
                    _ = signal.changed() => break,
                    _ = tokio::time::sleep(snapshot::INTERVAL) => {}
                }
                let (source, target) = (db.clone(), dir.clone());
                if let Err(e) =
                    tokio::task::spawn_blocking(move || snapshot::save(&source, &target)).await?
                {
                    eprintln!("snapshot failed: {e:#}");
                }
            }
            Ok::<_, anyhow::Error>(())
        })
    });
    let stop = shutdown_signal()?;
    println!("NeverD Collab listening on {}", listener.local_addr()?);
    axum::serve(listener, app)
        .with_graceful_shutdown(async move {
            stop.await;
            shutdown.send_replace(true);
        })
        .await?;
    if let Some(root) = snapshots {
        interval.unwrap().await??;
        // Drain any write whose HTTP connection was lost, before the final backup.
        state
            .db
            .call(|_| Ok(()))
            .await
            .map_err(|_| anyhow::anyhow!("cannot drain writer"))?;
        snapshot::save(&path, &root)?;
    }
    Ok(())
}
