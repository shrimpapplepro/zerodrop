/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

namespace app {

class Application {
public:
    // run()'s answer after an update: main() starts the new version.
    static constexpr int kRestart = 100;

    int run();
};

} // namespace app
