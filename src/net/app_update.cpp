/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "app_update.h"

#include "logger.h"
#include "process.h"
#include "root_task.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace net {
namespace {

using json = nlohmann::json;

constexpr int64_t kDay = 24 * 60 * 60;
// The radio is starting too, and needs the processor more.
constexpr uint32_t kFirstLookMs = 5000;
constexpr std::size_t kMaxAnswer = 2 * 1024 * 1024;
constexpr const char* kStoreFolder = "https://api.github.com/repos/CardputerZero/packages/contents/pool/main/";

// $1 = the address. Whatever this device has that can download.
constexpr const char* kFetchScript = R"FETCH(
if command -v curl >/dev/null 2>&1; then exec curl -fsSL --proto '=https' --tlsv1.2 --connect-timeout 15 --max-time 60 "$1"
elif command -v wget >/dev/null 2>&1; then exec wget -q --https-only -T 20 -t 1 -O - "$1"
elif command -v python3 >/dev/null 2>&1; then exec python3 -I -c 'import shutil, sys, urllib.request
shutil.copyfileobj(urllib.request.urlopen(sys.argv[1], timeout=20), sys.stdout.buffer)' "$1"
fi
exit 4
)FETCH";

int64_t now() {
    return static_cast<int64_t>(std::time(nullptr));
}

// The clock of a device without a battery-backed one can also run backwards.
bool a_day_since(int64_t then) {
    return then > now() || now() - then >= kDay;
}

bool only(const std::string& text, const char* allowed) {
    return !text.empty() && text.find_first_not_of(allowed) == std::string::npos;
}

bool is_version(const std::string& text) {
    return text.size() <= 24 && only(text, "0123456789.") && text.front() != '.' && text.back() != '.' &&
           text.find("..") == std::string::npos;
}

