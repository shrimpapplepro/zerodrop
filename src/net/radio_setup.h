/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "lvgl.h"

#include <atomic>
#include <memory>
#include <string>

namespace net {

// Getting the AirDrop radio onto a device that doesn't have it yet, from
// inside the app.
//
// The radio is Owly's service, owlyd, which needs network privileges the app
// must not have, and which no package source carries for arm64. Setup runs one
// fixed root script (kSetupScript) through sudo: it downloads the `owly`
// package (pinned by SHA-256) and installs it, lets this user turn the radio
// on, and gives the USB Wi-Fi adapter a fixed name for Owly to use. Parts that
// are already there are left alone, so running it again is safe.
//
// The same script updates a package older than the one it installs: after an
// update of the app itself, the radio works but is the previous one.
//
// Stages: Idle -> Confirm -> (Password) -> Running -> Failed | Idle.
// A successful run returns to Idle and asks the daemon to try the radio again.
class Setup {
public:
    enum class Stage { Idle, Confirm, Password, Running, Failed };
    enum class Sudo { AlreadyRoot, NoPassword, NeedsPassword, Unavailable };

    static Setup& instance();

    Stage stage() const { return stage_; }
    std::size_t password_length() const { return password_.size(); }
    const std::string& step() const { return step_; }      // current STEP line from the script
    const std::string& detail() const { return detail_; }  // latest other output line
    const std::string& error() const { return error_; }
    bool bad_password() const { return bad_password_; }
    Sudo sudo() const { return sudo_; }  // probed when Confirm opens, again on confirm()
    lv_subject_t* revision_subject() { return &revision_; }

    void begin();    // Idle -> Confirm
    void confirm();  // Confirm -> Password, or straight to Running
    void type(char c);
    void backspace();
    void submit();   // Password -> Running
    void cancel();   // back to Idle (not while Running)

    static bool owly_installed();

    // Asks dpkg, in the background, whether the installed package is older than
    // the script's. outdated() is false until it has answered.
    void check_installed();
    bool outdated() const { return outdated_->load(); }
    static Sudo probe_sudo();

private:
    struct Job;

    Setup();
    void run(std::string password);
    void poll();
    void bump();
    static void poll_cb(lv_timer_t* timer);

    Stage stage_{Stage::Idle};
    Sudo sudo_{Sudo::NeedsPassword};
    std::string password_;
    std::string step_;
    std::string detail_;
    std::string error_;
    bool bad_password_{false};
    // Shared with the thread that finds out, which may outlive this.
    std::shared_ptr<std::atomic<bool>> outdated_{std::make_shared<std::atomic<bool>>(false)};
    std::shared_ptr<Job> job_;
    lv_timer_t* timer_{nullptr};
    lv_subject_t revision_{};
    int32_t revision_value_{0};
};

// $1 = the user who may turn the radio on. Prints "STEP <text>" lines for the
// UI. Exit codes: 2 bad user, 3 unsupported system, 4 no curl/wget/python3,
// 5 download doesn't match, other = apt or another command failed.
extern const char* const kSetupScript;

} // namespace net
