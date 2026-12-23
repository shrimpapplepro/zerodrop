/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "lvgl.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace net {

// Looks for a newer version of this app: when it opens, at most once a day,
// and when the user asks in Settings. The answer is kept in a file, so an
// update found once is offered without asking the internet again.
//
// There are two ways to be updated, and an app has one of them:
//  - GitHub: the newest release of `repository`. The user can install it from
//    here, with kUpdateScript as a RootTask, and the app starts again.
//  - Store: the version in the CardputerZero store. The store installs it; the
//    app only says that it's there.
//
// It reads one public page and sends nothing. update_check=no in
// settings.conf turns the daily look off.
class AppUpdate {
public:
    enum class Source { GitHub, Store };

    struct Options {
        Source source{Source::GitHub};
        std::string name;       // "ZeroDrop"
        std::string package;    // the Debian package, "zerodrop"
        std::string version;    // the running one, "0.5.0"
        std::string repository; // "owner/repo"; GitHub only
        std::string state_path; // where to keep what was found, and when
        bool automatic{true};   // look by itself
    };

    struct Release {
        std::string version; // "0.5.0"
        std::string url;     // GitHub only: the .deb, its SHA-256 and size
        std::string sha256;
        uint64_t size{0};
    };

    enum class State { Idle, Checking, Current, Available, Failed };

    static AppUpdate& instance();

    void start(Options options);
    void look(); // now, because the user wants to know
    void set_automatic(bool enabled) { options_.automatic = enabled; }
    State state() const { return state_; }
    const Options& options() const { return options_; }
    const Release& latest() const { return latest_; } // while Available

    // Whether to bring it up now: the user just looked, or there is a new
    // version that wasn't brought up within the last day.
    bool should_offer() const;
    void offered();

    void begin(); // GitHub only: asks for it on the RootTask card

    // After an installation: the app should start again.
    bool restart_wanted() const { return restart_wanted_; }

    lv_subject_t* revision_subject() { return &revision_; }

    // The parts without a network, for tests.
    static bool newer(const std::string& version, const std::string& than);
    static std::optional<Release> parse_github(const std::string& json, const std::string& repository);
    static std::optional<Release> parse_store(const std::string& json, const std::string& package);

private:
    struct Check;

    AppUpdate();
    void check();
    void load();
    void save() const;
    void poll();
    void bump();
    static void poll_cb(lv_timer_t* timer);
    static void first_cb(lv_timer_t* timer);

    Options options_;
    State state_{State::Idle};
    Release latest_;
    int64_t checked_at_{0}; // unix seconds
    int64_t offered_at_{0};
    bool user_looked_{false};
    bool restart_wanted_{false};
    std::shared_ptr<Check> check_;
    lv_timer_t* timer_{nullptr};
    lv_subject_t revision_{};
    int32_t revision_value_{0};
};

// $1 = the .deb's address, $2 = its SHA-256, $3 = the package it has to be.
// Installs it if it's newer than the installed one. Prints "STEP <text>" lines.
// Exit codes: 2 bad argument, 4 no curl/wget/python3, 5 not the expected file,
// other = apt or another command failed.
extern const char* const kUpdateScript;

} // namespace net
