// Snapshot subset of msgboard replicate.py, ported to Rust (see NOTICE).
// The live SQLite database and WAL must never be placed on a bucket mount.
use anyhow::{Context, Result, ensure};
use rusqlite::{Connection, MAIN_DB, OpenFlags};
use sha2::{Digest, Sha256};
use std::{
    fs, io,
    path::{Path, PathBuf},
};

const KEEP: usize = 5;
pub const INTERVAL: std::time::Duration = std::time::Duration::from_secs(15);

fn checksum(path: &Path) -> Result<String> {
    let mut hash = Sha256::new();
    io::copy(&mut fs::File::open(path)?, &mut hash)?;
    Ok(hex::encode(hash.finalize()))
}

fn manifests(root: &Path) -> Result<Vec<PathBuf>> {
    let mut list = Vec::new();
    for entry in fs::read_dir(root).context("open dedicated snapshot volume")? {
        let path = entry?.path();
        if path.extension().is_some_and(|e| e == "sha256")
            && path
                .file_stem()
                .and_then(|s| s.to_str())
                .is_some_and(|s| s.starts_with("collab-"))
        {
            list.push(path);
        }
    }
    list.sort();
    Ok(list)
}

fn read_only(path: &Path) -> Result<Connection> {
    Ok(Connection::open_with_flags(
        path,
        OpenFlags::SQLITE_OPEN_READ_ONLY,
    )?)
}

fn generation(db: &Connection) -> Result<i64> {
    let version: i64 = db.query_row("PRAGMA user_version", [], |r| r.get(0))?;
    let sql = if version == 1 {
        "SELECT coalesce(max(id),0) FROM messages"
    } else {
        "SELECT generation FROM board"
    };
    Ok(db.query_row(sql, [], |r| r.get(0))?)
}

pub fn restore(path: &Path, root: &Path) -> Result<()> {
    ensure!(
        root.canonicalize()? != path.parent().unwrap().canonicalize()?,
        "use a separate snapshot directory"
    );
    let Some(marker) = manifests(root)?.pop() else {
        return Ok(());
    };
    let staging = path.with_extension("restoring");
    fs::copy(marker.with_extension("db"), &staging)?;
    ensure!(
        checksum(&staging)? == fs::read_to_string(marker)?,
        "snapshot checksum mismatch"
    );
    let snapshot = read_only(&staging)?;
    let check: String = snapshot.query_row("PRAGMA integrity_check", [], |r| r.get(0))?;
    ensure!(check == "ok", "SQLite snapshot integrity check failed");
    if path.exists() {
        let live = read_only(path)?;
        let id =
            |db: &Connection| db.query_row("SELECT id FROM board", [], |r| r.get::<_, String>(0));
        ensure!(
            id(&live)? == id(&snapshot)? && generation(&live)? >= generation(&snapshot)?,
            "local database differs from or trails the snapshot; refusing replacement"
        );
        drop(snapshot);
        fs::remove_file(staging)?;
    } else {
        drop(snapshot);
        fs::rename(staging, path)?;
    }
    Ok(())
}

// One replica only. A marker is published after its data, never before.
// On an interrupted upload the previous complete generation stays available.
pub fn save(path: &Path, root: &Path) -> Result<()> {
    let db = read_only(path)?;
    let mut previous = manifests(root)?;
    let marker = |n: i64| root.join(format!("collab-{n:020}.sha256"));
    if previous.last() == Some(&marker(generation(&db)?)) {
        return Ok(());
    }
    let staging = path.with_extension("backup");
    db.backup(MAIN_DB, &staging, None)?;
    let next = marker(generation(&read_only(&staging)?)?);
    ensure!(
        previous.last().is_none_or(|last| last < &next),
        "snapshot advanced on another writer"
    );
    let digest = checksum(&staging)?;
    // A bucket mount may not implement chmod or file renames. Stream once
    // to a fresh object and close it before writing its commit marker.
    io::copy(
        &mut fs::File::open(&staging)?,
        &mut fs::File::create(next.with_extension("db"))?,
    )?;
    fs::write(&next, digest)?;
    fs::remove_file(staging)?;
    previous.push(next);
    for old in previous.iter().take(previous.len().saturating_sub(KEEP)) {
        fs::remove_file(old)?;
        fs::remove_file(old.with_extension("db"))?;
    }
    Ok(())
}
