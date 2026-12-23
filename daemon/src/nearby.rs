//! Who can receive: asks every Apple device the radio hears, and every
//! receiver announced over mDNS, for its name. Runs only while the Send tab
//! is open or something is being sent; otherwise it sleeps.

use std::collections::{HashMap, HashSet};
use std::net::SocketAddrV6;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use owly_airdrop::driver::mdns::{Browse, Mdns};
use owly_airdrop::driver::sender::Sender;
use owly_airdrop::proto::ble::Advert;
use owly_airdrop::proto::mdns::{BrowseEvent, RECEIVER_FLAGS, SUPPORTS_DVZIP};
use owly_airdrop::proto::sender::{Config, Receiver};
use serde_json::{Value, json};
use tokio::sync::{oneshot, watch};
use tokio::task::JoinSet;

use crate::bluez::{BluezAdvertiser, Registration};
use crate::ipc::{emit, log};
use crate::radio::Link;
use crate::receive::own_id;
use crate::util::{clean, or_unknown};

/// The port Apple's receivers listen on.
const AIRDROP_PORT: u16 = 8770;
const TICK: Duration = Duration::from_millis(700);
const DISCOVER_LIMIT: Duration = Duration::from_secs(4);
/// Kept on this long after the Send tab closes, so picking a file or typing a
/// text doesn't start the search over.
const LINGER: Duration = Duration::from_secs(20);
/// A device that hasn't answered for this long is gone.
const FORGET: Duration = Duration::from_secs(25);
/// For BlueZ to start or stop advertising.
const ADVERT_LIMIT: Duration = Duration::from_secs(3);
/// Between two tries to advertise, when Bluetooth doesn't work.
const ADVERT_RETRY: Duration = Duration::from_secs(30);

#[derive(Clone, Copy, Default, PartialEq, Eq, Debug)]
pub struct Activity {
    pub browse: bool,
    /// A send is looking for its receiver, or waiting for an answer.
    pub sending: bool,
    /// Files are moving: the air is theirs.
    pub uploading: bool,
}

#[derive(Clone, Debug)]
pub struct Device {
    pub key: String,
    pub alias: String,
    pub model: String,
    pub addr: SocketAddrV6,
    pub flags: u32,
    pub seen: Instant,
}

#[derive(Default)]
pub struct Nearby {
    devices: Mutex<Vec<Device>>,
    last: Mutex<Value>,
}

impl Nearby {
    pub fn get(&self, key: &str) -> Option<Device> {
        self.devices.lock().unwrap().iter().find(|d| d.key == key).cloned()
    }

    fn clear(&self) {
        self.devices.lock().unwrap().clear();
    }

    /// Apple devices change their AWDL address often, so a device is known by
    /// its name, and a new address replaces the old one.
    fn upsert(&self, receiver: Receiver, addr: SocketAddrV6, flags: u32) {
        let alias = or_unknown(clean(&receiver.computer_name, 64));
        let model = clean(receiver.model_name.as_deref().unwrap_or_default(), 32);
        let key = format!("{alias}|{model}");
        let mut devices = self.devices.lock().unwrap();
        match devices.iter_mut().find(|d| d.key == key) {
            Some(d) => {
                (d.addr, d.flags, d.seen) = (addr, flags, Instant::now());
            }
            None => devices.push(Device { key, alias, model, addr, flags, seen: Instant::now() }),
        }
    }

    fn prune(&self) {
        self.devices.lock().unwrap().retain(|d| d.seen.elapsed() < FORGET);
    }

    /// Nobody was asked for a while, so nobody can have failed to answer.
    fn nobody_left(&self) {
        for device in self.devices.lock().unwrap().iter_mut() {
            device.seen = Instant::now();
        }
    }

    /// Tells the GUI, if anything it shows has changed.
    fn publish(&self, hidden: usize) {
        let list: Vec<Value> = self
            .devices
            .lock()
            .unwrap()
            .iter()
            .map(|d| json!({"fp": d.key, "alias": d.alias, "model": friendly_model(&d.model), "type": kind(&d.model, &d.alias)}))
            .collect();
        let event = json!({"ev": "devices", "list": list, "hidden": hidden});
        let mut last = self.last.lock().unwrap();
        if *last != event {
            *last = event.clone();
            emit(event);
        }
    }
}

/// `iPhone18,2` means little to anyone: the family is enough.
fn friendly_model(model: &str) -> String {
    for family in ["iPhone", "iPad", "iPod", "MacBook", "iMac", "Mac"] {
        if model.starts_with(family) {
            return family.into();
        }
    }
    model.into()
}

fn kind(model: &str, alias: &str) -> &'static str {
    let has = |word: &str| model.contains(word) || alias.contains(word);
    if ["iPhone", "iPad", "iPod"].iter().any(|w| has(w)) {
        "mobile"
    } else if has("iMac") || has("Mac mini") || has("Mac Studio") {
        "desktop"
    } else if has("Mac") {
        "laptop"
    } else if model.contains("Linux") {
        "headless"
    } else {
        // Macs don't say what they are, and may be called anything.
        "unknown"
    }
}

