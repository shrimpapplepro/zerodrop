/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include "app.h"

#include <cstdio>

int main() {
    // The launcher's stdout is the journal, not a terminal: without this, log
    // lines would only arrive in blocks, or when the app quits.
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    app::Application application;
    return application.run();
}
