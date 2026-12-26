//! zerodrop-daemon: AirDrop for the ZeroDrop GUI, as JSON lines on
//! stdin/stdout (see ipc.rs).
//!
//! The parts:
//! - radio.rs leases the AWDL link from owlyd, and gets it back when the
//!   adapter is plugged in again;
//! - receive.rs serves AirDrop on that link;
//! - nearby.rs finds receivers while the Send tab needs them;
//! - send.rs sends one thing;
//! - this file ties them to the GUI and decides what runs when.

mod bluez;
mod ipc;
mod nearby;
mod radio;
mod receive;
mod send;
mod util;

use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::{Duration, Instant};

use owly_airdrop::driver::receiver::{ReceiverEvent, Request};
use owly_airdrop::driver::sender::Payload;
use owly_airdrop::proto::messages::Offer;
use serde_json::json;
use tokio::signal::unix::{SignalKind, signal};
use tokio::sync::{mpsc, oneshot, watch};
use tokio::task::JoinHandle;

use ipc::{Command, emit, log};
use nearby::{Activity, Nearby};
use radio::Link;
use receive::{Progress, Receiving};
use util::{Speed, as_link, clean, clean_name, human_bytes, or_unknown, plural};

/// An accepted sender that brings nothing for this long has left. The
/// protocol closes the connection after 60 s, without telling us.
const SILENT_LIMIT: Duration = Duration::from_secs(65);

/// Never filled by a transfer, since the system needs some room to go on: a
/// twentieth of the disk, but no more than this.
const KEEP_FREE: u64 = 200_000_000;

struct Args {
    name: String,
    destination: PathBuf,
    state: PathBuf,
    auto_accept: bool,
}

fn home() -> PathBuf {
    std::env::var_os("HOME").map(PathBuf::from).unwrap_or_else(|| "/tmp".into())
}

fn expand(path: &str) -> PathBuf {
    match path.strip_prefix('~') {
        Some(rest) => home().join(rest.trim_start_matches('/')),
        None => path.into(),
    }
}

impl Args {
    fn parse() -> Result<Args, String> {
        let config = std::env::var_os("XDG_CONFIG_HOME")
            .map(PathBuf::from)
            .filter(|p| p.is_absolute())
            .unwrap_or_else(|| home().join(".config"));
        let mut args = Args {
            name: String::new(),
            destination: home().join("Downloads"),
            state: config.join("zerodrop"),
            auto_accept: false,
        };
        let mut given = std::env::args().skip(1);
        while let Some(flag) = given.next() {
            let mut value = || given.next().ok_or(format!("{flag} needs a value"));
            match flag.as_str() {
                "--alias" => args.name = clean(&value()?, 63),
                "--dest" => args.destination = expand(&value()?),
                "--auto-accept" => args.auto_accept = true,
                _ => return Err(format!("unknown option {flag}")),
            }
        }
        if args.name.is_empty() {
            args.name = clean(&gethostname::gethostname().to_string_lossy(), 63);
        }
        if args.name.is_empty() {
            args.name = "CardputerZero".into();
        }
        Ok(args)
    }
}

/// What an accepted request is bringing.
struct Incoming {
    id: u64,
    alias: String,
    count: usize,
    total: u64,
    link: bool,
    progress: Progress,
    speed: Speed,
    done: u64,
    moved: Instant,
}

struct App {
    args: Args,
    link: watch::Receiver<Option<Link>>,
    activity: watch::Sender<Activity>,
    nearby: Arc<Nearby>,
    scratch: PathBuf,
    receiving: Option<Receiving>,
    events: mpsc::Sender<ReceiverEvent>,
    bound: mpsc::Sender<std::io::Result<()>>,
    pending: Option<Request>,
    incoming: Option<Incoming>,
    outgoing: Option<JoinHandle<send::Done>>,
    sending_to: String,
}