enum Answer {
    Listed(Receiver),
    /// It answered, or refused, without a name: Contacts Only, or locked.
    Hidden,
}

#[derive(Clone, Copy)]
struct Tried {
    first: Instant,
    last: Instant,
    listed: bool,
}

/// The BLE advert that wakes Apple receivers.
#[derive(Default)]
struct Wake {
    advert: Option<Registration>,
    failed: Option<Instant>,
    warned: bool,
}

impl Wake {
    async fn set(&mut self, on: bool) {
        if !on {
            self.failed = None;
            if let Some(advert) = self.advert.take() {
                // Before the next one starts, but not forever if BlueZ hangs.
                let _ = tokio::time::timeout(ADVERT_LIMIT, advert.withdraw()).await;
            }
            return;
        }
        if self.advert.is_some() || self.failed.is_some_and(|t| t.elapsed() < ADVERT_RETRY) {
            return;
        }
        let started = async {
            let mut tag = [0; 3];
            getrandom::fill(&mut tag).map_err(|e| std::io::Error::other(e.to_string()))?;
            BluezAdvertiser::new().await?.advertise(Advert::anonymous(tag)).await
        };
        match tokio::time::timeout(ADVERT_LIMIT, started).await {
            Ok(Ok(registration)) => (self.advert, self.failed) = (Some(registration), None),
            // Receivers that are already listening are still found without it.
            failed => {
                self.failed = Some(Instant::now());
                if !std::mem::replace(&mut self.warned, true) {
                    let why = match failed {
                        Ok(Err(e)) => e.to_string(),
                        _ => "BlueZ didn't answer".into(),
                    };
                    log(format!("no Bluetooth wake-up, iPhones may stay asleep: {why}"));
                }
            }
        }
    }
}

