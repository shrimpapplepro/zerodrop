/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "base_viewmodel.h"
#include "key_grace.h"
#include "lvgl.h"
#include "transfer_overlay.h"

namespace app {
class AssetManager;
}

namespace view::widgets {

// The card for what this device has to install: it asks first, takes the sudo
// password and shows the progress. net::RootTask does the work, and brings the
// texts. It opens by itself, over a tab and with nothing else going on,
//   - when the daemon says the radio isn't set up,
//   - when the radio is up but Owly is older than what this version installs,
//   - when there is a newer version of the app (net::AppUpdate). If the app
//     comes from the store, it only says so.
// The first two also open with Enter on the Receive or Send tab, the last from
// Settings. While the card is open it owns the keys; otherwise they go on to
// the transfer card.
class SetupOverlay {
public:
    SetupOverlay(viewmodel::BaseViewModel& view_model, app::AssetManager& assets, TransferOverlay& transfers);
    ~SetupOverlay();

    SetupOverlay(const SetupOverlay&) = delete;
    SetupOverlay& operator=(const SetupOverlay&) = delete;

private:
    void offer();
    void render();
    bool on_key(uint32_t key);
    static bool key_handler(uint32_t key, void* user_data);
    static void changed_cb(lv_observer_t* observer, lv_subject_t* subject);
    static void offer_cb(lv_observer_t* observer, lv_subject_t* subject);
    static void waiting_cb(lv_timer_t* timer);

    viewmodel::BaseViewModel& view_model_;
    TransferOverlay& transfers_;
    KeyGrace grace_;
    lv_obj_t* root_{nullptr};
    lv_obj_t* card_{nullptr};
    lv_obj_t* icon_{nullptr};
    lv_obj_t* title_{nullptr};
    lv_obj_t* body_{nullptr};
    lv_obj_t* field_{nullptr};
    lv_obj_t* dots_{nullptr};
    lv_obj_t* note_{nullptr};
    lv_obj_t* hint_{nullptr};
    lv_timer_t* waiting_{nullptr};
    bool radio_offered_{false};
    bool store_notice_{false};
    bool typing_{false};
};

} // namespace view::widgets
