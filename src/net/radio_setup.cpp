/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "radio_setup.h"

#include "airdrop_service.h"
#include "logger.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#include <pwd.h>
#include <sys/wait.h>
#include <unistd.h>

namespace net {
namespace {

constexpr std::size_t kMaxPasswordChars = 128;
constexpr std::size_t kMaxLineChars = 120;

std::string current_user() {
    if (const passwd* pw = getpwuid(getuid()); pw && pw->pw_name) return pw->pw_name;
    return {};
}

bool on_path(const char* name) {
    const char* path = std::getenv("PATH");
    std::string dirs = path && *path ? path : "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
    std::size_t start = 0;
    while (start <= dirs.size()) {
        const auto end = std::min(dirs.find(':', start), dirs.size());
        const std::string dir = dirs.substr(start, end - start);
        if (!dir.empty() && access((dir + "/" + name).c_str(), X_OK) == 0) return true;
        start = end + 1;
    }
    return false;
}

int run_quiet(const std::vector<std::string>& argv) {
    const pid_t pid = fork();
    if (pid == 0) {
        std::vector<char*> args;
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        freopen("/dev/null", "r", stdin);
        freopen("/dev/null", "w", stdout);
        freopen("/dev/null", "w", stderr);
        execvp(args[0], args.data());
        _exit(127);
    }
    if (pid < 0) return -1;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

} // namespace

// The sudo child: password on stdin with -k (never cached), output read line
// by line so the screen can show progress while apt runs.
struct Setup::Job {
    enum class State { Running, Succeeded, Failed, BadPassword };
    std::atomic<State> state{State::Running};
    std::mutex mutex;
    std::string step;
    std::string detail;
    std::string tail;  // last lines, for the failure message
    bool updated = false;

    void line(std::string text) {
        if (const auto cr = text.rfind('\r'); cr != std::string::npos) text = text.substr(cr + 1);
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.pop_back();
        if (text.empty()) return;
        if (text.size() > kMaxLineChars) text.resize(kMaxLineChars);
        std::lock_guard<std::mutex> lock(mutex);
        if (text.rfind("STEP ", 0) == 0) {
            step = text.substr(5);
            detail.clear();
        } else {
            detail = text;
        }
        tail += text + "\n";
        if (tail.size() > 4096) tail.erase(0, tail.size() - 4096);
        updated = true;
    }

