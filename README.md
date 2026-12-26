# ZeroDrop: AirDrop for the M5 CardputerZero

<img src="assets/images/zerodrop.png" width="96" align="right" alt="ZeroDrop icon">

Send files and links to iPhones, iPads and Macs nearby, and receive theirs, over
AirDrop. No app on the other device, no shared Wi-Fi network, no internet. A
300 MB file is on an iPhone next to it in 16 seconds; see Speed.

<p>
  <img src="docs/screenshots/receive.png" width="320" alt="Receive tab">
  <img src="docs/screenshots/send.png" width="320" alt="Send tab, with an iPhone, an iPad and a MacBook nearby">
</p>

Built on [Owly](https://github.com/t4t5/owly), which implements AirDrop and its
radio link (AWDL) for Linux. ZeroDrop uses a modified version of it; see The Owly
package.

## What it needs

- **A USB Wi-Fi adapter** that Owly supports; see Adapters. The CardputerZero's
  own Wi-Fi can't speak AWDL, and stays connected.
- **Owly's system service**, `owlyd`, which runs the radio. ZeroDrop offers to
  install it the first time it is opened.
- **On the iPhone or iPad, to receive from ZeroDrop:** Control Center > hold the
  Wi-Fi tile > AirDrop > **Everyone for 10 Minutes**. After that time it goes
  back by itself, and the device is no longer in ZeroDrop's list. Contacts Only
  needs an Apple Account on both sides, which this device doesn't have.

## Status

0.5.1, early. On a CardputerZero, sending and receiving work with a real iPhone
and with a Mac on macOS 27. iPads use the same AirDrop, but haven't been tried
yet.

### Speed

With an MT7612U adapter and the iPhone right next to it, a 300 MB file takes:

| | Time | Speed |
| --- | --- | --- |
| to the iPhone | 16.2 s | 18.5 MB/s |
| from the iPhone | 19.8 s | 15.2 MB/s |

That is close to what the SD card manages in a CardputerZero: it reads about
23 MB/s and writes 14 to 16. Further away it is slower; that has not been
measured. A Mac was slower too, in one test with another device busy on the same
channel: 3.6 MB/s to it and 5.5 MB/s from it. Other adapters keep Owly's own
settings, and haven't been tried.

## Installing

On the CardputerZero, with the package from the
[latest release](https://github.com/shrimpapplepro/zerodrop/releases/latest):

```bash
curl -fLO https://github.com/shrimpapplepro/zerodrop/releases/download/v0.5.1/ZeroDrop_0.5.1_m5stack1_arm64.deb
sudo apt install ./ZeroDrop_0.5.1_m5stack1_arm64.deb
```

If it doesn't show up in the launcher, restart that:
`systemctl --user restart APPLaunch.service`. To build the package yourself, see
Building.

**The first time it is opened**, ZeroDrop asks to set AirDrop up. This needs the
internet and your sudo password, once:

<img src="docs/screenshots/setup.png" width="320" alt="Set up AirDrop? It installs Owly and sets up the USB Wi-Fi adapter">

It runs one fixed script, `kSetupScript` in
[`src/net/radio_setup.cpp`](src/net/radio_setup.cpp), which

1. downloads Owly from this repository's
   [releases](https://github.com/shrimpapplepro/zerodrop/releases/tag/owly-0.5.0-1zerodrop3),
   checks its SHA-256 and installs it with `apt`;
2. writes `/etc/polkit-1/rules.d/49-zerodrop.rules`, so that your user may turn
   the AirDrop radio on (see Permissions);
3. gives a USB Wi-Fi adapter the fixed name `airdrop0`
   (`/etc/systemd/network/10-zerodrop.link`) and names it in
   `/etc/owly/radio.toml`, with the country this device's Wi-Fi is set to, or
   else your time zone's. It decides which channels are allowed, so correct
   `country` there if it is wrong.

What is already there is kept, including your own `radio.toml`. After an update
of ZeroDrop that comes with a newer Owly, it offers to run the script again.

If something goes wrong, `owly doctor` in a terminal says what is missing.

**Updates.** When it opens, but at most once a day, ZeroDrop asks GitHub for its
newest release and offers to install it:

<img src="docs/screenshots/update.png" width="320" alt="Update ZeroDrop? It downloads the new version from GitHub and starts it">

It downloads the package, compares its SHA-256 with the one GitHub lists,
installs it with `apt` and starts again. That is `kUpdateScript` in
[`src/net/app_update.cpp`](src/net/app_update.cpp), and it needs your sudo password
every time. `Update check` in Settings turns the daily look off; `OK` on `About`
looks right away.

**To undo it:**

```bash
sudo apt purge zerodrop owly
sudo rm -f /etc/polkit-1/rules.d/49-zerodrop.rules /etc/systemd/network/10-zerodrop.link /etc/owly/radio.toml
```

### Adapters

Setup names whichever USB Wi-Fi adapter is plugged in, so changing adapters needs
no new setup. Use one at a time. Whether it works depends on its chip:

| Chip | Driver | |
| --- | --- | --- |
| MediaTek MT7612U | `mt76x2u` | works; the one ZeroDrop is tested with |
| Realtek RTL8812BU | `rtw88_8822bu` | works with Owly; not tried here |
| Realtek RTL8852BU | `rtw89_8852bu` | off by default; needs `hostapd` |
| Realtek RTL8188FTV | `rtl8xxxu` | off by default; needs `hostapd`; 2.4 GHz only, slow |
| Atheros AR9271 | `ath9k_htc` | off by default; must itself be on a Wi-Fi network on channel 6 |
| Realtek RTL8821AU | `rtw88_8821au` | doesn't work |

This is from [Owly's list](https://github.com/t4t5/owly#supported-hardware), which
grows with each release. Owly refuses a chip that is off by default or that it
doesn't know. To try one anyway, add `allow_untested = true` to
`/etc/owly/radio.toml` and, if it needs it, `sudo apt install hostapd`.

**5 GHz networks in the launcher's Wi-Fi list** come from the adapter. While
ZeroDrop is closed, the system treats it as a second Wi-Fi card, and the list
shows what both cards hear. The CardputerZero's own Wi-Fi is 2.4 GHz only and
can't join those. While ZeroDrop is open, the adapter only does AirDrop.

### The Owly package

Owly publishes no arm64 package, so ZeroDrop downloads its own build. **It is
modified:** Owly 0.5.0 (commit `b611c30`) with the changes in
[`owly/patches`](owly/patches), which Owly's authors have not reviewed. Please
report problems with it [here](https://github.com/shrimpapplepro/zerodrop/issues),
not to Owly. The changes:

- On an MT7612U adapter, use an 80 MHz channel to an iPhone heard at -55 dBm or
  more, at a faster rate still from -50 dBm, and the original 20 MHz rate to one
  further away.
- On an MT7612U adapter, wait between frames for as long as 5 GHz asks. Linux
  leaves it at the longer waits of 2.4 GHz.
- On an MT7612U adapter, pack several packets into each Wi-Fi frame, and use the
  BBR congestion control, which copes better with the odd lost frame.
- Hand data to and from the radio many packets at a time, which takes about half
  the processor time.
- Start reliably when `wpa_supplicant` lets go of the adapter late. Before, the
  radio could come up on the wrong channel and see nobody.
- Start in 3 seconds instead of 10: tune the adapter once instead of twice, ask
  `wpa_supplicant` instead of giving it time, and don't wait for a country
  setting that Linux won't apply.
- Send a file while packing it, instead of packing a whole copy first.
- Receive a fifth AirDrop from the same Mac within a minute. Macs leave a
  connection open after each one, and the next was refused.
- Receive files from a Mac with accented letters in their names.

The last two only change the receiving side, which is part of ZeroDrop itself.
The package that setup downloads was built before them and doesn't need them.

In `/etc/owly/radio.toml`, `wide_tx_rate = "off"` turns the 80 MHz channel off,
and `tx_amsdu = false` the packing. To build the package yourself (Rust 1.88 or
newer and `dpkg-dev`, on arm64 Debian 13):

```bash
BUILD_HOST=user@builder tools/build-owly.sh      # dist/owly_0.5.0-1zerodrop3_arm64.deb
```

If a newer Owly than that is installed already, setup leaves it alone.

## Using it

Three tabs: `1` **Receive**, `2` **Send**, `3` **Settings**.

**Receive.** While the app is open, this device shows up in the share sheet of
Apple devices nearby. A request opens a card: `OK` accepts, `ESC` declines, and
35 seconds without an answer declines it. Files that don't fit on the disk are
declined at once. The rest goes to `~/Downloads`; a name that is taken gets a
number. `OK` on an entry shows its details, `DEL` clears the list.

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

**Settings.** Device name, auto accept, the folder to save to, dark mode, and
whether to look for updates. Auto accept takes files from *anyone* in range;
sender names can't be verified.

<img src="docs/screenshots/settings.png" width="320" alt="Settings tab">

`ESC` goes back or cancels a transfer. Hold it to leave the app.

## Permissions

The app and its daemon run as the normal user. `owlyd`, from the `owly` package,
is the only part with network privileges. It asks polkit who may use the radio, and
the launcher has no login session for polkit to recognise, so the rule that setup
writes names your user, for that one action.

Setup and updates are the only things that run as root, and only after you confirm
them. The password goes straight to `sudo` and is not kept.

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
| `owly/patches/` | the changes to Owly; `tools/get-owly.sh` fetches it and applies them |
| `daemon/examples/send-to.rs` | sends to one address, to test receiving without an Apple device |
| `tools/fake-daemon.py` | a stand-in daemon, to see every screen without a radio |
| `~/.config/zerodrop/` | settings, this device's TLS identity, `daemon.log` |

## Building

The package is built on an arm64 Debian 13 machine with Rust and Docker (a
Raspberry Pi 4 or 5 will do), reached over SSH from any computer.

```bash
BUILD_HOST=user@builder tools/build-deb.sh           # dist/*.deb, on arm64 Debian 13
tools/get-owly.sh && (cd daemon && cargo test)       # on Linux
HOST=user@builder tools/test-setup-script.sh         # the setup script, in containers
HOST=user@builder tools/test-update-script.sh        # the update script, likewise

# simulator on a Mac
cmake --preset darwin-arm64 -DZERODROP_DAEMON_BINARY=$PWD/tools/fake-daemon.py
cmake --build --preset darwin-arm64-dbg && build/darwin-arm64/Debug/zerodrop
```

## License

MIT; see `LICENSE`, `NOTICE` and `licenses/`. AirDrop, iPhone, iPad and Mac are trademarks of
Apple Inc. This is an unofficial community app, not affiliated with or endorsed by
Apple, Owly or M5Stack.
