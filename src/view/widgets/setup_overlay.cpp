/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "setup_overlay.h"

#include "airdrop_service.h"
#include "app_update.h"
#include "asset_manager.h"
#include "label_util.h"
#include "linux_input.h"
#include "radio_setup.h"
#include "root_task.h"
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

    lv_subject_add_observer_obj(net::RootTask::instance().revision_subject(), changed_cb, root_, this);
    lv_subject_add_observer_obj(net::AppUpdate::instance().revision_subject(), offer_cb, root_, this);
    lv_subject_add_observer_obj(net::Service::instance().revision_subject(), offer_cb, root_, this);
    lv_subject_add_observer_obj(view_model_.current_page_subject(), offer_cb, root_, this);
    lv_subject_add_observer_obj(view_model_.dark_mode_subject(), changed_cb, root_, this);
    platform::set_modal_key_handler(key_handler, this);
    net::radio_setup::check_installed();
    waiting_ = lv_timer_create(waiting_cb, 250, this);
}

SetupOverlay::~SetupOverlay() {
    platform::set_modal_key_handler(TransferOverlay::key_handler, &transfers_);
    if (waiting_) {
        lv_timer_delete(waiting_);
    }
    if (root_ && lv_obj_is_valid(root_)) {
        lv_obj_delete(root_); // also removes the observers bound to it
    }
}

// Until dpkg has said which Owly is installed.
void SetupOverlay::waiting_cb(lv_timer_t* timer) {
    if (net::radio_setup::checked()) {
        auto* self = static_cast<SetupOverlay*>(lv_timer_get_user_data(timer));
        self->waiting_ = nullptr;
        lv_timer_delete(timer);
        self->offer();
    }
}

void SetupOverlay::changed_cb(lv_observer_t* observer, lv_subject_t*) {
    auto* self = static_cast<SetupOverlay*>(lv_observer_get_user_data(observer));
    self->render();
    self->offer(); // one card may have kept another one waiting
}

void SetupOverlay::offer_cb(lv_observer_t* observer, lv_subject_t*) {
    auto* self = static_cast<SetupOverlay*>(lv_observer_get_user_data(observer));
    self->offer();
    if (net::AppUpdate::instance().restart_wanted()) {
        self->render();
    }
}

void SetupOverlay::offer() {
    using Radio = net::ServiceState::Radio;
    auto& service = net::Service::instance();
    auto& update = net::AppUpdate::instance();
    // Not over something else, and not into a name someone is typing.
    const auto& state = service.state();
    if (store_notice_ || net::RootTask::instance().stage() != net::RootTask::Stage::Idle ||
        update.restart_wanted() || !model::is_tab(view_model_.current_page()) || platform::taking_text() ||
        state.request || state.transfer || state.popup) {
        return;
    }
    const bool needs_radio = net::radio_setup::checked() &&
                             (state.radio == Radio::NeedsSetup ||
                              (state.radio == Radio::Up && net::radio_setup::outdated()));
    // The app before the radio: its new version may bring a newer Owly along.
    if (update.should_offer()) {
        update.offered();
        grace_.start();
        if (update.options().source == net::AppUpdate::Source::Store) {
            store_notice_ = true;
            render();
        } else {
            update.begin();
        }
    } else if (needs_radio && !radio_offered_) {
        radio_offered_ = true;
        grace_.start();
        net::radio_setup::begin();
    }
}

