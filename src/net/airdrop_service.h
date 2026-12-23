/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "lvgl.h"

#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

namespace net {

// The AirDrop side of the app. All protocol work happens in
// zerodrop-daemon, a child process built on Owly's Rust crates; this
// class starts it, speaks its JSON-lines wire, and keeps the state the screens
// render. Everything here runs on the LVGL thread except the stdout reader,
// which only fills a queue that poll() drains.
//
// Screens observe revision_subject() and re-read state() when it changes.
// A transfer's bytes, several times a second, only bump progress_subject().

struct Device {
    std::string fingerprint;
    std::string alias;
    std::string model;
    std::string type; // mobile | laptop | desktop | headless
};

struct OfferedFile {
    std::string name;
    uint64_t size{0};
};

// An incoming transfer waiting for the user's yes or no.
struct IncomingRequest {
    std::string alias;
    std::string model;
    int count{0};
    uint64_t total{0};
    bool link{false}; // `files` then holds the links
    std::vector<OfferedFile> files;
    int64_t asked_ms{0}; // steady clock
};

struct Transfer {
    enum class Direction { Send, Receive };
    enum class Phase {
        Waiting, // sent the offer, the receiver has not answered
        Running,
        Done,
    };
    Direction direction{Direction::Send};
    Phase phase{Phase::Waiting};
    std::string alias;
    bool is_link{false}; // it travels inside the request, no upload
    int count{0};
    uint64_t done{0};
    uint64_t total{0};
    uint64_t speed{0};
    // No bytes moved for kStallAfter while Running: the other device most
    // likely left the network. Shown instead of a frozen progress bar.
    bool stalled{false};
    int64_t last_change_ms{0}; // steady clock, when `done` last moved
    bool ok{false};
    std::string result; // human summary once Done
};

struct InboxItem {
    uint32_t id{0}; // stays with the item while others arrive above it
    bool is_link{false};
    std::string from;
    std::string text;                // the link, or a summary of the files
    std::vector<std::string> paths;  // saved files
    int64_t received_at{0};          // unix seconds
    bool unread{true};
};

struct ServiceState {
    enum class Status { Starting, Ready, Failed };
    Status status{Status::Starting};
    std::string status_text{"Starting"};
    std::string alias;
    std::string destination;
    bool auto_accept{false};
    // The AWDL radio on the USB adapter. Without it nothing is sent or
    // received; the daemon keeps waiting for one.
    enum class Radio { Starting, Up, NoAdapter, NeedsSetup, Down };
    Radio radio{Radio::Starting};
    std::string radio_text; // what's wrong, when it isn't Up or Starting
    std::string driver;
    int channel{0};
    bool scanning{false};
    int hidden{0}; // Apple devices in range that don't show themselves
    std::vector<Device> devices;
    std::optional<IncomingRequest> request;
    std::optional<Transfer> transfer;
    std::deque<InboxItem> inbox; // newest first, bounded
    // The newest link, shown as a popup until dismissed.
    std::optional<InboxItem> popup;
    std::string last_log;
};

struct ServiceOptions {
    std::string daemon_path;
    std::string alias;       // empty: the daemon uses the hostname
    std::string destination; // empty: the daemon uses ~/Downloads
    std::string log_path;    // the daemon's stderr; empty discards it
    bool auto_accept{false}; // accept every request without asking
    bool update_check{true}; // look for a newer ZeroDrop once a day; see app_update.h
};

// The user-editable part of ServiceOptions, persisted as key=value lines.
bool load_service_settings(const std::string& path, ServiceOptions& options);
bool save_service_settings(const std::string& path, const ServiceOptions& options);

class Service {
public:
    static Service& instance();

    void start(const ServiceOptions& options);
    void stop();

    // Settings: where they persist, the current values, and a change. A new
    // name or folder restarts the daemon (the server and the announcement
    // carry them); Auto accept is applied live.
    void set_settings_path(std::string path) { settings_path_ = std::move(path); }
    const ServiceOptions& options() const { return options_; }
    void update_options(const ServiceOptions& options);

    const ServiceState& state() const { return state_; }
    lv_subject_t* revision_subject() { return &revision_; }
    lv_subject_t* progress_subject() { return &progress_; }

    // Someone is waiting for an answer, or files are on their way.
    bool busy() const;

    // Looks again, and starts the daemon if it isn't running.
    void refresh();
    // The Send tab is open: look for receivers. Searching costs battery and
    // Bluetooth, so it stops soon after the tab closes.
    void set_browsing(bool on);
    void send_text(const std::string& fingerprint, const std::string& text);
    void send_files(const std::string& fingerprint, const std::vector<std::string>& paths);
    void answer(bool accept);
    void cancel();

    // UI-side bookkeeping, no daemon involved.
    void dismiss_popup();
    void dismiss_transfer();
    void mark_inbox_read();
    int unread_count() const;
    void clear_inbox();

private:
    Service();
    ~Service();

    void write_command(const std::string& line);
    void reader_loop(int fd);
    void poll();
    void apply(const std::string& line);
    void changed();
    void add_to_inbox(InboxItem item);
    void daemon_ended();
    void restart();
    void close_daemon();
    static void poll_timer_cb(lv_timer_t* timer);
    static void restart_cb(lv_timer_t* timer);

    ServiceOptions options_;
    std::string settings_path_;
    ServiceState state_;
    lv_subject_t revision_{};
    int32_t revision_value_{0};
    lv_subject_t progress_{};
    int32_t progress_value_{0};
    uint32_t last_inbox_id_{0};
    lv_timer_t* poll_timer_{nullptr};
    lv_timer_t* restart_timer_{nullptr};
    int crashes_{0}; // in a row, each soon after the start
    int64_t started_ms_{0};

    pid_t pid_{-1};
    int stdin_fd_{-1};
    std::thread reader_;
    std::mutex queue_mutex_;
    std::vector<std::string> queue_;
    bool reader_finished_{false};
    bool stopping_{false};
    bool browsing_{false};
};

} // namespace net