bool installable(const AppUpdate::Release& release, const std::string& repository) {
    const auto start = "https://github.com/" + repository + "/releases/download/";
    return release.url.rfind(start, 0) == 0 && release.url.find("..") == std::string::npos &&
           only(release.url, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789:/._~+-") &&
           release.sha256.size() == 64 && only(release.sha256, "0123456789abcdef");
}

std::string text_of(const json& value, const char* key) {
    const auto it = value.find(key);
    return it != value.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

bool ends_with(const std::string& text, const std::string& end) {
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

} // namespace

struct AppUpdate::Check {
    std::atomic<bool> over{false};
    std::optional<Release> found; // written before `over`
};

AppUpdate& AppUpdate::instance() {
    static AppUpdate update;
    return update;
}

AppUpdate::AppUpdate() {
    lv_subject_init_int(&revision_, 0);
}

void AppUpdate::bump() {
    lv_subject_set_int(&revision_, ++revision_value_);
}

bool AppUpdate::newer(const std::string& version, const std::string& than) {
    const char* a = version.c_str();
    const char* b = than.c_str();
    while (*a || *b) {
        char* end = nullptr;
        const unsigned long left = std::strtoul(a, &end, 10);
        a = *end == '.' ? end + 1 : end + std::char_traits<char>::length(end);
        const unsigned long right = std::strtoul(b, &end, 10);
        b = *end == '.' ? end + 1 : end + std::char_traits<char>::length(end);
        if (left != right) return left > right;
    }
    return false;
}

// https://docs.github.com/en/rest/releases/releases#get-the-latest-release
std::optional<AppUpdate::Release> AppUpdate::parse_github(const std::string& text, const std::string& repository) {
    const auto answer = json::parse(text, nullptr, false);
    if (!answer.is_object()) return std::nullopt;
    Release release;
    release.version = text_of(answer, "tag_name");
    if (!release.version.empty() && release.version[0] == 'v') release.version.erase(0, 1);
    const auto assets = answer.find("assets");
    if (!is_version(release.version) || assets == answer.end() || !assets->is_array()) return std::nullopt;
    for (const auto& asset : *assets) {
        if (!asset.is_object() || !ends_with(text_of(asset, "name"), "_arm64.deb")) continue;
        release.url = text_of(asset, "browser_download_url");
        const auto digest = text_of(asset, "digest");
        release.sha256 = digest.rfind("sha256:", 0) == 0 ? digest.substr(7) : std::string{};
        const auto size = asset.find("size");
        release.size = size != asset.end() && size->is_number_unsigned() ? size->get<uint64_t>() : 0;
        if (installable(release, repository)) return release;
    }
    return std::nullopt;
}

// The store keeps a file per version: <package>_<version>-<revision>_arm64.deb.release.json
std::optional<AppUpdate::Release> AppUpdate::parse_store(const std::string& text, const std::string& package) {
    const auto answer = json::parse(text, nullptr, false);
    if (!answer.is_array()) return std::nullopt;
    std::optional<Release> best;
    for (const auto& file : answer) {
        if (!file.is_object()) continue;
        auto version = text_of(file, "name");
        if (version.rfind(package + "_", 0) != 0) continue;
        version.erase(0, package.size() + 1);
        version.resize(std::min(version.find_first_of("-_"), version.size()));
        if (is_version(version) && (!best || newer(version, best->version))) {
            best = Release{};
            best->version = version;
        }
    }
    return best;
}

void AppUpdate::start(Options options) {
    options_ = std::move(options);
    load();
    if (options_.automatic && a_day_since(checked_at_)) {
        auto* first = lv_timer_create(first_cb, kFirstLookMs, this);
        lv_timer_set_repeat_count(first, 1);
    }
    bump();
}

void AppUpdate::first_cb(lv_timer_t* timer) {
    auto* self = static_cast<AppUpdate*>(lv_timer_get_user_data(timer));
    if (self->options_.automatic) self->check(); // not switched off since
}

void AppUpdate::look() {
    user_looked_ = true;
    check();
}

void AppUpdate::check() {
    if (state_ == State::Checking || options_.package.empty()) return;
    check_ = std::make_shared<Check>();
    std::thread([check = check_, options = options_] {
        const bool store = options.source == Source::Store;
        const auto url = store ? kStoreFolder + options.package
                               : "https://api.github.com/repos/" + options.repository + "/releases/latest";
        std::string answer;
        if (run_capture({"sh", "-c", kFetchScript, "sh", url}, answer, kMaxAnswer)) {
            check->found = store ? parse_store(answer, options.package) : parse_github(answer, options.repository);
        }
        check->over = true;
    }).detach();
    state_ = State::Checking;
    if (!timer_) timer_ = lv_timer_create(poll_cb, 250, this);
    bump();
}

void AppUpdate::poll_cb(lv_timer_t* timer) {
    static_cast<AppUpdate*>(lv_timer_get_user_data(timer))->poll();
}

void AppUpdate::poll() {
    if (!check_ || !check_->over) return;
    const auto found = std::move(check_->found);
    check_.reset();
    lv_timer_delete(timer_);
    timer_ = nullptr;
    if (found) {
        checked_at_ = now();
        latest_ = newer(found->version, options_.version) ? *found : Release{};
        LOG_INFO("newest version: {} (this is {})", found->version, options_.version);
        save();
    } else {
        LOG_WARN("could not look for a newer version");
    }
    // Without internet, what was found earlier still counts.
    state_ = !latest_.version.empty() ? State::Available : found ? State::Current : State::Failed;
    if (state_ != State::Available) user_looked_ = false;
    bump();
}

bool AppUpdate::should_offer() const {
    return state_ == State::Available && (user_looked_ || (options_.automatic && a_day_since(offered_at_)));
}

void AppUpdate::offered() {
    user_looked_ = false;
    offered_at_ = now();
    save();
}

void AppUpdate::begin() {
    if (state_ != State::Available || options_.source != Source::GitHub) return;
    RootTask::Work work;
    work.script = kUpdateScript;
    work.arguments = {latest_.url, latest_.sha256, options_.package};
    work.question = "Update " + options_.name + " to " + latest_.version + "?";
    const auto size = latest_.size ? std::to_string((latest_.size + 999999) / 1000000) + " MB " : std::string{};
    work.explanation = "This is " + options_.version + ". Downloads " + size + "from " + options_.name +
                       "'s GitHub page, then starts the new version.";
    work.yes = "Update";
    work.purpose = "To install " + options_.name + " " + latest_.version + ".";
    work.running = "Updating " + options_.name + "...";
    work.failed = "The update didn't finish";
    work.without_sudo = "sudo is not installed. Get the new version from github.com/" + options_.repository + ".";
    work.done = [this] {
        restart_wanted_ = true;
        bump();
    };
    RootTask::instance().begin(std::move(work));
}

void AppUpdate::load() {
    std::ifstream input(options_.state_path);
    Release known;
    std::string line;
    while (std::getline(input, line)) {
        const auto eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        const auto key = line.substr(0, eq);
        const auto value = line.substr(eq + 1);
        if (key == "checked") checked_at_ = std::strtoll(value.c_str(), nullptr, 10);
        else if (key == "offered") offered_at_ = std::strtoll(value.c_str(), nullptr, 10);
        else if (key == "version") known.version = value;
        else if (key == "url") known.url = value;
        else if (key == "sha256") known.sha256 = value;
        else if (key == "size") known.size = std::strtoull(value.c_str(), nullptr, 10);
    }
    // Not after this very update, nor if the file was changed into something else.
    if (is_version(known.version) && newer(known.version, options_.version) &&
        (options_.source == Source::Store || installable(known, options_.repository))) {
        latest_ = known;
        state_ = State::Available;
    }
}

void AppUpdate::save() const {
    if (options_.state_path.empty()) return;
    const auto temporary = options_.state_path + ".tmp";
    {
        std::ofstream output(temporary, std::ios::trunc);
        output << "# The newest " << options_.name << " it knows of, written by the app.\n"
               << "checked=" << checked_at_ << "\noffered=" << offered_at_ << "\n";
        if (!latest_.version.empty()) {
            output << "version=" << latest_.version << "\nurl=" << latest_.url << "\nsha256=" << latest_.sha256
                   << "\nsize=" << latest_.size << "\n";
        }
        output.flush();
        if (!output) {
            LOG_WARN("could not write {}", temporary);
            return;
        }
    }
    if (const int fd = ::open(temporary.c_str(), O_RDONLY | O_CLOEXEC); fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
    std::error_code error;
    std::filesystem::rename(temporary, options_.state_path, error);
    if (error) LOG_WARN("could not write {}: {}", options_.state_path, error.message());
}

// One fixed string, like the radio's setup: sudo runs exactly this. The
// checksum comes from the same place as the file, so it catches a broken
// download, not a stolen GitHub account; that is what installing by hand from
// the releases page trusts too.
const char* const kUpdateScript = R"UPDATE(set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
url=${1:-} sum=${2:-} package=${3:-}
case "$url" in *[!A-Za-z0-9:/._~+-]*|*..*) echo 'Unexpected address.' >&2; exit 2 ;; esac
case "$url" in https://github.com/shrimpapplepro/*/releases/download/*.deb) ;;
  *) echo 'Unexpected address.' >&2; exit 2 ;; esac
case "$sum" in *[!0-9a-f]*) echo 'Unexpected checksum.' >&2; exit 2 ;; esac
[ "${#sum}" -eq 64 ] || { echo 'Unexpected checksum.' >&2; exit 2; }
case "$package" in ''|-*|*[!a-z0-9.+-]*) echo 'Unexpected package name.' >&2; exit 2 ;; esac

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
chmod 755 "$tmp"
deb="$tmp/update.deb"

