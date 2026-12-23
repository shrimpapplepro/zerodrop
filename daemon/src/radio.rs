//! The AWDL radio, leased from owlyd over the system bus. The lease lasts as
//! long as this process is on the bus, so a crash gives the adapter back.

use std::collections::{BTreeSet, HashMap};
use std::net::Ipv6Addr;
use std::time::Duration;

use futures_util::StreamExt;
use owly_airdrop::proto::mdns::Burst;
use owly_awdl::MacAddr;
use serde_json::{Value, json};
use tokio::sync::{mpsc, watch};
use zbus::zvariant::OwnedValue;

use crate::ipc::{emit, log};

#[zbus::proxy(
    interface = "io.github.t4t5.Owly.Radio1",
    default_service = "io.github.t4t5.Owly",
    default_path = "/io/github/t4t5/Owly"
)]
trait Radio {
    fn probe(&self) -> zbus::Result<String>;
    fn acquire(&self, duration: u32) -> zbus::Result<(u64, HashMap<String, OwnedValue>)>;

    #[zbus(signal, name = "StateChanged")]
    fn radio_state(&self, lease: u64, state: String, reason: String) -> zbus::Result<()>;

    #[zbus(property)]
    fn peers(&self) -> zbus::Result<Vec<HashMap<String, OwnedValue>>>;
}

/// The link while the radio is up.
#[derive(Clone)]
pub struct Link {
    pub index: u32,
    pub address: Ipv6Addr,
    /// How the radio wants the mDNS announcement repeated.
    pub announce: Option<Burst>,
    radio: RadioProxy<'static>,
}

impl Link {
    fn new(d: &HashMap<String, OwnedValue>, radio: RadioProxy<'static>) -> Option<Link> {
        let announce = d
            .get("announce")
            .and_then(|v| <(u32, u32, u32)>::try_from(v.try_clone().ok()?).ok())
            .map(|(count, interval, pause)| Burst {
                count,
                interval: Duration::from_micros(interval.into()),
                pause: Duration::from_micros(pause.into()),
            });
        Some(Link {
            index: d.get("index")?.downcast_ref::<u32>().ok()?,
            address: d.get("address")?.downcast_ref::<String>().ok()?.parse().ok()?,
            announce,
            radio,
        })
    }

    /// The Apple devices the radio hears now.
    pub async fn peers(&self) -> Vec<MacAddr> {
        let peers = self.radio.peers().await.unwrap_or_default();
        peers
            .iter()
            .filter_map(|p| p.get("mac")?.downcast_ref::<String>().ok()?.parse().ok())
            .collect()
    }
}

/// Why the radio isn't up. `kind` is what the GUI acts on, `text` what it says.
struct Down {
    kind: &'static str,
    text: String,
}

impl Down {
    fn new(kind: &'static str, text: impl Into<String>) -> Self {
        Down { kind, text: text.into() }
    }
}

/// Keeps the radio up for as long as the daemon runs, publishing the link.
/// Without an adapter it waits for one to be plugged in.
pub async fn run(link: watch::Sender<Option<Link>>, mut retry: mpsc::Receiver<()>) {
    let mut said = String::new();
    loop {
        let before = interfaces();
        let down = session(&link, said.is_empty()).await;
        let was_up = link.send_replace(None).is_some();
        if was_up || down.text != said {
            emit(json!({"ev": "radio", "state": "down", "kind": down.kind, "text": down.text}));
            said = down.text.clone();
        }
        if was_up {
            // Let the adapter settle, or leave, before looking again.
            tokio::time::sleep(Duration::from_secs(1)).await;
            continue;
        }
        while retry.try_recv().is_ok() {}
        // An adapter plugged in shows up as a new interface. Anything else
        // is tried again now and then, or when the user asks.
        let patience = if down.kind == "busy" { 2 } else { 10 };
        for _ in 0..patience {
            tokio::select! {
                () = tokio::time::sleep(Duration::from_secs(2)) => {}
                asked = retry.recv() => {
                    if asked.is_none() { return; }
                    said.clear();
                    break;
                }
            }
            if interfaces() != before {
                // The driver needs a moment to load its firmware.
                tokio::time::sleep(Duration::from_millis(1500)).await;
                said.clear();
                break;
            }
        }
    }
}

