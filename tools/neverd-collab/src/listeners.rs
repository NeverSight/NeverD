// NeverD Collab: match two live, authorized long polls. No persistent
// presence, message bodies or model requests. A match is not a claim.
use std::{collections::HashMap, sync::Mutex};
use tokio::sync::watch;

type Pair = (String, String, String); // channel, listener, expected sender

#[derive(Default)]
pub struct Listeners(Mutex<HashMap<Pair, (usize, watch::Sender<()>)>>);

pub struct Poll<'a> {
    directory: &'a Listeners,
    key: Pair,
    arrived: watch::Receiver<()>,
    met: bool,
}

impl Listeners {
    pub fn active(&self, channel: &str, actor: &str, peer: &str) -> bool {
        self.0
            .lock()
            .unwrap()
            .contains_key(&(channel.into(), peer.into(), actor.into()))
    }

    // Called only while holding one of the board's bounded poll permits.
    // Register and check the reverse direction under the same lock. The
    // two clients may both be waiting to start at exactly the same time.
    pub fn join(&self, channel: &str, actor: &str, peer: &str) -> Poll<'_> {
        let mut pairs = self.0.lock().unwrap();
        let reverse = pairs.get(&(channel.into(), peer.into(), actor.into()));
        let met = reverse.is_some();
        if let Some((_, signal)) = reverse {
            signal.send_replace(());
        }
        let key = (channel.into(), actor.into(), peer.into());
        let (count, signal) = pairs
            .entry(key.clone())
            .or_insert_with(|| (0, watch::channel(()).0));
        *count += 1;
        Poll {
            directory: self,
            key,
            arrived: signal.subscribe(),
            met,
        }
    }
}

impl Poll<'_> {
    pub fn met(&self) -> bool {
        self.met || self.arrived.has_changed().unwrap_or(false)
    }

    pub async fn meet(&mut self) {
        if !self.met {
            let _ = self.arrived.changed().await;
            self.met = true;
        }
    }
}

impl Drop for Poll<'_> {
    fn drop(&mut self) {
        let mut pairs = self.directory.0.lock().unwrap();
        let (count, _) = pairs.get_mut(&self.key).unwrap();
        *count -= 1;
        if *count == 0 {
            pairs.remove(&self.key);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_overlapping_polls_count_including_duplicate_listeners() {
        let directory = Listeners::default();
        let a = directory.join("build", "a", "b");
        let duplicate = directory.join("build", "a", "b");
        drop(a);
        assert!(!duplicate.met());
        assert!(directory.active("build", "b", "a"));
        assert!(directory.join("build", "b", "a").met());
        assert!(duplicate.met());
        assert!(!directory.active("build", "a", "b"));
        drop(duplicate);
        assert!(directory.0.lock().unwrap().is_empty());
    }
}
