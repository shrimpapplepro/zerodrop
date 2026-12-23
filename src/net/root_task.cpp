/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "root_task.h"

#include "logger.h"
#include "process.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace net {
namespace {

constexpr std::size_t kMaxPasswordChars = 128;
constexpr std::size_t kMaxLineChars = 120;

void wipe(std::string& secret) {
    std::fill(secret.begin(), secret.end(), '\0');
    secret.clear();
}

} // namespace

// The sudo child: password on stdin with -k (never cached). What it prints
// goes to an unlinked file that is read as it grows. Not to a pipe: should the
// app be closed meanwhile, a broken one would stop apt halfway.
struct RootTask::Job {
    enum class State { Running, Succeeded, Failed, BadPassword };
    std::atomic<State> state{State::Running};
    std::mutex mutex;
    std::string step;
    std::string detail;
    std::string tail;  // last lines, for the failure message
    bool updated = false;

    void line(std::string text) {
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.pop_back();
        if (const auto cr = text.rfind('\r'); cr != std::string::npos) text = text.substr(cr + 1);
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

    static void run(const std::shared_ptr<Job>& self, Sudo mode, std::string password, const char* script,
                    const std::vector<std::string>& arguments) {
        std::vector<std::string> argv;
        const bool send_password = mode == Sudo::NeedsPassword;
        if (mode != Sudo::AlreadyRoot) {
            argv = {"sudo"};
            if (send_password) argv.insert(argv.end(), {"-S", "-k", "-p", ""});
            else argv.push_back("-n");
            argv.push_back("--");
        }
        argv.insert(argv.end(), {"/bin/sh", "-c", script, "sh"});
        argv.insert(argv.end(), arguments.begin(), arguments.end());
        std::vector<char*> cargs;
        for (auto& arg : argv) cargs.push_back(arg.data());
        cargs.push_back(nullptr);

        std::FILE* printed = std::tmpfile();
        int in_pipe[2];
        if (!printed || pipe(in_pipe) != 0) {
            if (printed) std::fclose(printed);
            wipe(password);
            self->line("Could not start: no room for a temporary file?");
            self->state = State::Failed;
            return;
        }
        fcntl(in_pipe[0], F_SETFD, FD_CLOEXEC);
        fcntl(in_pipe[1], F_SETFD, FD_CLOEXEC);
        const int out = fileno(printed);
        fcntl(out, F_SETFL, O_APPEND);

        const pid_t pid = fork();
        if (pid == 0) {
            setsid();
            setenv("LC_ALL", "C.UTF-8", 1);
            dup2(in_pipe[0], STDIN_FILENO);
            dup2(out, STDOUT_FILENO);
            dup2(out, STDERR_FILENO);
            tidy_child();
            execvp(cargs[0], cargs.data());
            _exit(127);
        }
        close(in_pipe[0]);
        if (pid > 0 && send_password) {
            password.push_back('\n');
            (void)!write(in_pipe[1], password.data(), password.size());
        }
        wipe(password);
        close(in_pipe[1]);
        if (pid < 0) {
            std::fclose(printed);
            self->state = State::Failed;
            return;
        }

        std::string partial;
        std::string all;
        off_t at = 0;
        int status = -1; // not a success, should the real one never arrive
        for (bool over = false; !over;) {
            const pid_t gone = waitpid(pid, &status, WNOHANG);
            over = gone == pid || (gone < 0 && errno != EINTR);
            char buffer[1024];
            for (ssize_t n; (n = pread(out, buffer, sizeof(buffer), at)) > 0; at += n) {
                all.append(buffer, static_cast<std::size_t>(n));
                if (all.size() > 8192) all.erase(0, all.size() - 8192);
                partial.append(buffer, static_cast<std::size_t>(n));
                std::size_t newline;
                while ((newline = partial.find('\n')) != std::string::npos) {
                    self->line(partial.substr(0, newline));
                    partial.erase(0, newline + 1);
                }
            }
            if (!over) usleep(100 * 1000);
        }
        if (!partial.empty()) self->line(partial);
        std::fclose(printed);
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

RootTask& RootTask::instance() {
    static RootTask task;
    return task;
}

RootTask::RootTask() {
    lv_subject_init_int(&revision_, 0);
}

void RootTask::bump() {
    lv_subject_set_int(&revision_, ++revision_value_);
}

RootTask::Sudo RootTask::probe_sudo() {
    if (geteuid() == 0) return Sudo::AlreadyRoot;
    if (!on_path("sudo")) return Sudo::Unavailable;
    return run_quiet({"sudo", "-n", "true"}) == 0 ? Sudo::NoPassword : Sudo::NeedsPassword;
}

void RootTask::begin(Work work) {
    if (stage_ == Stage::Running) return;
    work_ = std::move(work);
    ask();
}

void RootTask::again() {
    if (stage_ == Stage::Failed) ask();
}

void RootTask::ask() {
    wipe(password_);
    error_.clear();
    bad_password_ = false;
    // Probe now so the Confirm screen can say whether a password will be asked.
    sudo_ = probe_sudo();
    stage_ = Stage::Confirm;
    bump();
}

void RootTask::confirm() {
    if (stage_ != Stage::Confirm) return;
    sudo_ = probe_sudo();
    if (sudo_ == Sudo::Unavailable) {
        error_ = work_.without_sudo;
        stage_ = Stage::Failed;
        bump();
        return;
    }
    if (sudo_ == Sudo::NeedsPassword) {
        stage_ = Stage::Password;
        bump();
        return;
    }
    run({});
}

void RootTask::type(char c) {
    if (stage_ != Stage::Password || password_.size() >= kMaxPasswordChars) return;
    password_.push_back(c);
    bad_password_ = false;
    bump();
}

void RootTask::backspace() {
    if (stage_ != Stage::Password || password_.empty()) return;
    password_.pop_back();
    bump();
}

void RootTask::submit() {
    if (stage_ != Stage::Password || password_.empty()) return;
    std::string password = password_;
    wipe(password_);
    run(std::move(password));
}

void RootTask::cancel() {
    if (stage_ == Stage::Running || stage_ == Stage::Idle) return;
    wipe(password_);
    error_.clear();
    bad_password_ = false;
    work_ = {};
    stage_ = Stage::Idle;
    bump();
}

void RootTask::run(std::string password) {
    job_ = std::make_shared<Job>();
    step_ = "Starting";
    LOG_INFO("{}", work_.running);
    detail_.clear();
    error_.clear();
    bad_password_ = false;
    stage_ = Stage::Running;
    std::thread(Job::run, job_, sudo_, std::move(password), work_.script, work_.arguments).detach();
    if (!timer_) timer_ = lv_timer_create(poll_cb, 200, this);
    bump();
}

void RootTask::poll_cb(lv_timer_t* timer) {
    auto* self = static_cast<RootTask*>(lv_timer_get_user_data(timer));
    if (self) self->poll();
}

void RootTask::poll() {
    if (!job_) return;
    // Before the lines: the last ones are there once this says it's over.
    const auto state = job_->state.load();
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
    if (state == Job::State::Running) {
        if (changed) bump();
        return;
    }
    // The last line the script or apt printed is the most useful reason.
    std::string tail = job_->tail;
    job_.reset();
    lv_timer_delete(timer_);
    timer_ = nullptr;
    std::function<void()> done;
    if (state == Job::State::BadPassword) {
        bad_password_ = true;
        stage_ = Stage::Password;
    } else if (state == Job::State::Succeeded) {
        LOG_INFO("done");
        done = std::move(work_.done);
        work_ = {};
        stage_ = Stage::Idle;
    } else {
        while (!tail.empty() && tail.back() == '\n') tail.pop_back();
        const auto last = tail.rfind('\n');
        error_ = last == std::string::npos ? tail : tail.substr(last + 1);
        if (error_.rfind("STEP ", 0) == 0 || error_.empty()) error_ = "It stopped during: " + step_;
        LOG_WARN("{}: {}", work_.failed, error_);
        stage_ = Stage::Failed;
    }
    // First: whoever watches this must not offer the next thing before what
    // follows from this one is known.
    if (done) done();
    bump();
}

} // namespace net