/// Searches whenever it's wanted, until `stop` is dropped. Then it takes the
/// advert back, and turns Bluetooth off again if it was off before.
pub async fn run(
    nearby: Arc<Nearby>,
    name: String,
    mut link: watch::Receiver<Option<Link>>,
    mut activity: watch::Receiver<Activity>,
    mut refresh: tokio::sync::mpsc::Receiver<()>,
    mut stop: oneshot::Receiver<()>,
) {
    let mut wake = Wake::default();
    let mut idle_since: Option<Instant> = None;
    let mut scanning = false;
    'links: loop {
        // One link: everything learnt on it is forgotten with it.
        let Some(up) = link.borrow_and_update().clone() else {
            wake.set(false).await;
            nearby.clear();
            nearby.publish(0);
            if std::mem::take(&mut scanning) {
                emit(json!({"ev": "scan", "active": false}));
            }
            tokio::select! {
                r = link.changed() => if r.is_err() { break },
                _ = &mut stop => break,
            }
            continue;
        };
        let Ok(sender) = Sender::new(Config::new(name.clone(), own_id(&up))).map(Arc::new) else {
            log("could not set up TLS for sending");
            break;
        };
        let mut tried: HashMap<SocketAddrV6, Tried> = HashMap::new();
        let mut asking: HashSet<SocketAddrV6> = HashSet::new();
        let mut asks: JoinSet<(SocketAddrV6, u32, Answer)> = JoinSet::new();
        let mut announced: HashMap<String, (SocketAddrV6, u32)> = HashMap::new();
        let mut browse: Option<Browse> = None;
        let mut uploading = false;
        loop {
            let now = *activity.borrow_and_update();
            if std::mem::replace(&mut uploading, now.uploading) && !now.uploading {
                nearby.nobody_left();
            }
            let wanted = now.browse || now.sending;
            if wanted {
                idle_since = None;
            } else {
                idle_since.get_or_insert_with(Instant::now);
            }
            let on = idle_since.is_none_or(|t| t.elapsed() < LINGER);
            wake.set(on).await;
            if on != scanning {
                scanning = on;
                emit(json!({"ev": "scan", "active": on}));
            }
            if !on {
                browse = None;
                nearby.prune();
                nearby.publish(0);
                // Asleep until something wants receivers again.
                tokio::select! {
                    r = activity.changed() => if r.is_err() { break 'links },
                    r = link.changed() => { if r.is_err() { break 'links } break }
                    r = refresh.recv() => if r.is_none() { break 'links },
                    _ = &mut stop => break 'links,
                }
                continue;
            }

            if !now.uploading {
                if browse.is_none() {
                    browse = Mdns::new(up.index).browse().await.ok();
                }
                if let Some(browse) = &mut browse {
                    while let Ok(event) = browse.events.try_recv() {
                        match event {
                            BrowseEvent::Found(f) if f.addr != up.address => {
                                let addr = SocketAddrV6::new(f.addr, f.port, 0, up.index);
                                announced.insert(f.instance, (addr, f.flags));
                            }
                            BrowseEvent::Found(_) => {}
                            BrowseEvent::Lost(instance) => {
                                announced.remove(&instance);
                            }
                        }
                    }
                }
                let heard: Vec<SocketAddrV6> = up
                    .peers()
                    .await
                    .into_iter()
                    .map(|mac| SocketAddrV6::new(mac.link_local(), AIRDROP_PORT, 0, up.index))
                    .collect();
                // Apple receivers take DVZip; the radio's peer list has no
                // TXT record to say so.
                let mut targets: HashMap<SocketAddrV6, u32> =
                    heard.iter().map(|a| (*a, RECEIVER_FLAGS | SUPPORTS_DVZIP)).collect();
                targets.extend(announced.values().copied());
                tried.retain(|addr, _| targets.contains_key(addr));
                for (&addr, &flags) in targets.iter().take(24) {
                    let due = tried.get(&addr).is_none_or(|t| {
                        t.last.elapsed() > Duration::from_millis(if t.listed { 8000 } else { 1500 })
                    });
                    if !due || !asking.insert(addr) {
                        continue;
                    }
                    let sender = sender.clone();
                    asks.spawn(async move {
                        let answer = match tokio::time::timeout(DISCOVER_LIMIT, sender.discover(addr)).await {
                            Ok(Ok(Some(receiver))) => Answer::Listed(receiver),
                            _ => Answer::Hidden,
                        };
                        (addr, flags, answer)
                    });
                }
                nearby.prune();
                // Heard for a while and still nameless.
                let hidden = heard
                    .iter()
                    .filter(|a| tried.get(a).is_some_and(|t| !t.listed && t.first.elapsed() > Duration::from_secs(5)))
                    .count();
                nearby.publish(hidden);
            }

            tokio::select! {
                () = tokio::time::sleep(TICK) => {}
                Some(Ok((addr, flags, answer))) = asks.join_next(), if !asks.is_empty() => {
                    asking.remove(&addr);
                    let now = Instant::now();
                    let entry = tried.entry(addr).or_insert(Tried { first: now, last: now, listed: false });
                    entry.last = now;
                    entry.listed = matches!(answer, Answer::Listed(_));
                    if let Answer::Listed(receiver) = answer {
                        nearby.upsert(receiver, addr, flags);
                    }
                }
                r = activity.changed() => if r.is_err() { break 'links },
                r = link.changed() => { if r.is_err() { break 'links } break }
                r = refresh.recv() => {
                    if r.is_none() { break 'links }
                    tried.clear();
                    nearby.clear();
                }
                _ = &mut stop => break 'links,
            }
        }
    }
    wake.set(false).await;
}

#[cfg(test)]
mod tests {
    use super::*;

    fn receiver(name: &str, model: &str) -> Receiver {
        Receiver { computer_name: name.into(), model_name: Some(model.into()), record: None }
    }

    #[test]
    fn a_device_keeps_its_row_when_its_address_changes() {
        let nearby = Nearby::default();
        let at = |n| SocketAddrV6::new(std::net::Ipv6Addr::new(0xfe80, 0, 0, 0, 0, 0, 0, n), 8770, 0, 7);
        nearby.upsert(receiver("Phone", "iPhone18,2"), at(1), 1);
        nearby.upsert(receiver("Laptop", "MacBookPro18,1"), at(2), 1);
        nearby.upsert(receiver("Phone", "iPhone18,2"), at(3), 1);
        let devices = nearby.devices.lock().unwrap().clone();
        assert_eq!(devices.len(), 2);
        assert_eq!((devices[0].alias.as_str(), devices[0].addr), ("Phone", at(3)));
    }

    #[test]
    fn models_become_families_and_icons() {
        assert_eq!(friendly_model("iPhone18,2"), "iPhone");
        assert_eq!(friendly_model("MacBookPro18,1"), "MacBook");
        assert_eq!(friendly_model("Linux"), "Linux");
        assert_eq!(kind("iPad16,3", ""), "mobile");
        assert_eq!(kind("Mac14,2", ""), "laptop");
        assert_eq!(kind("", "Someone's MacBook"), "laptop");
        assert_eq!(kind("iMac21,1", ""), "desktop");
        assert_eq!(kind("Linux", ""), "headless");
        assert_eq!(kind("", "Studio"), "unknown");
    }

    #[test]
    fn nobody_is_forgotten_for_not_being_asked() {
        let nearby = Nearby::default();
        let at = SocketAddrV6::new(std::net::Ipv6Addr::LOCALHOST, 8770, 0, 7);
        nearby.upsert(receiver("Phone", "iPhone18,2"), at, 1);
        let Some(long_ago) = Instant::now().checked_sub(FORGET * 2) else { return };
        nearby.devices.lock().unwrap()[0].seen = long_ago;
        nearby.nobody_left();
        nearby.prune();
        assert!(nearby.get("Phone|iPhone18,2").is_some());
        nearby.devices.lock().unwrap()[0].seen = long_ago;
        nearby.prune();
        assert!(nearby.get("Phone|iPhone18,2").is_none());
    }
}