fn interfaces() -> BTreeSet<String> {
    std::fs::read_dir("/sys/class/net")
        .map(|d| d.flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect())
        .unwrap_or_default()
}

/// One lease, from asking for it to its end. Returns why there's none now.
async fn session(link: &watch::Sender<Option<Link>>, announce: bool) -> Down {
    if announce {
        emit(json!({"ev": "radio", "state": "starting"}));
    }
    let conn = match zbus::Connection::system().await {
        Ok(conn) => conn,
        Err(e) => return Down::new("error", format!("The system bus can't be reached ({e}).")),
    };
    // Uncached: a property read right after a call must not lag behind it.
    let radio = match RadioProxy::builder(&conn)
        .cache_properties(zbus::proxy::CacheProperties::No)
        .build()
        .await
    {
        Ok(radio) => radio,
        Err(e) => return explain(&e),
    };
    let (Ok(mut states), Ok(mut owner)) =
        (radio.receive_radio_state().await, radio.inner().receive_owner_changed().await)
    else {
        return Down::new("error", "The radio service can't be watched.");
    };
    let report: Value = match radio.probe().await {
        Ok(text) => serde_json::from_str(&text).unwrap_or_default(),
        Err(e) => return explain(&e),
    };
    if let Some(problem) = report["missing"].as_array().and_then(|m| m.first()) {
        let say = problem["say"].as_str().or(problem.as_str()).unwrap_or("The Wi-Fi adapter can't be used.");
        return plug_in(say);
    }
    let (lease, dict) = match radio.acquire(0).await {
        Ok(lease) => lease,
        Err(e) => return explain(&e),
    };
    let Some(up) = Link::new(&dict, radio.clone()) else {
        return Down::new("error", "The radio service gave no link.");
    };
    emit(json!({
        "ev": "radio", "state": "up",
        "driver": report["driver"].as_str().unwrap_or_default(),
        "channel": report["channel"].as_u64().unwrap_or_default(),
    }));
    link.send_replace(Some(up));
    loop {
        tokio::select! {
            state = states.next() => {
                let Some(state) = state else {
                    return Down::new("error", "The radio service stopped.");
                };
                let Ok(args) = state.args() else { continue };
                if args.lease == lease && args.state == "idle" {
                    log(format!("radio lease ended: {}", args.reason));
                    return Down::new("lost", "The radio stopped. Is the adapter still plugged in?");
                }
            }
            change = owner.next() => {
                if change.is_none_or(|now| now.is_none()) {
                    return Down::new("lost", "The radio service stopped.");
                }
            }
        }
    }
}

/// owlyd's own words for a missing interface name the interface; what helps
/// is what to do about it.
fn plug_in(say: &str) -> Down {
    if say.contains("doesn't exist") || say.contains("no Wi-Fi interface") {
        Down::new("no_adapter", "Plug in the USB Wi-Fi adapter.")
    } else {
        Down::new("error", say)
    }
}

fn explain(e: &zbus::Error) -> Down {
    let (name, message) = match e {
        zbus::Error::MethodError(name, message, _) => {
            (name.as_str().to_string(), message.clone().unwrap_or_default())
        }
        zbus::Error::FDO(e) => (e.to_string(), e.to_string()),
        _ => (String::new(), e.to_string()),
    };
    log(format!("radio: {name}: {message}"));
    match name.rsplit('.').next().unwrap_or_default() {
        "NoRadio" => plug_in(&message),
        "Busy" | "NotNow" => Down::new("busy", message),
        "NotAuthorized" => Down::new("denied", "This user may not use the radio (polkit rule missing)."),
        _ if name.contains("ServiceUnknown") || name.contains("ServiceNotFound") => {
            Down::new("error", "The owly package isn't installed.")
        }
        _ => Down::new("error", message),
    }
}
