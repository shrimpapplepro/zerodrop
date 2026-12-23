/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "radio_setup.h"

#include "airdrop_service.h"
#include "logger.h"
#include "process.h"
#include "root_task.h"

#include <atomic>
#include <memory>
#include <string>
#include <thread>

#include <pwd.h>
#include <unistd.h>

namespace net::radio_setup {
namespace {

enum class Installed { Unknown, Fine, Outdated };

// Shared with the thread that finds out, which may outlive everything else.
std::shared_ptr<std::atomic<Installed>>& installed() {
    static auto answer = std::make_shared<std::atomic<Installed>>(Installed::Unknown);
    return answer;
}

std::string current_user() {
    if (const passwd* pw = getpwuid(getuid()); pw && pw->pw_name) return pw->pw_name;
    return {};
}

} // namespace

void check_installed() {
    // The version the script installs, from the script itself.
    std::string version = kSetupScript;
    version.erase(0, version.find("\nOWLY=") + 6);
    version.resize(version.find('\n'));
    std::thread([answer = installed(), version] {
        const bool older = run_quiet({"sh", "-c",
                                      "have=$(dpkg-query -W -f='${db:Status-Status} ${Version}' owly) && "
                                      "[ \"${have%% *}\" = installed ] && "
                                      "dpkg --compare-versions \"${have#* }\" lt \"$1\"",
                                      "sh", version}) == 0;
        if (older) LOG_INFO("the installed owly is older than {}", version);
        *answer = older ? Installed::Outdated : Installed::Fine;
    }).detach();
}

bool checked() {
    return *installed() != Installed::Unknown;
}

bool outdated() {
    return *installed() == Installed::Outdated;
}

void begin() {
    const bool works = Service::instance().state().radio == ServiceState::Radio::Up;
    const bool there = access("/usr/lib/owly/owlyd", X_OK) == 0;
    RootTask::Work work;
    work.script = kSetupScript;
    work.arguments = {current_user()};
    if (works) {
        work.question = "Update AirDrop's radio?";
        work.explanation = "A newer Owly: AirDrop starts three times faster. 3 MB, from ZeroDrop's GitHub page.";
        work.yes = "Update";
        work.purpose = "To update AirDrop's radio.";
        work.running = "Updating AirDrop's radio...";
        work.failed = "The update didn't finish";
    } else {
        work.question = "Set up AirDrop?";
        work.explanation = there && !outdated()
                               ? "Lets this app turn on the AirDrop radio, and sets up the USB Wi-Fi adapter."
                               : "AirDrop needs Owly, a small open-source system service. This installs it (3 MB, "
                                 "from ZeroDrop's GitHub page) and sets up the USB Wi-Fi adapter.";
        work.yes = "Set up";
        work.purpose = "To set up AirDrop.";
        work.running = "Setting up AirDrop...";
        work.failed = "Setup didn't finish";
    }
    work.without_sudo = "sudo is not installed. See the README for setting AirDrop up by hand.";
    work.done = [] {
        *installed() = Installed::Fine;
        Service::instance().refresh();
    };
    RootTask::instance().begin(std::move(work));
}

// Kept as one fixed string: sudo runs exactly this, and the only input is $1.
const char* const kSetupScript = R"SETUP(set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
user=${1:-}
case "$user" in ''|-*|*[!a-z0-9_-]*) echo 'Unexpected user name.' >&2; exit 2 ;; esac
id "$user" >/dev/null 2>&1 || { echo "No such user: $user" >&2; exit 2; }

# github.com/t4t5/owly at b611c30 with ZeroDrop's owly/patches, built for arm64
# by tools/build-owly.sh. A newer one, of anybody's, is left alone.
OWLY=0.5.0-1zerodrop3
OWLY_SHA256=3623efa29b634976c09eb42c5cab4639337072e12b7320689663a744657b8b6c
URL="https://github.com/shrimpapplepro/zerodrop/releases/download/owly-$OWLY/owly_${OWLY}_arm64.deb"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

have=$(dpkg-query -W -f='${db:Status-Status} ${Version}' owly 2>/dev/null || true)
if [ "${have%% *}" != installed ] || ! dpkg --compare-versions "${have#* }" ge "$OWLY"; then
  . /etc/os-release
  if [ "${ID:-}:${VERSION_CODENAME:-}:$(dpkg --print-architecture)" != debian:trixie:arm64 ]; then
    echo "ZeroDrop can set this up on 64-bit Debian 13 only, not on ${PRETTY_NAME:-this system}." >&2; exit 3
  fi
  # Pick a downloader before changing anything.
  if command -v curl >/dev/null 2>&1; then fetch=curl
  elif command -v wget >/dev/null 2>&1; then fetch=wget
  elif command -v python3 >/dev/null 2>&1; then fetch=python3
  else echo 'Needs curl, wget or python3 to download.' >&2; exit 4
  fi
  install_packages() {
    DEBIAN_FRONTEND=noninteractive apt-get -q install -y --no-install-recommends \
      -o DPkg::Lock::Timeout=120 -o Dpkg::Use-Pty=0 "$@" </dev/null
  }
  if [ ! -s /etc/ssl/certs/ca-certificates.crt ]; then
    # HTTPS can't be verified without these. Debian's own mirrors are plain
    # HTTP with signed packages, so apt can fetch them.
    echo 'STEP Installing ca-certificates'
    { apt-get -q update </dev/null && install_packages ca-certificates; } ||
      { echo 'Could not install ca-certificates, which HTTPS downloads need.' >&2; exit 1; }
  fi
  echo 'STEP Downloading Owly (3 MB)'
  deb="$tmp/owly_${OWLY}_arm64.deb"
  fail='Could not download from github.com. Check the internet connection.'
  case "$fetch" in
    curl) curl -fsSL --proto '=https' --tlsv1.2 --connect-timeout 20 --max-time 600 -o "$deb" "$URL" ||
            { echo "$fail" >&2; exit 1; } ;;
    wget) wget -q --https-only -T 60 -t 2 -O "$deb" "$URL" || { echo "$fail" >&2; exit 1; } ;;
    # urllib verifies the server certificate by default.
    python3) python3 -I -c 'import shutil, sys, urllib.request