void SetupOverlay::render() {
    using Stage = net::RootTask::Stage;
    const auto& task = net::RootTask::instance();
    const auto& update = net::AppUpdate::instance();
    const auto stage = task.stage();
    const auto colors = view::palette(view_model_.is_dark_mode());

    // The password takes letters, so F/Z/X/C must not steer meanwhile.
    if ((stage == Stage::Password) != typing_) {
        typing_ = !typing_;
        platform::set_text_input_mode(typing_);
    }
    // After an update the app starts again, but not in the middle of a transfer.
    const bool restarting = update.restart_wanted() && !net::Service::instance().busy();
    if (stage == Stage::Idle && !store_notice_ && !restarting) {
        view::set_visible_if_changed(root_, false);
        return;
    }
    view::set_visible_if_changed(root_, true);

    const char* icon = view::ICON_BROADCAST;
    lv_color_t accent = colors.primary;
    std::string title;
    std::string body;
    std::string note;
    std::string hint;
    lv_color_t note_color = colors.text;
    switch (stage) {
        case Stage::Confirm:
            title = task.work().question;
            body = task.work().explanation;
            note = task.sudo() == net::RootTask::Sudo::NeedsPassword ? "Asks for your sudo password, once."
                                                                     : "Runs with sudo, once.";
            hint = "OK " + task.work().yes + "          ESC Not now";
            break;
        case Stage::Password:
            title = "Your sudo password";
            body = task.work().purpose + " It isn't saved.";
            if (task.bad_password()) {
                note = "Wrong password. Try again.";
                note_color = colors.error;
            }
            hint = "OK Continue          ESC Cancel";
            break;
        case Stage::Running:
            title = task.work().running;
            body = task.step();
            note = task.detail();
            hint = "This can take a minute.";
            break;
        case Stage::Failed:
            icon = view::ICON_X_CIRCLE;
            accent = colors.error;
            title = task.work().failed;
            body = task.error();
            hint = "OK Try again          ESC Close";
            break;
        case Stage::Idle:
            icon = view::ICON_CHECK_CIRCLE;
            if (restarting) {
                title = update.options().name + " " + update.latest().version + " is installed";
                body = "Starting it...";
            } else {
                icon = view::ICON_DOWNLOAD;
                title = update.options().name + " " + update.latest().version + " is out";
                body = "This is " + update.options().version + ". Open the Store to update it.";
                hint = "OK Close";
            }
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
    lv_obj_set_style_text_opa(note_, task.bad_password() ? LV_OPA_COVER : LV_OPA_70, 0);
    view::set_label_text_if_changed(hint_, hint.c_str());
    lv_obj_set_style_text_color(hint_, colors.primary, 0);

    view::set_visible_if_changed(field_, stage == Stage::Password);
    if (stage == Stage::Password) {
        std::string dots;
        for (std::size_t i = 0; i < task.password_length() && i < 30; ++i) {
            dots += "\xE2\x80\xA2";
        }
        view::set_label_text_if_changed(dots_, (dots + "_").c_str());
        lv_obj_set_style_text_color(dots_, colors.text, 0);
        lv_obj_set_style_bg_color(field_, colors.button, 0);
        lv_obj_set_style_border_color(field_, task.bad_password() ? colors.error : colors.primary, 0);
    }
}

bool SetupOverlay::key_handler(uint32_t key, void* user_data) {
    auto* self = static_cast<SetupOverlay*>(user_data);
    if (net::RootTask::instance().stage() != net::RootTask::Stage::Idle || self->store_notice_) {
        return self->grace_.swallows() || self->on_key(key);
    }
    return TransferOverlay::key_handler(key, &self->transfers_);
}

bool SetupOverlay::on_key(uint32_t key) {
    using Stage = net::RootTask::Stage;
    auto& task = net::RootTask::instance();
    const bool enter = key == LV_KEY_ENTER;
    const bool escape = key == LV_KEY_ESC;
    switch (task.stage()) {
        case Stage::Confirm:
            if (enter) {
                task.confirm();
            } else if (escape) {
                task.cancel();
            }
            break;
        case Stage::Password:
            if (enter) {
                task.submit();
            } else if (escape) {
                task.cancel();
            } else if (key == LV_KEY_BACKSPACE || key == LV_KEY_DEL) {
                task.backspace();
            } else if (key >= 32 && key < 127) {
                task.type(static_cast<char>(key));
            }
            break;
        case Stage::Failed:
            if (enter) {
                task.again();
            } else if (escape) {
                task.cancel();
            }
            break;
        case Stage::Running: // nothing may interrupt a root job
            break;
        case Stage::Idle:
            if (enter || escape) {
                store_notice_ = false;
                render();
            }
            break;
    }
    return true;
}

} // namespace view::widgets
