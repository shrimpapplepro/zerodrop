/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace net {

// Small helpers for running other programs. All of them block, so anything
// slow belongs on a thread of its own.

bool on_path(const char* name);

// Between fork() and exec(): what the child must not inherit. Closes every
// descriptor from 3 up and gives SIGPIPE its default back, which this app
// ignores.
void tidy_child();

// Runs a program without a terminal, output discarded. Its exit code, or -1.
int run_quiet(const std::vector<std::string>& argv);

// Runs a program and keeps what it prints, up to `limit` bytes. False if it
// can't be run, fails, or prints more.
bool run_capture(const std::vector<std::string>& argv, std::string& output, std::size_t limit);

} // namespace net
