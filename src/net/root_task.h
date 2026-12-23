/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "lvgl.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace net {

// One fixed script run as root through sudo, and what the screen needs to ask
// for it, take the password and show its progress. The app itself never runs
// as root. radio_setup.h and app_update.h bring the scripts.
//
// Stages: Idle -> Confirm -> (Password) -> Running -> Failed | Idle.
class RootTask {
public:
    enum class Stage { Idle, Confirm, Password, Running, Failed };
    enum class Sudo { AlreadyRoot, NoPassword, NeedsPassword, Unavailable };

    struct Work {
        const char* script{nullptr};        // fixed text; only the arguments vary
        std::vector<std::string> arguments; // $1, $2, ... Each script checks its own
        std::function<void()> done;         // on the LVGL thread, after it succeeded

        // What the card says.
        std::string question;     // "Set up AirDrop?"
        std::string explanation;  // what will happen
        std::string yes;          // "Set up"
        std::string purpose;      // under "Your sudo password": "To set up AirDrop."
        std::string running;      // "Setting up AirDrop..."
        std::string failed;       // "Setup didn't finish"
        std::string without_sudo; // what to do when there is no sudo
    };

    static RootTask& instance();

    Stage stage() const { return stage_; }
    const Work& work() const { return work_; }
    std::size_t password_length() const { return password_.size(); }
    const std::string& step() const { return step_; }      // the script's current STEP line
    const std::string& detail() const { return detail_; }  // the latest other line
    const std::string& error() const { return error_; }
    bool bad_password() const { return bad_password_; }
    Sudo sudo() const { return sudo_; }  // probed when Confirm opens, again on confirm()
    lv_subject_t* revision_subject() { return &revision_; }

    void begin(Work work);  // Idle | Failed -> Confirm
    void again();           // Failed -> Confirm, the same work
    void confirm();         // Confirm -> Password, or straight to Running
    void type(char c);
    void backspace();
    void submit();          // Password -> Running
    void cancel();          // back to Idle (not while Running)

private:
    struct Job;

    RootTask();
    void ask();
    void run(std::string password);
    void poll();
    void bump();
    static Sudo probe_sudo();
    static void poll_cb(lv_timer_t* timer);

    Work work_;
    Stage stage_{Stage::Idle};
    Sudo sudo_{Sudo::NeedsPassword};
    std::string password_;
    std::string step_;
    std::string detail_;
    std::string error_;
    bool bad_password_{false};
    std::shared_ptr<Job> job_;
    lv_timer_t* timer_{nullptr};
    lv_subject_t revision_{};
    int32_t revision_value_{0};
};

} // namespace net
