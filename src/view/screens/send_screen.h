/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "tab_screen.h"

#include <string>

namespace screen {

// The Send tab: a selection on top, nearby devices below, and picking a device sends the selection to it.
//
//   P  pick files      T  type a link or text      R  scan again     DEL  clear
//   Enter on a device  send the selection; with nothing selected, open a text
//                      straight to that device
class SendScreen : public TabScreen {
public:
    SendScreen(viewmodel::BaseViewModel& view_model, app::AssetManager& assets);
    ~SendScreen() override;

private:
    void build_content(lv_obj_t* content) override;
    bool on_key(uint32_t key) override;

    void render();
    int cursor(); // the selected device's row, or -1
    void select_row(int row);
    void send_to_selected();
    static void changed_cb(lv_observer_t* observer, lv_subject_t* subject);

    lv_obj_t* selection_{nullptr};
    lv_obj_t* selection_icon_{nullptr};
    lv_obj_t* selection_text_{nullptr};
    lv_obj_t* heading_{nullptr};
    lv_obj_t* scanning_{nullptr};
    lv_obj_t* list_{nullptr};
    int last_row_{0}; // where the cursor was seen last

    const lv_font_t* font_title_{nullptr};
    const lv_font_t* font_body_{nullptr};
    const lv_font_t* font_small_{nullptr};
    const lv_font_t* font_icon_{nullptr};
};

} // namespace screen
