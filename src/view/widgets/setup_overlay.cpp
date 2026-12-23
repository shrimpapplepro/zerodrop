/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "setup_overlay.h"

#include "airdrop_service.h"
#include "asset_manager.h"
#include "label_util.h"
#include "linux_input.h"
#include "radio_setup.h"
#include "theme.h"
#include "ui_const.h"

#include <string>

namespace view::widgets {
namespace {

constexpr int kWidth = 304;
constexpr int kInner = kWidth - 18;

const lv_font_t* load(app::AssetManager& assets, const char* file, uint32_t size, const lv_font_t* fallback) {
    const lv_font_t* font = assets.load_font(file, size);
    return font ? font : fallback;
}

} // namespace

SetupOverlay::SetupOverlay(viewmodel::BaseViewModel& view_model, app::AssetManager& assets, TransferOverlay& transfers)
    : view_model_(view_model), transfers_(transfers) {
    root_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(root_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_50, 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);

    card_ = lv_obj_create(root_);
    lv_obj_remove_style_all(card_);
    lv_obj_set_size(card_, kWidth, 134);
    lv_obj_center(card_);
    lv_obj_set_style_radius(card_, 8, 0);
    lv_obj_set_style_bg_opa(card_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card_, 1, 0);
    lv_obj_set_style_pad_all(card_, 8, 0);
    lv_obj_remove_flag(card_, LV_OBJ_FLAG_SCROLLABLE);

    const auto* body = load(assets, "inter-regular.ttf", 12, &lv_font_montserrat_12);
    icon_ = lv_label_create(card_);
    lv_obj_set_style_text_font(icon_, load(assets, "Phosphor-Fill.ttf", 20, &lv_font_montserrat_20), 0);
    lv_obj_align(icon_, LV_ALIGN_TOP_LEFT, 0, 0);

    title_ = lv_label_create(card_);
    view::set_single_line(title_, load(assets, "inter-semibold.ttf", 14, &lv_font_montserrat_14), kInner - 28);
    lv_obj_align(title_, LV_ALIGN_TOP_LEFT, 28, 2);

    body_ = lv_label_create(card_);
    lv_obj_set_style_text_font(body_, body, 0);
    lv_label_set_long_mode(body_, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(body_, kInner);
    lv_obj_align(body_, LV_ALIGN_TOP_LEFT, 0, 27);

    field_ = lv_obj_create(card_);
    lv_obj_remove_style_all(field_);
    lv_obj_remove_flag(field_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(field_, kInner, 24);
    lv_obj_align(field_, LV_ALIGN_TOP_LEFT, 0, 47);
    lv_obj_set_style_radius(field_, 5, 0);
    lv_obj_set_style_border_width(field_, 1, 0);
    lv_obj_set_style_bg_opa(field_, LV_OPA_COVER, 0);
    dots_ = lv_label_create(field_);
    lv_obj_set_style_text_font(dots_, load(assets, "inter-semibold.ttf", 16, &lv_font_montserrat_16), 0);
    lv_obj_align(dots_, LV_ALIGN_LEFT_MID, 8, 0);

    note_ = lv_label_create(card_);
    view::set_single_line(note_, load(assets, "inter-regular.ttf", 11, &lv_font_montserrat_12), kInner);
    lv_obj_align(note_, LV_ALIGN_TOP_LEFT, 0, 78);

    hint_ = lv_label_create(card_);
    lv_obj_set_style_text_font(hint_, load(assets, "inter-semibold.ttf", 12, &lv_font_montserrat_12), 0);
    lv_obj_align(hint_, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    lv_subject_add_observer_obj(net::Setup::instance().revision_subject(), changed_cb, root_, this);
    lv_subject_add_observer_obj(view_model_.dark_mode_subject(), changed_cb, root_, this);
    lv_subject_add_observer_obj(net::Service::instance().revision_subject(), service_cb, root_, this);
    platform::set_modal_key_handler(key_handler, this);
    net::Setup::instance().check_installed();
}

SetupOverlay::~SetupOverlay() {
    platform::set_modal_key_handler(TransferOverlay::key_handler, &transfers_);
    if (root_ && lv_obj_is_valid(root_)) {
        lv_obj_delete(root_); // also removes the observers bound to it
    }
}

void SetupOverlay::changed_cb(lv_observer_t* observer, lv_subject_t*) {
    static_cast<SetupOverlay*>(lv_observer_get_user_data(observer))->render();
}

void SetupOverlay::service_cb(lv_observer_t* observer, lv_subject_t*) {
    static_cast<SetupOverlay*>(lv_observer_get_user_data(observer))->offer_once();
}

void SetupOverlay::offer_once() {
    using Radio = net::ServiceState::Radio;
    const auto radio = net::Service::instance().state().radio;
    const bool update = radio == Radio::Up && net::Setup::instance().outdated();
    if (offered_ || !(radio == Radio::NeedsSetup || update) || !model::is_tab(view_model_.current_page())) {
        return;
    }
    offered_ = true;
    updating_ = update;
    net::Setup::instance().begin();
}

void SetupOverlay::render() {
    using Stage = net::Setup::Stage;
    const auto& setup = net::Setup::instance();
    const auto stage = setup.stage();
    const auto colors = view::palette(view_model_.is_dark_mode());

    // The password takes letters, so F/Z/X/C must not steer meanwhile.
    if ((stage == Stage::Password) != typing_) {
        typing_ = !typing_;
        platform::set_text_input_mode(typing_);
    }
    if (stage == Stage::Idle) {
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
        updating_ = false;
        return;
    }
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);

    const char* icon = view::ICON_BROADCAST;
    lv_color_t accent = colors.primary;
    std::string title;
    std::string body;
    std::string note;
    std::string hint;
    lv_color_t note_color = colors.text;
    switch (stage) {
        case Stage::Confirm:
            title = updating_ ? "Update AirDrop's radio?" : "Set up AirDrop?";
            body = updating_ ? "A newer Owly, much faster with an MT7612U adapter. 3 MB, from "
                               "ZeroDrop's GitHub page."
                   : net::Setup::owly_installed() && !setup.outdated()
                       ? "Lets this app turn on the AirDrop radio, and sets up the USB Wi-Fi adapter."
                       : "AirDrop needs Owly, a small open-source system service. This installs it (3 MB, "
                         "from ZeroDrop's GitHub page) and sets up the USB Wi-Fi adapter.";
            note = setup.sudo() == net::Setup::Sudo::NeedsPassword ? "Asks for your sudo password, once."
                                                                   : "Runs with sudo, once.";
            hint = updating_ ? "OK Update          ESC Not now" : "OK Set up          ESC Not now";
            break;
        case Stage::Password:
            title = "Your sudo password";
            body = updating_ ? "To update AirDrop's radio. It isn't saved." : "To set up AirDrop. It isn't saved.";
            if (setup.bad_password()) {
                note = "Wrong password. Try again.";
                note_color = colors.error;
            }
            hint = "OK Continue          ESC Cancel";
            break;
        case Stage::Running:
            title = updating_ ? "Updating AirDrop's radio..." : "Setting up AirDrop...";
            body = setup.step();
            note = setup.detail();
            hint = "This can take a minute.";
            break;
        case Stage::Failed:
            icon = view::ICON_X_CIRCLE;
            accent = colors.error;
            title = updating_ ? "The update didn't finish" : "Setup didn't finish";
            body = setup.error();
            hint = "OK Try again          ESC Close";
            break;
        case Stage::Idle:
            break;
    }

    lv_obj_set_style_bg_color(card_, colors.surface, 0);
    lv_obj_set_style_border_color(card_, colors.border, 0);
    view::set_label_text_if_changed(icon_, icon);
    lv_obj_set_style_text_color(icon_, accent, 0);
    view::set_label_text_if_changed(title_, title.c_str());
    lv_obj_set_style_text_color(title_, colors.text, 0);
    view::set_label_text_if_changed(body_, body.c_str());
    lv_obj_set_style_text_color(body_, colors.text, 0);
    view::set_label_text_if_changed(note_, note.c_str());
    lv_obj_set_style_text_color(note_, note_color, 0);
    lv_obj_set_style_text_opa(note_, setup.bad_password() ? LV_OPA_COVER : LV_OPA_70, 0);
    view::set_label_text_if_changed(hint_, hint.c_str());
    lv_obj_set_style_text_color(hint_, colors.primary, 0);

    view::set_visible_if_changed(field_, stage == Stage::Password);
    if (stage == Stage::Password) {
        std::string dots;
        for (std::size_t i = 0; i < setup.password_length() && i < 30; ++i) {
            dots += "\xE2\x80\xA2";
        }
        view::set_label_text_if_changed(dots_, (dots + "_").c_str());
        lv_obj_set_style_text_color(dots_, colors.text, 0);
        lv_obj_set_style_bg_color(field_, colors.button, 0);
        lv_obj_set_style_border_color(field_, setup.bad_password() ? colors.error : colors.primary, 0);
    }
}

bool SetupOverlay::key_handler(uint32_t key, void* user_data) {
    auto* self = static_cast<SetupOverlay*>(user_data);
    if (net::Setup::instance().stage() != net::Setup::Stage::Idle) {
        return self->on_key(key);
    }
    return TransferOverlay::key_handler(key, &self->transfers_);
}

bool SetupOverlay::on_key(uint32_t key) {
    using Stage = net::Setup::Stage;
    auto& setup = net::Setup::instance();
    switch (setup.stage()) {
        case Stage::Confirm:
            if (key == LV_KEY_ENTER) {
                setup.confirm();
            } else if (key == LV_KEY_ESC) {
                setup.cancel();
            }
            break;
        case Stage::Password:
            if (key == LV_KEY_ENTER) {
                setup.submit();
            } else if (key == LV_KEY_ESC) {
                setup.cancel();
            } else if (key == LV_KEY_BACKSPACE || key == LV_KEY_DEL) {
                setup.backspace();
            } else if (key >= 32 && key < 127) {
                setup.type(static_cast<char>(key));
            }
            break;
        case Stage::Failed:
            if (key == LV_KEY_ENTER) {
                setup.begin();
            } else if (key == LV_KEY_ESC) {
                setup.cancel();
            }
            break;
        case Stage::Running: // nothing may interrupt a root job
        case Stage::Idle:
            break;
    }
    return true;
}

} // namespace view::widgets
