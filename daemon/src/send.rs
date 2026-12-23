//! One outgoing transfer, from finding the receiver to its answer.

use std::path::PathBuf;
use std::sync::Arc;
use std::time::{Duration, Instant};

use owly_airdrop::driver::sender::{Event, Payload, Sender};
use owly_airdrop::proto::sender::{Config, Outcome};
use serde_json::json;
use tokio::sync::{mpsc, watch};

use crate::ipc::{emit, log};
use crate::nearby::{Activity, Device, Nearby};
use crate::radio::Link;
use crate::receive::own_id;
use crate::util::{Speed, human_bytes, plural, tree_size};

/// An iPhone opens AirDrop only once the BLE advert has woken it, which can
/// take 15 s.
const FIND_LIMIT: Duration = Duration::from_secs(20);

/// How long the other person has to accept. Owly's 20 s can be over before a
/// phone is out of the pocket and unlocked; ESC cancels sooner.
const ANSWER_LIMIT: Duration = Duration::from_secs(60);

pub struct Job {
    pub key: String,
    pub alias: String,
    pub payload: Payload,
    pub link: bool,
    /// The temporary .txt a typed text travels as.
    pub scratch: Option<PathBuf>,
}

/// Removes the temporary text file however the send ends, abort included.
struct Scratch(Option<PathBuf>);

impl Drop for Scratch {
    fn drop(&mut self) {
        if let Some(path) = &self.0 {
            let _ = std::fs::remove_file(path);
        }
    }
}

pub struct Done {
    pub ok: bool,
    pub text: String,
}

pub async fn run(
    job: Job,
    name: String,
    up: Link,
    nearby: Arc<Nearby>,
    activity: watch::Sender<Activity>,
) -> Done {
    let _scratch = Scratch(job.scratch.clone());
    let fail = |text: String| Done { ok: false, text };
    let (count, total) = match &job.payload {
        Payload::Files(paths) => {
            let sized = paths.clone();
            let total = tokio::task::spawn_blocking(move || sized.iter().map(|p| tree_size(p)).sum::<u64>());
            (paths.len(), total.await.unwrap_or(0))
        }
        Payload::Urls(urls) => (urls.len(), 0),
    };
    emit(json!({"ev": "send_waiting", "alias": job.alias, "count": count, "total": total, "text": job.link}));

    let mut config = Config::new(name, own_id(&up));
    config.ask_timeout = ANSWER_LIMIT;
    let sender = match Sender::new(config) {
        Ok(sender) => sender,
        Err(e) => return fail(format!("TLS setup failed: {e}")),
    };
    let Some(device) = find(&sender, &job.key, &nearby).await else {
        return fail(format!(
            "{} didn't answer. Unlock it and set AirDrop to Everyone.",
            job.alias
        ));
    };

    let (events, mut updates) = mpsc::unbounded_channel();
    let progress = async {
        let mut speed = Speed::new();
        let mut last: Option<Instant> = None;
        while let Some(event) = updates.recv().await {
            match event {
                Event::Accepted => {
                    activity.send_modify(|a| a.uploading = true);
                    emit(json!({"ev": "send_accepted", "total": total}));
                }
                Event::Progress(p) => {
                    if p.sent == p.total || last.is_none_or(|t| t.elapsed() >= Duration::from_millis(250)) {
                        last = Some(Instant::now());
                        let rate = speed.update(p.sent);
                        emit(json!({"ev": "progress", "done": p.sent, "total": p.total, "speed": rate}));
                    }
                }
            }
        }
    };
    let (outcome, ()) =
        tokio::join!(sender.send(device.addr, &job.payload, device.flags, Some(events)), progress);
    match outcome {
        Ok(Outcome::Delivered) if job.link => {
            Done { ok: true, text: format!("Link opened on {}", job.alias) }
        }
        Ok(Outcome::Delivered) => Done {
            ok: true,
            text: format!("{}, {} to {}", plural(count, "file"), human_bytes(total), job.alias),
        },
        Ok(Outcome::Declined) => fail(format!("{} declined, or nobody answered.", job.alias)),
        Ok(Outcome::Failed(reason)) => fail(reason),
        Err(e) => {
            log(format!("send failed: {e}"));
            fail(match e.kind() {
                std::io::ErrorKind::TimedOut => format!("{} stopped answering.", job.alias),
                std::io::ErrorKind::NotFound => "A file is no longer there.".into(),
                std::io::ErrorKind::UnexpectedEof => "A file changed while it was being sent.".into(),
                _ => e.to_string(),
            })
        }
    }
}

/// The receiver's current address, checked right before use: Apple devices
/// change theirs, and close AirDrop when it's idle. The search that runs
/// beside this keeps the list fresh.
async fn find(sender: &Sender, key: &str, nearby: &Nearby) -> Option<Device> {
    let deadline = Instant::now() + FIND_LIMIT;
    while Instant::now() < deadline {
        if let Some(device) = nearby.get(key) {
            let answer = tokio::time::timeout(Duration::from_secs(4), sender.discover(device.addr)).await;
            if let Ok(Ok(Some(_))) = answer {
                return Some(device);
            }
        }
        tokio::time::sleep(Duration::from_millis(500)).await;
    }
    None
}

#[cfg(test)]
mod tests {
    use super::ANSWER_LIMIT;

    /// Between two of these, the sender must not hang up while the card is
    /// still on the other screen.
    #[test]
    fn answer_limit_outlasts_our_own_receiver() {
        assert!(ANSWER_LIMIT > crate::receive::ASK_TIMEOUT);
    }
}