    static void run(const std::shared_ptr<Job>& self, Sudo mode, std::string password, std::string user) {
        std::vector<std::string> argv;
        const bool send_password = mode == Sudo::NeedsPassword;
        if (mode != Sudo::AlreadyRoot) {
            argv = {"sudo"};
            if (send_password) argv.insert(argv.end(), {"-S", "-k", "-p", ""});
            else argv.push_back("-n");
            argv.push_back("--");
        }
        argv.insert(argv.end(), {"/bin/sh", "-c", kSetupScript, "sh", user});

        int out_pipe[2];
        int in_pipe[2];
        if (pipe(out_pipe) != 0) {
            self->state = State::Failed;
            return;
        }
        if (pipe(in_pipe) != 0) {
            close(out_pipe[0]);
            close(out_pipe[1]);
            self->state = State::Failed;
            return;
        }
        std::vector<char*> cargs;
        for (auto& arg : argv) cargs.push_back(arg.data());
        cargs.push_back(nullptr);

        const pid_t pid = fork();
        if (pid == 0) {
            setsid();
            setenv("LC_ALL", "C.UTF-8", 1);
            dup2(in_pipe[0], STDIN_FILENO);
            dup2(out_pipe[1], STDOUT_FILENO);
            dup2(out_pipe[1], STDERR_FILENO);
            const long max_fd = sysconf(_SC_OPEN_MAX);
            for (int fd = 3; fd < (max_fd > 0 ? max_fd : 1024); ++fd) close(fd);
            execvp(cargs[0], cargs.data());
            _exit(127);
        }
        close(out_pipe[1]);
        close(in_pipe[0]);
        if (pid < 0) {
            close(out_pipe[0]);
            close(in_pipe[1]);
            self->state = State::Failed;
            return;
        }
        if (send_password) {
            password.push_back('\n');
            (void)!write(in_pipe[1], password.data(), password.size());
        }
        std::fill(password.begin(), password.end(), '\0');
        close(in_pipe[1]);

        std::string partial;
        std::string all;
        char buf[1024];
        for (;;) {
            const ssize_t n = read(out_pipe[0], buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            all.append(buf, static_cast<std::size_t>(n));
            if (all.size() > 8192) all.erase(0, all.size() - 8192);
            partial.append(buf, static_cast<std::size_t>(n));
            std::size_t newline;
            while ((newline = partial.find('\n')) != std::string::npos) {
                self->line(partial.substr(0, newline));
                partial.erase(0, newline + 1);
            }
        }
        if (!partial.empty()) self->line(partial);
        close(out_pipe[0]);
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        const int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128;

        if (send_password && (all.find("incorrect password") != std::string::npos ||
                              all.find("Sorry, try again") != std::string::npos ||
                              all.find("no password was provided") != std::string::npos)) {
            self->state = State::BadPassword;
        } else {
            self->state = code == 0 ? State::Succeeded : State::Failed;
        }
    }
};

Setup& Setup::instance() {
    static Setup setup;
    return setup;
}

Setup::Setup() {
    lv_subject_init_int(&revision_, 0);
}

void Setup::bump() {
    lv_subject_set_int(&revision_, ++revision_value_);
}

bool Setup::owly_installed() {
    return access("/usr/lib/owly/owlyd", X_OK) == 0;
}

void Setup::check_installed() {
    // The version the script installs, from the script itself.
    std::string version = kSetupScript;
    version.erase(0, version.find("\nOWLY=") + 6);
    version.resize(version.find('\n'));
    std::thread([outdated = outdated_, version] {
        *outdated = run_quiet({"sh", "-c",
                               "have=$(dpkg-query -W -f='${db:Status-Status} ${Version}' owly) && "
                               "[ \"${have%% *}\" = installed ] && dpkg --compare-versions \"${have#* }\" lt \"$1\"",
                               "sh", version}) == 0;
        if (*outdated) LOG_INFO("the installed owly is older than {}", version);
    }).detach();
}

Setup::Sudo Setup::probe_sudo() {
    if (geteuid() == 0) return Sudo::AlreadyRoot;
    if (!on_path("sudo")) return Sudo::Unavailable;
    return run_quiet({"sudo", "-n", "true"}) == 0 ? Sudo::NoPassword : Sudo::NeedsPassword;
}

void Setup::begin() {
    if (stage_ == Stage::Running) return;
    error_.clear();
    bad_password_ = false;
    // Probe now so the Confirm screen can say whether a password will be asked.
    sudo_ = probe_sudo();
    stage_ = Stage::Confirm;
    bump();
}

void Setup::confirm() {
    if (stage_ != Stage::Confirm) return;
    sudo_ = probe_sudo();
    if (sudo_ == Sudo::Unavailable) {
        error_ = "sudo is not installed. See the README for setting AirDrop up by hand.";
        stage_ = Stage::Failed;
        bump();
        return;
    }
    if (sudo_ == Sudo::NeedsPassword) {
        password_.clear();
        stage_ = Stage::Password;
        bump();
        return;
    }
    run({});
}

void Setup::type(char c) {
    if (stage_ != Stage::Password || password_.size() >= kMaxPasswordChars) return;
    password_.push_back(c);
    bad_password_ = false;
    bump();
}

void Setup::backspace() {
    if (stage_ != Stage::Password || password_.empty()) return;
    password_.pop_back();
    bump();
}

void Setup::submit() {
    if (stage_ != Stage::Password || password_.empty()) return;
    std::string password = password_;
    std::fill(password_.begin(), password_.end(), '\0');
    password_.clear();
    run(std::move(password));
}

void Setup::cancel() {
    if (stage_ == Stage::Running || stage_ == Stage::Idle) return;
    std::fill(password_.begin(), password_.end(), '\0');
    password_.clear();
    error_.clear();
    bad_password_ = false;
    stage_ = Stage::Idle;
    bump();
}

void Setup::run(std::string password) {
    job_ = std::make_shared<Job>();
    step_ = "Starting";
    LOG_INFO("setup started");
    detail_.clear();
    error_.clear();
    bad_password_ = false;
    stage_ = Stage::Running;
    std::thread(Job::run, job_, sudo_, std::move(password), current_user()).detach();
    std::fill(password.begin(), password.end(), '\0');
    if (!timer_) timer_ = lv_timer_create(poll_cb, 200, this);
    bump();
}

void Setup::poll_cb(lv_timer_t* timer) {
    auto* self = static_cast<Setup*>(lv_timer_get_user_data(timer));
    if (self) self->poll();
}

void Setup::poll() {
    if (!job_) return;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(job_->mutex);
        if (job_->updated) {
            step_ = job_->step.empty() ? step_ : job_->step;
            detail_ = job_->detail;
            job_->updated = false;
            changed = true;
        }
    }
    const auto state = job_->state.load();
    if (state != Job::State::Running) {
        if (state == Job::State::BadPassword) {
            bad_password_ = true;
            stage_ = Stage::Password;
        } else if (state == Job::State::Succeeded) {
            stage_ = Stage::Idle;
            *outdated_ = false;
            LOG_INFO("setup done");
            Service::instance().refresh();
        } else {
            // The last line the script or apt printed is the most useful reason.
            std::string tail;
            {
                std::lock_guard<std::mutex> lock(job_->mutex);
                tail = job_->tail;
            }
            while (!tail.empty() && tail.back() == '\n') tail.pop_back();
            const auto last = tail.rfind('\n');
            error_ = last == std::string::npos ? tail : tail.substr(last + 1);
            if (error_.rfind("STEP ", 0) == 0 || error_.empty()) error_ = "Setup failed during: " + step_;
            LOG_WARN("setup failed: {}", error_);
            stage_ = Stage::Failed;
        }
        job_.reset();
        lv_timer_delete(timer_);
        timer_ = nullptr;
        changed = true;
    }
    if (changed) bump();
}

// Kept as one fixed string: sudo runs exactly this, and the only input is $1.
const char* const kSetupScript = R"SETUP(set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
user=${1:-}
case "$user" in ''|-*|*[!a-z0-9_-]*) echo 'Unexpected user name.' >&2; exit 2 ;; esac
id "$user" >/dev/null 2>&1 || { echo "No such user: $user" >&2; exit 2; }

# github.com/t4t5/owly at b611c30 with ZeroDrop's owly/patches, built for arm64
# by tools/build-owly.sh. A newer one, of anybody's, is left alone.
OWLY=0.5.0-1zerodrop2
OWLY_SHA256=cec8f1ba4ae2f5760dcbd9437fc97f471ce263323d864abe2a633906170c03a3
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

} // namespace net