with urllib.request.urlopen(sys.argv[1], timeout=60) as r, open(sys.argv[2], "wb") as f:
    shutil.copyfileobj(r, f)' "$URL" "$deb" 2>/dev/null || { echo "$fail" >&2; exit 1; } ;;
  esac
  echo "$OWLY_SHA256  $deb" | sha256sum -c --status ||
    { echo 'The download is not the file ZeroDrop expects. Nothing was installed.' >&2; exit 5; }

  echo 'STEP Installing Owly'
  chmod 755 "$tmp"
  if ! install_packages "$deb"; then
    # Something it needs comes from Debian, and the package lists are old.
    echo 'STEP Reading the package lists'
    apt-get -q update </dev/null
    echo 'STEP Installing Owly'
    install_packages "$deb"
  fi
  # After an update, the package leaves an owlyd that is in use running, and
  # this app is using it. The app connects to the new one by itself.
  systemctl try-restart owlyd.service 2>/dev/null || true
fi

# owlyd asks polkit who may use the radio. The launcher has no login session
# for polkit to recognise, so without this it wants a password every time.
echo "STEP Letting $user use AirDrop"
cat > "$tmp/rules" <<RULES
// Written by ZeroDrop: $user may turn on AirDrop's radio (Owly) without a password.
polkit.addRule(function(action, subject) {
    if (action.id == "io.github.t4t5.Owly.acquire" && subject.user == "$user") {
        return polkit.Result.YES;
    }
});
RULES
install -m 0644 "$tmp/rules" /etc/polkit-1/rules.d/49-zerodrop.rules

echo 'STEP Setting up the USB Wi-Fi adapter'
conf=/etc/owly/radio.toml
if ! grep -qs '^[[:space:]]*station[[:space:]]*=' "$conf"; then
  # The country decides which channels may be used: the one this device's Wi-Fi
  # is set to, else the time zone's. Not the kernel's current one (iw reg get),
  # which can be whatever the nearest router announces. With none, Owly uses that.
  country=$(raspi-config nonint get_wifi_country 2>/dev/null || true)
  case "$country" in [A-Z][A-Z]) ;; *)
    zone=$(readlink -f /etc/localtime 2>/dev/null | sed 's|^/usr/share/zoneinfo/||')
    country=$(awk -F '\t' -v z="$zone" '$3 == z { print $1; exit }' /usr/share/zoneinfo/zone.tab 2>/dev/null || true) ;;
  esac
  {
    echo '# Written by ZeroDrop.'
    echo 'station = "airdrop0"'
    case "$country" in [A-Z][A-Z]) grep -qs '^[[:space:]]*country[[:space:]]*=' "$conf" || echo "country = \"$country\"" ;; esac
    cat "$conf" 2>/dev/null || true
  } > "$tmp/radio.toml"
  install -d -m 0755 /etc/owly
  install -m 0644 "$tmp/radio.toml" "$conf"
fi
if grep -q '^[[:space:]]*station[[:space:]]*=[[:space:]]*"airdrop0"' "$conf"; then
  if ! grep -qs '^Name=airdrop0$' /etc/systemd/network/*.link; then
    cat > "$tmp/link" <<'LINK'
# Written by ZeroDrop: a USB Wi-Fi adapter is always called airdrop0, since
# wlan0 and wlan1 can swap at boot. /etc/owly/radio.toml names it.
[Match]
Type=wlan
Path=*-usb-*

[Link]
Name=airdrop0
LINK
    install -d -m 0755 /etc/systemd/network
    install -m 0644 "$tmp/link" /etc/systemd/network/10-zerodrop.link
  fi
  udevadm control --reload 2>/dev/null || true
  # One that is plugged in already keeps its old name until it is renamed.
  if [ ! -e /sys/class/net/airdrop0 ]; then
    for dev in /sys/class/net/*; do
      [ -e "$dev/phy80211" ] || continue
      [ "$(cat "$dev/type")" = 1 ] || continue
      case "$(readlink -f "$dev/device")" in */usb[0-9]*/*) ;; *) continue ;; esac
      ip link set "${dev##*/}" down
      ip link set "${dev##*/}" name airdrop0
      break
    done
  fi
fi
echo 'STEP Done'
)SETUP";

} // namespace net::radio_setup