echo 'STEP Downloading'
fail='Could not download from github.com. Check the internet connection.'
if command -v curl >/dev/null 2>&1; then
  curl -fsSL --proto '=https' --tlsv1.2 --connect-timeout 20 --max-time 900 -o "$deb" "$url" ||
    { echo "$fail" >&2; exit 1; }
elif command -v wget >/dev/null 2>&1; then
  wget -q --https-only -T 60 -t 2 -O "$deb" "$url" || { echo "$fail" >&2; exit 1; }
elif command -v python3 >/dev/null 2>&1; then
  # urllib verifies the server certificate by default.
  python3 -I -c 'import shutil, sys, urllib.request
with urllib.request.urlopen(sys.argv[1], timeout=60) as r, open(sys.argv[2], "wb") as f:
    shutil.copyfileobj(r, f)' "$url" "$deb" 2>/dev/null || { echo "$fail" >&2; exit 1; }
else echo 'Needs curl, wget or python3 to download.' >&2; exit 4
fi
echo "$sum  $deb" | sha256sum -c --status ||
  { echo 'The download is not the file GitHub lists. Nothing was installed.' >&2; exit 5; }

field() { dpkg-deb -f "$deb" "$1"; }
if [ "$(field Package):$(field Architecture)" != "$package:$(dpkg --print-architecture)" ]; then
  echo "That is not $package for this device. Nothing was installed." >&2; exit 5
fi
new=$(field Version)
have=$(dpkg-query -W -f='${db:Status-Status} ${Version}' "$package" 2>/dev/null || true)
if [ "${have%% *}" != installed ] || dpkg --compare-versions "$new" gt "${have#* }"; then
  # A settings file under /etc that the user changed stays as it is.
  add() {
    DEBIAN_FRONTEND=noninteractive apt-get -q install -y --no-install-recommends \
      -o DPkg::Lock::Timeout=120 -o Dpkg::Use-Pty=0 \
      -o Dpkg::Options::=--force-confdef -o Dpkg::Options::=--force-confold "$deb" </dev/null
  }
  echo "STEP Installing $new"
  if ! add; then
    # Something it needs comes from Debian, and the package lists are old.
    echo 'STEP Reading the package lists'
    apt-get -q update </dev/null
    echo "STEP Installing $new"
    add
  fi
fi
echo 'STEP Done'
)UPDATE";

} // namespace net