fn main() {
    let args = match Args::parse() {
        Ok(args) => args,
        Err(e) => {
            emit(json!({"ev": "fatal", "text": e}));
            std::process::exit(2);
        }
    };
    // Where a typed text waits to be sent as a file.
    let cache = std::env::var_os("XDG_CACHE_HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .unwrap_or_else(|| home().join(".cache"))
        .join("zerodrop");
    let _ = std::fs::create_dir_all(&cache);
    sweep_texts(&cache);
    let _ = crypto(slow_aes()).install_default();
    let runtime = match tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build() {
        Ok(runtime) => runtime,
        Err(e) => {
            emit(json!({"ev": "fatal", "text": format!("Cannot start: {e}")}));
            std::process::exit(1);
        }
    };
    runtime.block_on(serve(args, cache));
    runtime.shutdown_timeout(Duration::from_millis(200));
}

/// Whether this processor has no instructions for AES, like the CM0's: AES-GCM
/// then takes a whole core for 27 MB/s, and ChaCha20-Poly1305 a sixth of that.
fn slow_aes() -> bool {
    #[cfg(target_arch = "aarch64")]
    return !std::arch::is_aarch64_feature_detected!("aes");
    #[cfg(not(target_arch = "aarch64"))]
    false
}

/// Owly leaves the choice of crypto to the program. An Apple device has fast
/// AES and picks it whenever it's offered, so with `slow_aes` TLS 1.3 offers
/// ChaCha20 only, which they all speak. TLS 1.2 keeps everything, for older ones.
fn crypto(slow_aes: bool) -> rustls::crypto::CryptoProvider {
    // Apple's side doesn't speak the post-quantum exchange this deprecation is
    // about.
    #[allow(deprecated)]
    let mut provider = rustls::crypto::ring::default_provider();
    if slow_aes {
        provider.cipher_suites.retain(|s| {
            s.tls13().is_none() || s.suite() == rustls::CipherSuite::TLS13_CHACHA20_POLY1305_SHA256
        });
    }
    provider
}

async fn serve(args: Args, scratch: PathBuf) {
    if let Err(e) = std::fs::create_dir_all(&args.destination) {
        emit(json!({"ev": "error", "text": format!("Cannot use {}: {e}", args.destination.display())}));
    }
    receive::sweep(&args.destination);

    let (commands_tx, mut commands) = mpsc::channel(16);
    ipc::spawn_reader(commands_tx);
    let (link_tx, mut link) = watch::channel(None);
    let (activity, activity_rx) = watch::channel(Activity::default());
    let (retry, retry_rx) = mpsc::channel(1);
    let (refresh, refresh_rx) = mpsc::channel(1);
    let (events, mut received) = mpsc::channel(32);
    let (bound, mut listening) = mpsc::channel(4);
    let nearby = Arc::new(Nearby::default());

    emit(json!({
        "ev": "ready", "alias": args.name, "dest": args.destination.display().to_string(),
        "auto_accept": args.auto_accept,
    }));
    tokio::spawn(radio::run(link_tx, retry_rx));
    let (stop_search, stopped) = oneshot::channel();
    let search =
        tokio::spawn(nearby::run(nearby.clone(), args.name.clone(), link.clone(), activity_rx, refresh_rx, stopped));

    let mut app = App {
        link: link.clone(),
        args,
        activity,
        nearby,
        scratch,
        receiving: None,
        events,
        bound,
        pending: None,
        incoming: None,
        outgoing: None,
        sending_to: String::new(),
    };
    let (Ok(mut term), Ok(mut int)) = (signal(SignalKind::terminate()), signal(SignalKind::interrupt())) else {
        return;
    };
    let mut tick = tokio::time::interval(Duration::from_millis(400));
    tick.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
    loop {
        tokio::select! {
            command = commands.recv() => match command {
                None | Some(Command::Quit) => break,
                Some(Command::Refresh) => {
                    let _ = retry.try_send(());
                    let _ = refresh.try_send(());
                }
                Some(command) => app.command(command),
            },
            Ok(()) = link.changed() => app.link_changed(),
            Some(event) = received.recv() => app.received(event),
            Some(result) = listening.recv() => if let Err(e) = result {
                emit(json!({"ev": "error", "text": format!("Cannot receive: {e}")}));
            },
            _ = tick.tick(), if app.incoming.is_some() => app.progress(),
            done = async { app.outgoing.as_mut().unwrap().await }, if app.outgoing.is_some() => {
                app.outgoing = None;
                let done = done.unwrap_or_else(|e| send::Done { ok: false, text: format!("Sending failed: {e}") });
                app.sent(done);
            }
            _ = term.recv() => break,
            _ = int.recv() => break,
        }
    }
    if let Some(task) = app.outgoing.take() {
        task.abort();
    }
    drop(stop_search);
    let receiving = app.receiving.take();
    tokio::join!(
        async {
            if let Some(receiving) = receiving {
                receiving.close().await;
            }
        },
        async {
            let _ = tokio::time::timeout(Duration::from_millis(1500), search).await;
        },
    );
    // Leaving the bus ends the lease, and owlyd gives the adapter back.
    emit(json!({"ev": "stopped"}));
}

impl App {
    fn command(&mut self, command: Command) {
        match command {
            Command::Browse { on } => self.activity.send_modify(|a| a.browse = on),
            Command::SendText { fp, text } => self.send_text(fp, text),
            Command::SendFiles { fp, paths } => {
                let paths: Vec<PathBuf> = paths.iter().map(|p| expand(p)).collect();
                self.send(fp, Payload::Files(paths), false, None);
            }
            Command::Answer { accept } => {
                if let Some(request) = self.pending.take() {
                    if accept {
                        self.accept(request);
                    } else {
                        let alias = sender_name(&request);
                        request.decline();
                        self.ended(&alias, "Declined");
                    }
                }
            }
            Command::Cancel => self.cancel(),
            Command::SetAutoAccept { on } => self.args.auto_accept = on,
            Command::Refresh | Command::Quit => {}
        }
    }

    /// The link came up, went away, or was replaced: what ran on the old one
    /// is over.
    fn link_changed(&mut self) {
        if let Some(receiving) = self.receiving.take() {
            receiving.abort();
        }
        if let Some(request) = self.pending.take() {
            self.ended(&sender_name(&request), "The radio stopped");
        }
        self.finish_incoming(false, "The radio stopped.", &[]);
        if let Some(task) = self.outgoing.take() {
            task.abort();
            self.sent(send::Done { ok: false, text: "The radio stopped.".into() });
        }
        self.listen();
    }

    fn listen(&mut self) {
        let Some(up) = self.link.borrow().clone() else { return };
        match Receiving::start(
            up,
            self.args.name.clone(),
            self.args.destination.clone(),
            self.args.state.clone(),
            self.events.clone(),
            self.bound.clone(),
        ) {
            Ok(receiving) => self.receiving = Some(receiving),
            Err(e) => emit(json!({"ev": "error", "text": format!("Cannot receive: {e}")})),
        }
    }

    fn received(&mut self, event: ReceiverEvent) {
        match event {
            ReceiverEvent::Discovered { .. } => {}
            ReceiverEvent::Request(request) => self.asked(request),
            ReceiverEvent::Withdrawn { id } => {
                if self.pending.as_ref().is_some_and(|r| r.id == id)
                    && let Some(request) = self.pending.take()
                {
                    self.ended(&sender_name(&request), "Cancelled, or not answered in time");
                }
            }
            ReceiverEvent::Urls { id, urls } => {
                let Some(incoming) = self.incoming.take_if(|i| i.id == id) else { return };
                let text = urls.iter().map(|u| clean(u, 2000)).collect::<Vec<_>>().join("\n");
                emit(json!({"ev": "message", "alias": incoming.alias, "text": text}));
            }
            ReceiverEvent::Received { id, paths } => {
                if self.incoming.as_ref().is_some_and(|i| i.id == id) {
                    self.finish_incoming(true, "", &paths);
                }
            }
            ReceiverEvent::Failed { id, reason } => {
                if self.incoming.as_ref().is_some_and(|i| i.id == id) {
                    log(format!("receive failed: {reason}"));
                    self.finish_incoming(false, &reason, &[]);
                }
            }
        }
    }

    fn asked(&mut self, request: Request) {
        // An accepted sender that went quiet must not block the next one:
        // it's often the same person trying again.
        if self.incoming.as_ref().is_some_and(|i| i.moved.elapsed() > Duration::from_secs(10)) {
            self.finish_incoming(false, "The sender stopped.", &[]);
        }
        let alias = sender_name(&request);
        if self.pending.is_some() || self.incoming.is_some() || self.outgoing.is_some() {
            log(format!("{alias} declined: busy with another transfer"));
            request.decline();
            return;
        }
        // Better now than after most of it has arrived.
        let size = offer_size(&request.ask.offer);
        if let Some(room) = room_in(&self.args.destination)
            && size > room
        {
            request.decline();
            let text =
                format!("{alias} wants to send {}, but there is only room for {}.", human_bytes(size), human_bytes(room));
            emit(json!({"ev": "recv_done", "ok": false, "alias": alias, "text": text, "files": 0, "paths": []}));
            return;
        }
        if self.args.auto_accept {
            self.accept(request);
            return;
        }
        let (files, link): (Vec<_>, _) = match &request.ask.offer {
            Offer::Files(files) => (
                files.iter().map(|f| json!({"name": clean_name(&f.name, 120), "size": f.size.unwrap_or(0)})).collect(),
                false,
            ),
            Offer::Urls(urls) => (urls.iter().map(|u| json!({"name": clean(u, 300), "size": 0})).collect(), true),
        };
        emit(json!({
            "ev": "request", "alias": alias, "model": clean(&request.ask.sender_model_name, 32),
            "count": files.len(), "total": size, "link": link,
            "files": files.iter().take(8).collect::<Vec<_>>(),
        }));
        self.pending = Some(request);
    }

    fn accept(&mut self, request: Request) {
        let (count, link) = match &request.ask.offer {
            Offer::Files(files) => (files.len(), false),
            Offer::Urls(urls) => (urls.len(), true),
        };
        let incoming = Incoming {
            id: request.id,
            alias: sender_name(&request),
            count,
            total: offer_size(&request.ask.offer),
            link,
            progress: Progress::new(&self.args.destination),
            speed: Speed::new(),
            done: 0,
            moved: Instant::now(),
        };
        if link {
            // A link comes with the request itself: there's nothing to show
            // until it's here.
            emit(json!({"ev": "request_ended", "alias": incoming.alias, "text": "Accepted"}));
        } else {
            emit(json!({
                "ev": "recv_start", "alias": incoming.alias, "count": incoming.count, "total": incoming.total,
            }));
        }
        self.incoming = Some(incoming);
        request.accept();
    }

    fn progress(&mut self) {
        let Some(incoming) = &mut self.incoming else { return };
        if !incoming.link {
            let done = incoming.progress.bytes();
            if done != incoming.done {
                incoming.done = done;
                incoming.moved = Instant::now();
                // Sizes in the request are the sender's word; never show
                // more than all of it.
                let total = incoming.total.max(done);
                let speed = incoming.speed.update(done);
                emit(json!({"ev": "progress", "done": done, "total": total, "speed": speed}));
            }
        }
        if incoming.moved.elapsed() > SILENT_LIMIT {
            self.finish_incoming(false, "The sender stopped.", &[]);
            self.restart_receiver();
        }
    }

    fn finish_incoming(&mut self, ok: bool, reason: &str, paths: &[PathBuf]) {
        let Some(incoming) = self.incoming.take() else { return };
        let text = if ok {
            let size = paths.iter().map(|p| util::tree_size(p)).sum::<u64>();
            format!("{}, {} from {}", plural(paths.len(), "file"), human_bytes(size), incoming.alias)
        } else {
            reason.to_string()
        };
        emit(json!({
            "ev": "recv_done", "ok": ok, "alias": incoming.alias, "text": text, "files": paths.len(),
            "paths": paths.iter().map(|p| p.display().to_string()).collect::<Vec<_>>(),
        }));
    }

    fn ended(&self, alias: &str, text: &str) {
        emit(json!({"ev": "request_ended", "alias": alias, "text": text}));
    }

    fn restart_receiver(&mut self) {
        if let Some(receiving) = self.receiving.take() {
            receiving.abort();
        }
        self.listen();
    }

    fn cancel(&mut self) {
        if let Some(request) = self.pending.take() {
            let alias = sender_name(&request);
            request.decline();
            self.ended(&alias, "Declined");
        }
        if self.incoming.is_some() {
            self.finish_incoming(false, "Cancelled", &[]);
            self.restart_receiver();
        }
        if let Some(task) = self.outgoing.take() {
            task.abort();
            self.sent(send::Done { ok: false, text: "Cancelled".into() });
        }
    }

    fn busy(&self) -> bool {
        let busy = self.outgoing.is_some() || self.incoming.is_some() || self.pending.is_some();
        if busy {
            emit(json!({"ev": "error", "text": "Busy with another transfer"}));
        }
        busy
    }

    fn send_text(&mut self, fp: String, text: String) {
        if let Some(link) = as_link(&text) {
            self.send(fp, Payload::Urls(vec![link]), true, None);
            return;
        }
        if self.busy() {
            return; // and leave the file of the text on its way alone
        }
        let path = self.scratch.join(text_name(&self.args.name));
        match std::fs::write(&path, format!("{}\n", text.trim_end())) {
            Ok(()) => self.send(fp, Payload::Files(vec![path.clone()]), false, Some(path)),
            Err(e) => emit(json!({"ev": "error", "text": format!("Cannot prepare the text: {e}")})),
        }
    }

    fn send(&mut self, key: String, payload: Payload, link: bool, scratch: Option<PathBuf>) {
        if self.busy() {
            return;
        }
        let alias = key.split('|').next().unwrap_or_default().to_string();
        self.sending_to = alias.clone();
        let Some(up) = self.link.borrow().clone() else {
            self.sent(send::Done { ok: false, text: "The radio isn't on.".into() });
            return;
        };
        self.activity.send_modify(|a| a.sending = true);
        let job = send::Job { key, alias, payload, link, scratch };
        self.outgoing = Some(tokio::spawn(send::run(
            job,
            self.args.name.clone(),
            up,
            self.nearby.clone(),
            self.activity.clone(),
        )));
    }

    fn sent(&mut self, done: send::Done) {
        self.activity.send_modify(|a| (a.sending, a.uploading) = (false, false));
        emit(json!({"ev": "send_done", "ok": done.ok, "alias": self.sending_to, "text": done.text}));
    }
}

fn sender_name(request: &Request) -> String {
    or_unknown(clean(&request.ask.sender_computer_name, 64))
}

fn offer_size(offer: &Offer) -> u64 {
    match offer {
        Offer::Files(files) => files.iter().map(|f| f.size.unwrap_or(0)).sum(),
        Offer::Urls(_) => 0,
    }
}

/// How much may still arrive in this folder.
fn room_in(folder: &Path) -> Option<u64> {
    let disk = rustix::fs::statvfs(folder).ok()?;
    Some(room(disk.f_bavail * disk.f_frsize, disk.f_blocks * disk.f_frsize))
}

fn room(free: u64, disk: u64) -> u64 {
    free.saturating_sub(KEEP_FREE.min(disk / 20))
}

const TEXT_PREFIX: &str = "Text from ";

/// The name a typed text arrives under.
fn text_name(from: &str) -> PathBuf {
    let from: String = from.chars().map(|c| if matches!(c, '/' | '\\' | ':') { '-' } else { c }).collect();
    Path::new(&format!("{TEXT_PREFIX}{from}.txt")).into()
}

/// Texts that were on their way when the power went.
fn sweep_texts(scratch: &Path) {
    let Ok(entries) = std::fs::read_dir(scratch) else { return };
    for entry in entries.flatten() {
        if entry.file_name().to_string_lossy().starts_with(TEXT_PREFIX) {
            let _ = std::fs::remove_file(entry.path());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_text_file_name_has_no_path_in_it() {
        assert_eq!(text_name("../../a:b"), PathBuf::from("Text from ..-..-a-b.txt"));
        assert_eq!(text_name("Zero"), PathBuf::from("Text from Zero.txt"));
    }

    #[test]
    fn only_old_texts_are_swept() {
        let dir = tempfile::tempdir().unwrap();
        let text = dir.path().join(text_name("Zero"));
        std::fs::write(&text, "hello").unwrap();
        std::fs::write(dir.path().join("other"), "x").unwrap();
        sweep_texts(dir.path());
        assert!(!text.exists());
        assert!(dir.path().join("other").exists());
    }

    #[test]
    fn room_is_what_is_free_less_a_reserve() {
        const MB: u64 = 1_000_000;
        assert_eq!(room(8_000 * MB, 32_000 * MB), 7_800 * MB);
        assert_eq!(room(150 * MB, 32_000 * MB), 0);
        // A small disk isn't full for having less than that.
        assert_eq!(room(190 * MB, 200 * MB), 180 * MB);
        assert!(room_in(Path::new("/")).is_some());
        assert!(room_in(Path::new("/no/such/folder")).is_none());
    }

    #[test]
    fn slow_aes_is_left_out_of_tls_1_3_only() {
        let names = |slow| -> Vec<String> {
            crypto(slow).cipher_suites.iter().map(|s| format!("{:?}", s.suite())).collect()
        };
        let (all, slow) = (names(false), names(true));
        let new: Vec<&String> = slow.iter().filter(|n| n.starts_with("TLS13")).collect();
        assert_eq!(new, ["TLS13_CHACHA20_POLY1305_SHA256"]);
        let old = |names: &[String]| names.iter().filter(|n| !n.starts_with("TLS13")).count();
        assert_eq!(old(&all), old(&slow));
        assert!(all.len() > slow.len() && old(&slow) > 0);
    }

    #[test]
    fn a_home_relative_folder_is_expanded() {
        assert_eq!(expand("~/Downloads"), home().join("Downloads"));
        assert_eq!(expand("/srv/x"), PathBuf::from("/srv/x"));
    }
}
