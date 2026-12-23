/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "lvgl.h"

namespace view::widgets {

// For a card that comes up by itself. The key someone is just pressing, or the
// rest of the text they are typing, was meant for the page under it, and must
// not accept a file or install something. So keys do nothing until none has
// come for a moment.
class KeyGrace {
public:
    void start() {
        active_ = true;
        last_ = lv_tick_get();
    }

    // For every key: whether to leave it alone.
    bool swallows() {
        if (active_ && lv_tick_elaps(last_) < kQuietMs) {
            last_ = lv_tick_get();
            return true;
        }
        active_ = false;
        return false;
    }

private:
    static constexpr uint32_t kQuietMs = 700;
    bool active_{false};
    uint32_t last_{0};
};

} // namespace view::widgets
