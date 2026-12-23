/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "base_viewmodel.h"
#include "lvgl.h"
#include "transfer_overlay.h"

namespace app {
class AssetManager;
}

namespace view::widgets {

// The first-run card: asks before installing Owly, takes the sudo password,
// shows progress (net::Setup does the work). It opens by itself the first
// time the daemon says the radio isn't set up, or that it's up while Owly is
// older than this version of the app installs, and again with Enter on the
// Receive or Send tab if it isn't set up. While it is open it owns the keys; otherwise they go on
// to the transfer card.
class SetupOverlay {
public:
    SetupOverlay(viewmodel::BaseViewModel& view_model, app::AssetManager& assets, TransferOverlay& transfers);
    ~SetupOverlay();

    SetupOverlay(const SetupOverlay&) = delete;
    SetupOverlay& operator=(const SetupOverlay&) = delete;

private:
    void render();
    void offer_once();
    bool on_key(uint32_t key);
    static bool key_handler(uint32_t key, void* user_data);
    static void changed_cb(lv_observer_t* observer, lv_subject_t* subject);
    static void service_cb(lv_observer_t* observer, lv_subject_t* subject);

    viewmodel::BaseViewModel& view_model_;
    TransferOverlay& transfers_;
    lv_obj_t* root_{nullptr};
    lv_obj_t* card_{nullptr};
    lv_obj_t* icon_{nullptr};
    lv_obj_t* title_{nullptr};
    lv_obj_t* body_{nullptr};
    lv_obj_t* field_{nullptr};
    lv_obj_t* dots_{nullptr};
    lv_obj_t* note_{nullptr};
    lv_obj_t* hint_{nullptr};
    bool offered_{false};
    bool updating_{false}; // the radio already worked when the card opened
    bool typing_{false};
};

} // namespace view::widgets
