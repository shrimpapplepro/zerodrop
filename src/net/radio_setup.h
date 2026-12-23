/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

// Getting the AirDrop radio onto a device that doesn't have it yet, from
// inside the app.
//
// The radio is Owly's service, owlyd, which needs network privileges the app
// must not have, and which no package source carries for arm64. Setup runs one
// fixed root script (kSetupScript) through RootTask: it downloads the `owly`
// package (pinned by SHA-256) and installs it, lets this user turn the radio
// on, and gives the USB Wi-Fi adapter a fixed name for Owly to use. Parts that
// are already there are left alone, so running it again is safe.
//
// The same script updates a package older than the one it installs: after an
// update of the app itself, the radio works but is the previous one.
namespace net::radio_setup {

// Asks dpkg, in the background, whether the installed package is older than
// the script's. outdated() is false until it has answered.
void check_installed();
bool checked();
bool outdated();

// Asks for it on the RootTask card. Afterwards the daemon tries the radio again.
void begin();

// $1 = the user who may turn the radio on. Prints "STEP <text>" lines for the
// UI. Exit codes: 2 bad user, 3 unsupported system, 4 no curl/wget/python3,
// 5 download doesn't match, other = apt or another command failed.
extern const char* const kSetupScript;

} // namespace net::radio_setup
