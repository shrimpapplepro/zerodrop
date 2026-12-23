/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "tab_screen.h"

namespace screen {

// The Receive tab: who this device is to the others (its name and address),
// whether it is ready, and the history of what arrived. Up/Down walks the
// history, Enter opens an entry, DEL clears it.
class ReceiveScreen : public TabScreen {
public:
    ReceiveScreen(viewmodel::BaseViewModel& view_model, app::AssetManager& assets);
    ~ReceiveScreen() override;

private:
    void build_content(lv_obj_t* content) override;
    bool on_key(uint32_t key) override;

    void render();
    void render_detail();
    void close_detail();
    int cursor() const; // the selected item's row
    void select_row(int row);
    static void changed_cb(lv_observer_t* observer, lv_subject_t* subject);
    static void ages_cb(lv_timer_t* timer);

    lv_obj_t* content_{nullptr};
    lv_obj_t* alias_{nullptr};
    lv_obj_t* address_{nullptr};
    lv_obj_t* status_{nullptr};
    lv_obj_t* list_{nullptr};
    lv_obj_t* detail_{nullptr};
    lv_timer_t* ages_timer_{nullptr};
    uint32_t selected_{0};    // an item's id; 0 = whatever is newest
    uint32_t detail_item_{0}; // the item that is open, or 0

    const lv_font_t* font_big_{nullptr};
    const lv_font_t* font_body_{nullptr};
    const lv_font_t* font_small_{nullptr};
    const lv_font_t* font_icon_{nullptr};
};

} // namespace screen
