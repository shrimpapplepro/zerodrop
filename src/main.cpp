/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include "app.h"
#include "process.h"

#include <cstdio>
#include <unistd.h>

int main() {
    // The launcher's stdout is the journal, not a terminal: without this, log
    // lines would only arrive in blocks, or when the app quits.
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    app::Application application;
    const int code = application.run();
    if (code != app::Application::kRestart) {
        return code;
    }
    // The same process, so the launcher goes on waiting for it.
    constexpr const char* kInstalled = "/usr/bin/" APP_NAME;
    std::fflush(nullptr);
    net::tidy_child();
    execl(kInstalled, kInstalled, static_cast<char*>(nullptr));
    std::perror(kInstalled);
    return 1;
}
