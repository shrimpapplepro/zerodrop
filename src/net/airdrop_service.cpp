/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "airdrop_service.h"

#include "linux_input.h"
#include "logger.h"

#include <nlohmann/json.hpp>

#include <cerrno>
#include <cstdlib>
#include <chrono>
#include <csignal>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace net {
namespace {

// A transfer with no progress for this long is shown as stalled. Wi-Fi hiccups
// shorter than this pass unnoticed; a device that walked away does not.
constexpr int64_t kStallAfterMs = 15000;

// A daemon that dies is started again. One that keeps dying soon after its
// start is left alone, until the user refreshes.
constexpr int64_t kRanWellMs = 60000;
constexpr int kMaxCrashes = 3;

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

using json = nlohmann::json;

// Bounded so a long uptime cannot grow the inbox without limit on 512MB.
constexpr std::size_t kMaxInboxItems = 50;

std::string str(const json& value, const char* key) {
    const auto it = value.find(key);
    return it != value.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

uint64_t u64(const json& value, const char* key) {
    const auto it = value.find(key);
    return it != value.end() && it->is_number() ? it->get<uint64_t>() : 0;
}

bool flag(const json& value, const char* key, bool fallback = false) {
    const auto it = value.find(key);
    return it != value.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

// Writes all of `data`, retrying on EINTR and short writes.
bool write_all(int fd, const std::string& data) {
    std::size_t written = 0;
    while (written < data.size()) {
        const auto n = ::write(fd, data.data() + written, data.size() - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    return true;
}

} // namespace

bool load_service_settings(const std::string& path, ServiceOptions& options) {
    std::ifstream input(path);
    if (!input) {
        return false;
    }
    std::string line;
    while (std::getline(input, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const auto key = line.substr(0, eq);
        const auto value = line.substr(eq + 1);
        if (key == "alias") {
            options.alias = value;
        } else if (key == "destination") {
            options.destination = value;
        } else if (key == "auto_accept") {
            options.auto_accept = value == "yes" || value == "true" || value == "1";
        } else if (key == "update_check") {
            options.update_check = !(value == "no" || value == "false" || value == "0");
        }
    }
    return true;
}

bool save_service_settings(const std::string& path, const ServiceOptions& options) {
    std::error_code error;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), error);
    const auto temp = path + ".tmp";
    {
        std::ofstream output(temp, std::ios::trunc);
        if (!output) {
            return false;
        }
        output << "# ZeroDrop settings, written by the app.\n"
               << "alias=" << options.alias << "\n"
               << "destination=" << options.destination << "\n"
               << "auto_accept=" << (options.auto_accept ? "yes" : "no") << "\n"
               << "update_check=" << (options.update_check ? "yes" : "no") << "\n";
        output.flush();
        if (!output) {
            return false;
        }
    }
    // On disk before it replaces the old file: a power cut leaves one of them.
    if (const int fd = ::open(temp.c_str(), O_RDONLY | O_CLOEXEC); fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
    std::filesystem::rename(temp, path, error);
    return !error;
}

Service& Service::instance() {
    static Service service;
    return service;
}

Service::Service() {
    lv_subject_init_int(&revision_, 0);
    lv_subject_init_int(&progress_, 0);
}

Service::~Service() {
    stop();
}

void Service::start(const ServiceOptions& options) {
    if (pid_ > 0) {
        return;
    }
    options_ = options;
    ServiceState fresh;
    // What the user has received, or is just reading, outlasts the daemon.
    fresh.inbox = std::move(state_.inbox);
    fresh.popup = std::move(state_.popup);
    if (state_.transfer && state_.transfer->phase == Transfer::Phase::Done) {
        fresh.transfer = std::move(state_.transfer);
    }
    state_ = std::move(fresh);
    changed();

    // A dead daemon must not kill the GUI: writing to its closed stdin would
    // otherwise raise SIGPIPE and end this process too.
    std::signal(SIGPIPE, SIG_IGN);

    // Closed in every child but the daemon, which gets its two ends below:
    // whoever else held one would keep the daemon from noticing we're gone.
    int to_child[2] = {-1, -1};
    int from_child[2] = {-1, -1};
    if (pipe(to_child) != 0 || pipe(from_child) != 0) {
        state_.status = ServiceState::Status::Failed;
        state_.status_text = std::string("pipe: ") + std::strerror(errno);
        for (const int fd : {to_child[0], to_child[1]}) {
            if (fd >= 0) ::close(fd);
        }
        changed();
        return;
    }
    for (const int fd : {to_child[0], to_child[1], from_child[0], from_child[1]}) {
        fcntl(fd, F_SETFD, FD_CLOEXEC);
    }

    std::vector<std::string> args = {options.daemon_path};
    if (!options.alias.empty()) {
        args.insert(args.end(), {"--alias", options.alias});
    }
    if (!options.destination.empty()) {
        args.insert(args.end(), {"--dest", options.destination});
    }
    if (options.auto_accept) {
        args.push_back("--auto-accept");
    }
    std::vector<char*> argv;
    for (auto& arg : args) {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, to_child[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, from_child[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions,
                                     STDERR_FILENO,
                                     options.log_path.empty() ? "/dev/null" : options.log_path.c_str(),
                                     O_WRONLY | O_CREAT | O_TRUNC,
                                     0644);

    pid_t pid = -1;
    const int rc = posix_spawn(&pid, options.daemon_path.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(to_child[0]);
    ::close(from_child[1]);

    if (rc != 0) {
        ::close(to_child[1]);
        ::close(from_child[0]);
        state_.status = ServiceState::Status::Failed;
        state_.status_text = "Cannot start daemon: " + std::string(std::strerror(rc));
        LOG_ERROR("posix_spawn {} failed: {}", options.daemon_path, std::strerror(rc));
        changed();
        return;
    }

    LOG_INFO("started zerodrop-daemon pid {} ({})", pid, options.daemon_path);
    started_ms_ = now_ms();
    pid_ = pid;
    stdin_fd_ = to_child[1];
    stopping_ = false;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        queue_.clear(); // lines from a previous daemon must not land on this one's state
        reader_finished_ = false;
    }
    reader_ = std::thread([this, fd = from_child[0]]() { reader_loop(fd); });
    if (browsing_) {
        write_command(R"({"cmd":"browse","on":true})");
    }

    if (!poll_timer_) {
#if USE_DESKTOP
        poll_timer_ = lv_timer_create(poll_timer_cb, 40, this);
#else
        // The reader thread wakes the main loop when a line arrives and this
        // handler runs the poll at once; the timer is only a safety net. It
        // was 40 ms, 25 wakeups a second with nothing to read.
        poll_timer_ = lv_timer_create(poll_timer_cb, 1000, this);
        platform::add_wake_handler(
            [](void* self) {
                auto* service = static_cast<Service*>(self);
                if (service->poll_timer_) lv_timer_ready(service->poll_timer_);
            },
            this);
#endif
    }
}

void Service::stop() {
    if (restart_timer_) {
        lv_timer_delete(restart_timer_);
        restart_timer_ = nullptr;
    }
    if (pid_ > 0) {
        stopping_ = true;
        write_command(R"({"cmd":"quit"})");
        close_daemon();
    }
    platform::remove_wake_handler(this);
    if (poll_timer_) {
        lv_timer_delete(poll_timer_);
        poll_timer_ = nullptr;
    }
}

// Ends it, if it hasn't ended by itself, and clears up after it.
void Service::close_daemon() {
    if (stdin_fd_ >= 0) {
        ::close(stdin_fd_); // EOF also means quit, should the line not arrive
        stdin_fd_ = -1;
    }
    // It withdraws its announcement and gives the radio back within 2 s; past
    // that it is stuck.
    int status = 0;
    bool exited = false;
    for (int i = 0; i < 300 && !exited; ++i) {
        exited = waitpid(pid_, &status, WNOHANG) != 0;
        if (!exited) {
            usleep(10 * 1000);
        }
    }
    if (!exited) {
        kill(pid_, SIGKILL);
        waitpid(pid_, &status, 0);
    }
    if (WIFSIGNALED(status)) {
        LOG_WARN("zerodrop-daemon ended by signal {}", WTERMSIG(status));
    }
    pid_ = -1;
    if (reader_.joinable()) {
        reader_.join();
    }
}

void Service::update_options(const ServiceOptions& options) {
    const bool restart = options.alias != options_.alias || options.destination != options_.destination;
    const bool auto_accept_changed = options.auto_accept != options_.auto_accept;
    if (!settings_path_.empty() && !save_service_settings(settings_path_, options)) {
        LOG_WARN("could not save settings to {}", settings_path_);
    }
    options_ = options;
    if (restart) {
        crashes_ = 0;
        this->restart();
        return;
    }
    if (auto_accept_changed) {
        state_.auto_accept = options.auto_accept;
        write_command(json{{"cmd", "set_auto_accept"}, {"on", options.auto_accept}}.dump());
    }
    changed();
}

void Service::restart() {
    stop();
    const auto options = options_;
    start(options);
}

void Service::restart_cb(lv_timer_t* timer) {
    auto* self = static_cast<Service*>(lv_timer_get_user_data(timer));
    self->restart_timer_ = nullptr; // one-shot: LVGL deletes it after this call
    self->restart();
}

// Its output ended without a goodbye.
void Service::daemon_ended() {
    close_daemon();
    if (now_ms() - started_ms_ > kRanWellMs) {
        crashes_ = 0;
    }
    ++crashes_;
    state_.request.reset();
    state_.devices.clear();
    state_.scanning = false;
    if (state_.transfer && state_.transfer->phase != Transfer::Phase::Done) {
        state_.transfer->phase = Transfer::Phase::Done;
        state_.transfer->ok = false;
        state_.transfer->result = "The AirDrop service stopped.";
    }
    if (state_.status == ServiceState::Status::Failed) {
        return; // it said why (a `fatal` event), and would say so again
    }
    if (crashes_ > kMaxCrashes) {
        state_.status = ServiceState::Status::Failed;
        state_.status_text = "The AirDrop service keeps stopping. R tries again.";
        LOG_ERROR("zerodrop-daemon keeps ending; see {}", options_.log_path);
    } else {
        state_.status = ServiceState::Status::Starting;
        state_.status_text = "Restarting AirDrop";
        LOG_ERROR("zerodrop-daemon ended unexpectedly, starting it again; see {}", options_.log_path);
        restart_timer_ = lv_timer_create(restart_cb, 1000, this);
        lv_timer_set_repeat_count(restart_timer_, 1);
    }
}

void Service::reader_loop(int fd) {
    std::string buffer;
    char chunk[4096];
    while (true) {
        const auto n = ::read(fd, chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        buffer.append(chunk, static_cast<std::size_t>(n));
        std::size_t newline;
        bool queued = false;
        while ((newline = buffer.find('\n')) != std::string::npos) {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            queue_.push_back(buffer.substr(0, newline));
            buffer.erase(0, newline + 1);
            queued = true;
        }
        if (queued) {
            platform::wake_main_loop();  // the UI applies it now, not on the next poll
        }
    }
    ::close(fd);
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        reader_finished_ = true;
    }
    platform::wake_main_loop();
}

void Service::poll_timer_cb(lv_timer_t* timer) {
    auto* self = static_cast<Service*>(lv_timer_get_user_data(timer));
    if (self) {
        self->poll();
    }
}

void Service::poll() {
    std::vector<std::string> lines;
    bool finished = false;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        lines.swap(queue_);
        finished = reader_finished_;
    }
    for (const auto& line : lines) {
        apply(line);
    }
    // Progress events stop when bytes stop, so nothing else would redraw a
    // transfer whose peer vanished: check the clock here.
    if (auto& transfer = state_.transfer; transfer && transfer->phase == Transfer::Phase::Running &&
                                          !transfer->stalled) {
        if (transfer->last_change_ms == 0) {
            transfer->last_change_ms = now_ms();
        } else if (now_ms() - transfer->last_change_ms > kStallAfterMs) {
            transfer->stalled = true;
            transfer->speed = 0;
            LOG_WARN("transfer with {} stalled at {} of {} bytes", transfer->alias, transfer->done, transfer->total);
            changed();
        }
    }
    if (finished && !stopping_ && pid_ > 0) {
        daemon_ended();
        changed();
    }
}

void Service::changed() {
    lv_subject_set_int(&revision_, ++revision_value_);
}

void Service::apply(const std::string& line) {
    const auto event = json::parse(line, nullptr, false);
    if (event.is_discarded() || !event.is_object()) {
        LOG_WARN("daemon: unparsable line: {}", line.substr(0, 200));
        return;
    }
    const auto ev = str(event, "ev");

    if (ev == "progress") {
        auto& transfer = state_.transfer;
        if (!transfer || transfer->phase == Transfer::Phase::Done) {
            return;
        }
        const bool news = transfer->phase != Transfer::Phase::Running || transfer->stalled;
        transfer->phase = Transfer::Phase::Running;
        const auto done = u64(event, "done");
        if (done != transfer->done || transfer->last_change_ms == 0) {
            transfer->last_change_ms = now_ms();
            transfer->stalled = false;
        }
        transfer->done = done;
        transfer->total = u64(event, "total");
        transfer->speed = u64(event, "speed");
        if (news) {
            changed();
        } else {
            lv_subject_set_int(&progress_, ++progress_value_);
        }
        return;
    }
    if (ev == "ready") {
        state_.status = ServiceState::Status::Ready;
        state_.status_text = "Ready";
        state_.alias = str(event, "alias");
        state_.destination = str(event, "dest");
        state_.auto_accept = flag(event, "auto_accept");
        LOG_INFO("daemon ready as '{}', saving to {}", state_.alias, state_.destination);
    }
    else if (ev == "radio") {
        const auto radio = str(event, "state");
        state_.radio_text = str(event, "text");
        if (radio == "up") {
            state_.radio = ServiceState::Radio::Up;
            state_.driver = str(event, "driver");
            state_.channel = static_cast<int>(u64(event, "channel"));
            LOG_INFO("radio up: {} on channel {}", state_.driver, state_.channel);
        } else if (radio == "starting") {
            state_.radio = ServiceState::Radio::Starting;
        } else {
            const auto kind = str(event, "kind");
            state_.radio = kind == "no_adapter" ? ServiceState::Radio::NoAdapter
                           : kind == "setup"    ? ServiceState::Radio::NeedsSetup
                                                : ServiceState::Radio::Down;
            LOG_WARN("radio down: {}", state_.radio_text);
        }
    }
    else if (ev == "fatal") {
        state_.status = ServiceState::Status::Failed;
        state_.status_text = str(event, "text");
        LOG_ERROR("daemon fatal: {}", state_.status_text);
    }
    else if (ev == "scan") {
        state_.scanning = flag(event, "active");
    }
    else if (ev == "devices") {
        state_.devices.clear();
        state_.hidden = static_cast<int>(u64(event, "hidden"));
        if (event.contains("list") && event["list"].is_array()) {
            for (const auto& item : event["list"]) {
                Device device;
                device.fingerprint = str(item, "fp");
                device.alias = str(item, "alias");
                device.model = str(item, "model");
                device.type = str(item, "type");
                state_.devices.push_back(std::move(device));
            }
        }
    }
    else if (ev == "message") {
        InboxItem item;
        item.is_link = true;
        item.from = str(event, "alias");
        item.text = str(event, "text");
        item.received_at = static_cast<int64_t>(std::time(nullptr));
        state_.popup = item;
        LOG_INFO("received a link from {}", item.from);
        add_to_inbox(std::move(item));
    }
    else if (ev == "request") {
        IncomingRequest request;
        request.alias = str(event, "alias");
        request.model = str(event, "model");
        request.count = static_cast<int>(u64(event, "count"));
        request.total = u64(event, "total");
        request.link = flag(event, "link");
        request.asked_ms = now_ms();
        if (event.contains("files") && event["files"].is_array()) {
            for (const auto& file : event["files"]) {
                request.files.push_back({str(file, "name"), u64(file, "size")});
            }
        }
        state_.request = std::move(request);
    }
    else if (ev == "request_ended") {
        state_.request.reset();
        state_.last_log = str(event, "alias") + ": " + str(event, "text");
    }
    else if (ev == "recv_start") {
        state_.request.reset();
        Transfer transfer;
        transfer.direction = Transfer::Direction::Receive;
        transfer.phase = Transfer::Phase::Running;
        transfer.alias = str(event, "alias");
        transfer.count = static_cast<int>(u64(event, "count"));
        transfer.total = u64(event, "total");
        state_.transfer = transfer;
    }
    else if (ev == "send_waiting") {
        Transfer transfer;
        transfer.direction = Transfer::Direction::Send;
        transfer.phase = Transfer::Phase::Waiting;
        transfer.alias = str(event, "alias");
        transfer.is_link = flag(event, "text");
        transfer.count = static_cast<int>(u64(event, "count"));
        transfer.total = u64(event, "total");
        state_.transfer = transfer;
    }
    else if (ev == "send_accepted") {
        if (state_.transfer) {
            state_.transfer->phase = Transfer::Phase::Running;
            state_.transfer->total = u64(event, "total");
        }
    }
    else if (ev == "send_done" || ev == "recv_done") {
        const bool receive = ev == "recv_done";
        Transfer transfer = state_.transfer.value_or(Transfer{});
        transfer.direction = receive ? Transfer::Direction::Receive : Transfer::Direction::Send;
        transfer.phase = Transfer::Phase::Done;
        transfer.ok = flag(event, "ok");
        transfer.result = str(event, "text");
        if (transfer.alias.empty()) {
            transfer.alias = str(event, "alias");
        }
        if (transfer.ok) {
            transfer.done = transfer.total;
        }
        state_.transfer = transfer;
        LOG_INFO("{} {}: {}", receive ? "receive" : "send", transfer.ok ? "done" : "failed", transfer.result);

        if (receive && u64(event, "files") > 0) {
            InboxItem item;
            item.from = str(event, "alias");
            item.text = transfer.result;
            item.received_at = static_cast<int64_t>(std::time(nullptr));
            if (event.contains("paths") && event["paths"].is_array()) {
                for (const auto& path : event["paths"]) {
                    if (path.is_string()) {
                        item.paths.push_back(path.get<std::string>());
                    }
                }
            }
            add_to_inbox(std::move(item));
        }
    }
    else if (ev == "log") {
        state_.last_log = str(event, "text");
        LOG_INFO("daemon: {}", state_.last_log);
    }
    else if (ev == "error") {
        state_.last_log = str(event, "text");
        // Shown, not only logged: whatever was asked for isn't happening.
        if (!state_.transfer && !state_.request) {
            Transfer failed;
            failed.phase = Transfer::Phase::Done;
            failed.result = state_.last_log;
            state_.transfer = failed;
        }
        LOG_WARN("daemon error: {}", state_.last_log);
    }
    else if (ev == "stopped") {
        // Only ever seen during stop().
    }
    else {
        return;
    }

    changed();
}

void Service::add_to_inbox(InboxItem item) {
    item.id = ++last_inbox_id_;
    state_.inbox.push_front(std::move(item));
    while (state_.inbox.size() > kMaxInboxItems) {
        state_.inbox.pop_back();
    }
}

void Service::write_command(const std::string& line) {
    if (stdin_fd_ < 0) {
        return;
    }
    if (!write_all(stdin_fd_, line + "\n")) {
        LOG_WARN("daemon stdin closed: {}", std::strerror(errno));
    }
}

bool Service::busy() const {
    return state_.request || (state_.transfer && state_.transfer->phase != Transfer::Phase::Done);
}

void Service::refresh() {
    if (pid_ <= 0) {
        crashes_ = 0;
        restart();
        return;
    }
    write_command(R"({"cmd":"refresh"})");
}

void Service::send_text(const std::string& fingerprint, const std::string& text) {
    write_command(json{{"cmd", "send_text"}, {"fp", fingerprint}, {"text", text}}.dump(-1, ' ', false, json::error_handler_t::replace));
}

void Service::send_files(const std::string& fingerprint, const std::vector<std::string>& paths) {
    write_command(json{{"cmd", "send_files"}, {"fp", fingerprint}, {"paths", paths}}.dump(-1, ' ', false, json::error_handler_t::replace));
}

void Service::set_browsing(bool on) {
    browsing_ = on;
    write_command(json{{"cmd", "browse"}, {"on", on}}.dump());
}

void Service::answer(bool accept) {
    write_command(json{{"cmd", "answer"}, {"accept", accept}}.dump());
}

void Service::cancel() {
    write_command(R"({"cmd":"cancel"})");
}

void Service::dismiss_popup() {
    if (state_.popup) {
        state_.popup.reset();
        changed();
    }
}

void Service::dismiss_transfer() {
    if (state_.transfer && state_.transfer->phase == Transfer::Phase::Done) {
        state_.transfer.reset();
        changed();
    }
}

void Service::mark_inbox_read() {
    bool any = false;
    for (auto& item : state_.inbox) {
        any = any || item.unread;
        item.unread = false;
    }
    if (any) {
        changed();
    }
}

int Service::unread_count() const {
    int count = 0;
    for (const auto& item : state_.inbox) {
        count += item.unread ? 1 : 0;
    }
    return count;
}

void Service::clear_inbox() {
    state_.inbox.clear();
    changed();
}

} // namespace net
