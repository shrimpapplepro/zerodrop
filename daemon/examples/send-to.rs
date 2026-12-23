//! Sends files or a link to one AirDrop receiver by address: for testing this
//! daemon's receiving side without an Apple device.
//!
//!     send-to '[fe80::1%7]:8771' FILE... | URL
//!
//! The scope must be an interface index. Run on the same machine, the daemon's
//! own awdl0 address works.

use std::path::PathBuf;

use owly_airdrop::driver::sender::{Event, Payload, Sender};
use owly_airdrop::proto::mdns::{RECEIVER_FLAGS, SUPPORTS_DVZIP};
use owly_airdrop::proto::sender::Config;

#[tokio::main]
async fn main() {
    #[allow(deprecated)]
    let _ = rustls::crypto::ring::default_provider().install_default();
    let mut args = std::env::args().skip(1);
    let addr = args.next().expect("address").parse().expect("[address%index]:port");
    let what: Vec<String> = args.collect();
    let payload = if what.iter().all(|w| w.starts_with("http")) {
        Payload::Urls(what)
    } else {
        Payload::Files(what.iter().map(PathBuf::from).collect())
    };
    let sender = Sender::new(Config::new("Test Sender", "0123456789ab")).expect("TLS");
    match sender.discover(addr).await {
        Ok(Some(r)) => println!("receiver: {} ({:?})", r.computer_name, r.model_name),
        other => println!("discover: {other:?}"),
    }
    let (events, mut updates) = tokio::sync::mpsc::unbounded_channel();
    tokio::spawn(async move {
        while let Some(event) = updates.recv().await {
            if matches!(event, Event::Accepted) {
                println!("accepted");
            }
        }
    });
    let started = std::time::Instant::now();
    let outcome = sender.send(addr, &payload, RECEIVER_FLAGS | SUPPORTS_DVZIP, Some(events)).await;
    println!("{outcome:?} after {:.1} s", started.elapsed().as_secs_f32());
}
