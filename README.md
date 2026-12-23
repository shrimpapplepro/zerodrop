# ZeroDrop: AirDrop for the M5 CardputerZero

Send files and links to iPhones, iPads and Macs nearby, and receive theirs, over
AirDrop. No app on the other device, no shared Wi-Fi network, no internet.

<p>
  <img src="docs/screenshots/receive.png" width="320" alt="Receive tab">
  <img src="docs/screenshots/send.png" width="320" alt="Send tab, with an iPhone, an iPad and a MacBook nearby">
</p>

Built on [Owly](https://github.com/t4t5/owly), which implements AirDrop and its
radio link (AWDL) for Linux.

## What it needs

- **A USB Wi-Fi adapter.** The CardputerZero's own Wi-Fi can't speak AWDL.
  Tested with a Comfast adapter on the MediaTek MT7612U chip (`0e8d:7612`); see
  Owly's list for others. The built-in Wi-Fi stays connected.
- **The `owly` package**, 0.5.0 or newer: its service, `owlyd`, runs the radio.
  Not in Debian; see Installing.
- **On the iPhone or iPad, to receive from ZeroDrop:** Control Center > hold the
  Wi-Fi tile > AirDrop > **Everyone for 10 Minutes**. Contacts Only needs an
  Apple Account on both sides, which this device doesn't have.

## Status

0.1.0, early. On a CardputerZero, sending to a real iPhone works. Receiving is
tested with this repository's own test sender (accept, decline, cancel, links,
folders, a 63 MB file), but not yet from an Apple device.

## Installing

There are no ready-made packages yet: build both on arm64 Debian 13 (a Raspberry
Pi 4 or 5 will do), then install them on the CardputerZero.

**1. Owly.** With Rust 1.88 or newer and `dpkg-dev`:

```bash
git clone https://github.com/t4t5/owly && cd owly
git checkout b611c3024924cf9fa20a048dfeaaafd3ce1e39c2   # the commit ZeroDrop is built on
packaging/package.sh deb                                # owly_0.5.0-1_arm64.deb
```

**2. ZeroDrop.** From any computer with SSH access to that machine, which needs
Rust and Docker:

```bash
BUILD_HOST=user@builder tools/build-deb.sh              # dist/ZeroDrop_*.deb
```

**3. On the CardputerZero:**

```bash
sudo apt install ./owly_0.5.0-1_arm64.deb ./ZeroDrop_0.1.0_m5stack1_arm64.deb
systemctl --user restart APPLaunch.service
```

**4. Point Owly at the adapter.** `wlan0` and `wlan1` can swap at boot, so give
the adapter a fixed name in `/etc/systemd/network/10-airdrop.link`, with its own
address from `ip link`:

```ini
[Match]
MACAddress=00:11:22:33:44:55
[Link]
Name=airdrop0
```

Name it, and your country, in `/etc/owly/radio.toml`, then plug the adapter in again:

```toml
station = "airdrop0"
country = "US"
```

`owly doctor` says whether everything is ready.

## Using it

Three tabs: `1` **Receive**, `2` **Send**, `3` **Settings**.

**Receive.** While the app is open, this device shows up in the share sheet of
Apple devices nearby. A request opens a card: `OK` accepts, `ESC` declines, and
35 seconds without an answer declines it. Files go to `~/Downloads`; a name that
is taken gets a number. `OK` on an entry shows its details, `DEL` clears the list.

<img src="docs/screenshots/request.png" width="320" alt="A request: Test iPhone wants to send 2 files">

**Send.** Pick something, then a device:

| Key | |
| --- | --- |
| `P` | pick files or folders (`SPC` marks several, `S` selects) |
| `T` | type a link or a text |
| `OK` | send to the highlighted device |
| `R` | look again |
| `DEL` | clear the selection |

A link opens on the other device. AirDrop has no plain text, so any other text
arrives as a `.txt` file. "N not visible to everyone" counts Apple devices that
are in range but don't show themselves.

<p>
  <img src="docs/screenshots/text.png" width="320" alt="Typing a link">
  <img src="docs/screenshots/sending.png" width="320" alt="Sending, with progress and speed">
</p>

**Settings.** Device name, auto accept, the folder to save to, dark mode.
Auto accept takes files from *anyone* in range; sender names can't be verified.

<img src="docs/screenshots/settings.png" width="320" alt="Settings tab">

`ESC` goes back or cancels a transfer. Hold it to leave the app.

## Permissions

The app and its daemon run as the normal user. `owlyd`, from the `owly` package,
is the only part with network privileges. The launcher has no login session, so
polkit would ask for an administrator's password each time; the package installs
`/usr/share/polkit-1/rules.d/49-zerodrop.rules`, which lets members of the
`netdev` group turn the AirDrop radio on. That group can already manage Wi-Fi.

## How it works

```
zerodrop (LVGL, C++)  <- JSON lines ->  zerodrop-daemon (Rust)  <- D-Bus ->  owlyd
screens, keys                           AirDrop: owly-airdrop                AWDL radio
```

The daemon lives as long as the app and leases the radio from `owlyd` for that
time. It looks for receivers only while the Send tab is open. Unplugging the
adapter is fine: the app says so and carries on once it is back.

| Path | |
| --- | --- |
| `src/` | the app: LVGL 9.5, MVVM, from M5Stack's CardputerZero Template |
| `daemon/` | the AirDrop side; `src/ipc.rs` is the wire |
| `daemon/examples/send-to.rs` | sends to one address, to test receiving without an Apple device |
| `tools/fake-daemon.py` | a stand-in daemon, to see every screen without a radio |
| `~/.config/zerodrop/` | settings, this device's TLS identity, `daemon.log` |

## Building

```bash
BUILD_HOST=user@builder tools/build-deb.sh           # dist/*.deb, on arm64 Debian 13
(cd daemon && cargo test)                            # on Linux

# simulator on a Mac
cmake --preset darwin-arm64 -DZERODROP_DAEMON_BINARY=$PWD/tools/fake-daemon.py
cmake --build --preset darwin-arm64-dbg && build/darwin-arm64/Debug/zerodrop
```

## License

MIT; see `LICENSE`, `NOTICE` and `licenses/`. AirDrop, iPhone, iPad and Mac are trademarks of
Apple Inc. This is an unofficial community app, not affiliated with or endorsed by
Apple, Owly or M5Stack.
