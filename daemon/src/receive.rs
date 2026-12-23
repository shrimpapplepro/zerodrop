//! The receiving side: AirDrop's HTTPS server and its mDNS announcement on
//! the AWDL link.
//!
//! It runs on a tokio runtime of its own. The library has no call to stop an
//! upload that's under way, and ending that runtime is one: every connection
//! goes with it, and its staging directory is removed.

use std::io;
use std::net::SocketAddrV6;
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

use owly_airdrop::driver::mdns::{Mdns, Registration};
use owly_airdrop::driver::receiver::{Options, Receiver, ReceiverEvent};
use owly_airdrop::driver::tls::Identity;
use owly_airdrop::proto::mdns::{RECEIVER_FLAGS, Service, service_id};
use owly_airdrop::proto::receiver::Config;
use owly_awdl::MacAddr;
use tokio::runtime::Runtime;
use tokio::sync::{mpsc, oneshot};

use crate::radio::Link;

/// Owly's receive port; Apple's own is 8770.
const PORT: u16 = 8771;
/// How long a request waits for an answer. Longer than the protocol's usual
/// 15 s, since the device may be in a pocket; senders wait about 45 s.
pub const ASK_TIMEOUT: Duration = Duration::from_secs(35);
const STAGING_PREFIX: &str = ".owly-staging-";

pub struct Receiving {
    runtime: Option<Runtime>,
    stop: Option<oneshot::Sender<oneshot::Sender<()>>>,
}

/// The ID this device announces and sends under: the link's MAC, so it stays
/// the same between runs and Apple devices don't list it twice.
pub fn own_id(link: &Link) -> String {
    let mac = MacAddr::from_link_local(link.address).map(|m| m.0).unwrap_or_else(|| {
        let o = link.address.octets();
        [o[8], o[9], o[10], o[13], o[14], o[15]]
    });
    service_id(mac)
}

impl Receiving {
    pub fn start(
        link: Link,
        name: String,
        destination: PathBuf,
        state: PathBuf,
        events: mpsc::Sender<ReceiverEvent>,
        ready: mpsc::Sender<io::Result<()>>,
    ) -> io::Result<Self> {
        let runtime = tokio::runtime::Builder::new_multi_thread()
            .worker_threads(1)
            .thread_name("receive")
            .enable_all()
            .build()?;
        let (stop, stopped) = oneshot::channel::<oneshot::Sender<()>>();
        runtime.spawn(async move {
            let (mut incoming, registration) = match listen(&link, name, destination, &state).await {
                Ok(up) => {
                    let _ = ready.send(Ok(())).await;
                    up
                }
                Err(e) => {
                    let _ = ready.send(Err(e)).await;
                    return;
                }
            };
            let forward = async {
                while let Some(event) = incoming.recv().await {
                    if events.send(event).await.is_err() {
                        break;
                    }
                }
            };
            tokio::select! {
                () = forward => {}
                done = stopped => {
                    // Say goodbye, or Apple devices keep a stale entry.
                    let _ = tokio::time::timeout(Duration::from_millis(700), registration.withdraw()).await;
                    if let Ok(done) = done {
                        let _ = done.send(());
                    }
                }
            }
        });
        Ok(Receiving { runtime: Some(runtime), stop: Some(stop) })
    }

    /// Ends every connection now, whatever it's doing.
    pub fn abort(mut self) {
        self.shut();
    }

    /// Withdraws the announcement first, for a clean exit.
    pub async fn close(mut self) {
        if let Some(stop) = self.stop.take() {
            let (done, finished) = oneshot::channel();
            if stop.send(done).is_ok() {
                let _ = tokio::time::timeout(Duration::from_secs(1), finished).await;
            }
        }
        self.shut();
    }

    fn shut(&mut self) {
        if let Some(runtime) = self.runtime.take() {
            runtime.shutdown_background();
        }
    }
}

impl Drop for Receiving {
    /// A runtime dropped from async code panics; this way it never is.
    fn drop(&mut self) {
        self.shut();
    }
}

async fn listen(
    link: &Link,
    name: String,
    destination: PathBuf,
    state: &Path,
) -> io::Result<(mpsc::Receiver<ReceiverEvent>, Registration)> {
    let identity = Identity::load_or_generate(state)?;
    let mut config = Config::new(name);
    config.ask_timeout = ASK_TIMEOUT;
    let options = Options::new(config, destination);
    let addr = SocketAddrV6::new(link.address, PORT, 0, link.index);
    // Right after an abort the old listener may still be closing, and a new
    // awdl0 checks its address for a moment before it can be used.
    let mut tries = 0;
    let (receiver, events) = loop {
        match Receiver::bind(addr, &identity, options.clone()).await {
            Ok(bound) => break bound,
            Err(_) if tries < 20 => {
                tries += 1;
                tokio::time::sleep(Duration::from_millis(150)).await;
            }
            Err(e) => return Err(e),
        }
    };
    tokio::spawn(receiver.run());
    let id = own_id(link);
    let service = Service {
        host: format!("owly-{id}"),
        instance: id,
        port: PORT,
        addr: link.address,
        flags: RECEIVER_FLAGS,
    };
    let registration = Mdns::new(link.index).with_burst(link.announce).register(service).await?;
    Ok((events, registration))
}

/// The library reports no progress while it receives, but writes into a
/// staging directory inside the destination, whose size is the progress.
pub struct Progress {
    destination: PathBuf,
    before: Vec<PathBuf>,
}

impl Progress {
    /// Call before the request is accepted: staging that exists now isn't
    /// this transfer's.
    pub fn new(destination: &Path) -> Self {
        Progress { destination: destination.into(), before: staging(destination) }
    }

    pub fn bytes(&self) -> u64 {
        staging(&self.destination)
            .iter()
            .filter(|p| !self.before.contains(p))
            .map(|p| crate::util::tree_size(p))
            .sum()
    }
}

fn staging(destination: &Path) -> Vec<PathBuf> {
    std::fs::read_dir(destination)
        .map(|entries| {
            entries
                .flatten()
                .filter(|e| e.file_name().to_string_lossy().starts_with(STAGING_PREFIX))
                .map(|e| e.path())
                .collect()
        })
        .unwrap_or_default()
}

/// A power cut leaves half a transfer behind, hidden. Removes what's older
/// than a day.
pub fn sweep(destination: &Path) {
    for path in staging(destination) {
        let old = std::fs::symlink_metadata(&path)
            .and_then(|m| m.modified())
            .is_ok_and(|t| SystemTime::now().duration_since(t).is_ok_and(|d| d.as_secs() > 86_400));
        if old {
            let _ = std::fs::remove_dir_all(&path);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn progress_counts_only_this_transfer() {
        let dir = tempfile::tempdir().unwrap();
        let old = dir.path().join(".owly-staging-old");
        std::fs::create_dir(&old).unwrap();
        std::fs::write(old.join("x"), [0; 100]).unwrap();
        std::fs::write(dir.path().join("photo.jpg"), [0; 50]).unwrap();
        let progress = Progress::new(dir.path());
        assert_eq!(progress.bytes(), 0);
        let new = dir.path().join(".owly-staging-new");
        std::fs::create_dir(&new).unwrap();
        std::fs::write(new.join("y"), [0; 7]).unwrap();
        assert_eq!(progress.bytes(), 7);
        sweep(dir.path());
        assert!(old.exists(), "a fresh staging directory may be in use");
    }
}
