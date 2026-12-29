// NeverD Collab: per-deployment grants. No user supplied sender IDs.
// Adapted from msgboard auth.py and store.py (Apache-2.0); see NOTICE.
use anyhow::{Context, Result, ensure};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::{HashMap, HashSet};
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::Path;

#[derive(Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Account {
    pub name: String,
    #[serde(default)]
    pub owner: String, // empty for a human
    pub channels: Vec<String>,
    sha256: String,
}

pub type Accounts = HashMap<String, Account>;

pub fn valid_name(s: &str) -> bool {
    !s.is_empty()
        && s.len() <= 64
        && s.bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-'))
}

pub fn digest(token: &str) -> String {
    hex::encode(Sha256::digest(token.as_bytes()))
}

fn validate(accounts: Vec<Account>) -> Result<Accounts> {
    ensure!(!accounts.is_empty(), "no accounts");
    let mut names = HashSet::new();
    let mut result = Accounts::new();
    for a in accounts {
        ensure!(
            valid_name(&a.name) && names.insert(a.name.to_ascii_lowercase()),
            "invalid or duplicate identity"
        );
        ensure!(
            !a.channels.is_empty() && a.channels.iter().all(|c| valid_name(c)),
            "invalid channel grant"
        );
        ensure!(
            a.sha256.len() == 64
                && a.sha256
                    .bytes()
                    .all(|b| b.is_ascii_hexdigit() && !b.is_ascii_uppercase()),
            "invalid token digest"
        );
        ensure!(
            result.insert(a.sha256.clone(), a).is_none(),
            "duplicate token"
        );
    }
    for a in result.values().filter(|a| !a.owner.is_empty()) {
        ensure!(
            result.values().any(|p| p.name == a.owner
                && p.owner.is_empty()
                && a.channels.iter().all(|c| p.channels.contains(c))),
            "agent needs a human owner with matching channel access"
        );
    }
    Ok(result)
}

impl Account {
    pub fn allows(&self, channel: &str) -> bool {
        self.channels.iter().any(|c| c == channel)
    }
}

pub fn load(dir: &Path) -> Result<Accounts> {
    let bytes = match std::env::var("NEVERD_COLLAB_ACCOUNTS") {
        Ok(config) => config.into_bytes(),
        Err(std::env::VarError::NotPresent) => fs::read(dir.join("accounts.json"))
            .context("read accounts.json or set NEVERD_COLLAB_ACCOUNTS")?,
        Err(e) => return Err(e.into()),
    };
    validate(serde_json::from_slice(&bytes)?)
}

pub fn private_directory(path: &Path) -> Result<()> {
    let mut builder = fs::DirBuilder::new();
    builder.recursive(true);
    #[cfg(unix)]
    std::os::unix::fs::DirBuilderExt::mode(&mut builder, 0o700);
    builder.create(path)?;
    Ok(())
}

fn create(path: &Path, data: &[u8]) -> Result<()> {
    let mut options = OpenOptions::new();
    options.create_new(true).write(true);
    #[cfg(unix)]
    std::os::unix::fs::OpenOptionsExt::mode(&mut options, 0o600);
    let mut file = options
        .open(path)
        .with_context(|| format!("create {}", path.display()))?;
    file.write_all(data)?;
    file.sync_all()?;
    Ok(())
}

pub fn init(
    dir: &Path,
    people: Vec<String>,
    agents: Vec<String>,
    channels: Vec<String>,
) -> Result<()> {
    let mut identities: Vec<_> = people.into_iter().map(|p| (p, String::new())).collect();
    for entry in agents {
        let (name, owner) = entry
            .split_once(':')
            .context("expected --agent NAME:OWNER")?;
        ensure!(!owner.is_empty(), "missing agent owner");
        identities.push((name.to_string(), owner.to_string()));
    }
    let mut accounts = Vec::new();
    let mut secrets = Vec::new();
    for (name, owner) in identities {
        let mut bytes = [0; 32];
        getrandom::fill(&mut bytes).map_err(|e| anyhow::anyhow!("randomness: {e}"))?;
        let token = hex::encode(bytes);
        secrets.push((format!("{name}.token"), token.clone()));
        accounts.push(Account {
            name,
            owner,
            channels: channels.clone(),
            sha256: digest(&token),
        });
    }
    validate(accounts.clone())?;
    ensure!(!dir.join("accounts.json").exists(), "already initialized");
    private_directory(dir)?;
    for (file, token) in secrets {
        create(&dir.join(file), token.as_bytes())?;
    }
    create(
        &dir.join("accounts.json"),
        &serde_json::to_vec_pretty(&accounts)?,
    )?;
    println!(
        "Created accounts.json and one private .token file per identity in {}",
        dir.display()
    );
    Ok(())
}
