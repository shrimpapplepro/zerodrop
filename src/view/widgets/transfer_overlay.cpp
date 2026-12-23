/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "transfer_overlay.h"

#include "asset_manager.h"
#include "format.h"
#include "label_util.h"
#include "linux_input.h"
#include "theme.h"
#include "airdrop_service.h"

#include <string>

namespace view::widgets {
namespace {

constexpr uint32_t kAutoCloseMs = 2500;

const lv_font_t* load(app::AssetManager& assets, const char* file, uint32_t size, const lv_font_t* fallback) {
    const lv_font_t* font = assets.load_font(file, size);
    return font ? font : fallback;
}

} // namespace

TransferOverlay::TransferOverlay(viewmodel::BaseViewModel& view_model, app::AssetManager& assets)
    : view_model_(view_model) {
    // A full-screen scrim on the top layer, so the card reads as modal.
    root_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(root_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_50, 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);

    card_ = lv_obj_create(root_);
    lv_obj_remove_style_all(card_);
    lv_obj_set_size(card_, 292, 112);
    lv_obj_center(card_);
    lv_obj_set_style_radius(card_, 8, 0);
    lv_obj_set_style_bg_opa(card_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card_, 1, 0);
    lv_obj_set_style_pad_all(card_, 8, 0);
    lv_obj_remove_flag(card_, LV_OBJ_FLAG_SCROLLABLE);

    icon_ = lv_label_create(card_);
    lv_obj_set_style_text_font(icon_, load(assets, "Phosphor-Fill.ttf", 20, &lv_font_montserrat_20), 0);
    lv_obj_align(icon_, LV_ALIGN_TOP_LEFT, 0, 0);

    title_ = lv_label_create(card_);
    view::set_single_line(title_, load(assets, "inter-semibold.ttf", 14, &lv_font_montserrat_14), 244);
    lv_obj_align(title_, LV_ALIGN_TOP_LEFT, 28, 2);

    body_ = lv_label_create(card_);
    lv_obj_set_style_text_font(body_, load(assets, "inter-regular.ttf", 12, &lv_font_montserrat_12), 0);
    lv_label_set_long_mode(body_, LV_LABEL_LONG_WRAP);
    lv_obj_set_size(body_, 274, 46);
    lv_obj_align(body_, LV_ALIGN_TOP_LEFT, 0, 26);

    bar_ = lv_bar_create(card_);
    lv_obj_set_size(bar_, 274, 6);
    lv_obj_align(bar_, LV_ALIGN_BOTTOM_LEFT, 0, -20);
    lv_bar_set_range(bar_, 0, 1000);

    hint_ = lv_label_create(card_);
    lv_obj_set_style_text_font(hint_, load(assets, "inter-semibold.ttf", 12, &lv_font_montserrat_12), 0);
    lv_obj_align(hint_, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    auto& service = net::Service::instance();
    lv_subject_add_observer_obj(service.revision_subject(), changed_cb, root_, this);
    lv_subject_add_observer_obj(service.progress_subject(), progress_cb, root_, this);
    lv_subject_add_observer_obj(view_model_.dark_mode_subject(), changed_cb, root_, this);
    platform::set_modal_key_handler(key_handler, this);
    render();
}

TransferOverlay::~TransferOverlay() {
    platform::set_modal_key_handler(nullptr, nullptr);
    stop_auto_close();
    if (root_ && lv_obj_is_valid(root_)) {
        lv_obj_delete(root_); // also removes the observers bound to it
    }
}

void TransferOverlay::changed_cb(lv_observer_t* observer, lv_subject_t* subject) {
    LV_UNUSED(subject);
    auto* self = static_cast<TransferOverlay*>(lv_observer_get_user_data(observer));
    if (self) {
        self->render();
    }
}

// Several times a second during a transfer: only the numbers and the bar.
void TransferOverlay::progress_cb(lv_observer_t* observer, lv_subject_t* subject) {
    LV_UNUSED(subject);
    auto* self = static_cast<TransferOverlay*>(lv_observer_get_user_data(observer));
    const auto& transfer = net::Service::instance().state().transfer;
    if (self && transfer && self->mode_ == Mode::Progress) {
        self->render_progress(*transfer);
    }
}

void TransferOverlay::stop_auto_close() {
    if (auto_close_) {
        lv_timer_delete(auto_close_);
        auto_close_ = nullptr;
    }
}

void TransferOverlay::auto_close_cb(lv_timer_t* timer) {
    auto* self = static_cast<TransferOverlay*>(lv_timer_get_user_data(timer));
    self->auto_close_ = nullptr; // one-shot: LVGL deletes it after this call
    net::Service::instance().dismiss_transfer();
}

void TransferOverlay::render() {
    const auto& state = net::Service::instance().state();
    const auto colors = view::palette(view_model_.is_dark_mode());

    const auto before = mode_;
    const net::Transfer* transfer = state.transfer ? &*state.transfer : nullptr;
    const bool sending = transfer && transfer->direction == net::Transfer::Direction::Send;
    if (state.request) {
        mode_ = Mode::Request;
    } else if (transfer && transfer->phase != net::Transfer::Phase::Done) {
        mode_ = Mode::Progress;
    } else if (transfer) {
        mode_ = Mode::Result;
    } else if (state.popup) {
        mode_ = Mode::Message;
    } else {
        mode_ = Mode::Hidden;
    }

    // Only a success closes by itself. The timer of an earlier one must not
    // close a failure that came right after it.
    if (mode_ != Mode::Result || !transfer->ok) {
        stop_auto_close();
    }
    view::set_visible_if_changed(root_, mode_ != Mode::Hidden);
    if (mode_ == Mode::Hidden) {
        return;
    }
    const bool own_doing = mode_ == Mode::Progress && sending;
    if ((before == Mode::Hidden && !own_doing) || (mode_ == Mode::Request && before != Mode::Request)) {
        grace_.start();
    }

    lv_obj_set_style_bg_color(card_, colors.surface, 0);
    lv_obj_set_style_border_color(card_, colors.border, 0);
    lv_obj_set_style_bg_color(bar_, colors.button, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar_, colors.primary, LV_PART_INDICATOR);
    view::set_text_color_if_changed(title_, colors.text);
    view::set_text_color_if_changed(body_, colors.text);
    view::set_text_color_if_changed(hint_, colors.primary);

    const char* icon = view::ICON_LINK;
    lv_color_t icon_color = colors.primary;
    std::string title;
    std::string body;
    const char* hint = "OK Close";
    switch (mode_) {
        case Mode::Request: {
            const auto& request = *state.request;
            icon = request.link ? view::ICON_LINK : view::ICON_DOWNLOAD;
            title = request.alias + " wants to send";
            body = std::to_string(request.count) + (request.link ? " link" : " file") + (request.count == 1 ? "" : "s");
            if (request.total > 0) {
                body += "  ·  " + view::format_bytes(request.total);
            }
            for (std::size_t i = 0; i < request.files.size() && i < 2; ++i) {
                body += "\n" + request.files[i].name;
            }
            if (request.files.size() > 2) {
                body += "  +" + std::to_string(request.count - 2) + " more";
            }
            hint = "OK Accept          ESC Decline";
            break;
        }
        case Mode::Progress:
            icon = sending ? view::ICON_PAPER_PLANE : view::ICON_DOWNLOAD;
            title = (transfer->phase == net::Transfer::Phase::Waiting ? "Waiting for "
                     : sending                                        ? "Sending to "
                                                                      : "Receiving from ") +
                    transfer->alias;
            hint = "ESC Cancel";
            break;
        case Mode::Result:
            icon = transfer->ok ? view::ICON_CHECK_CIRCLE : view::ICON_X_CIRCLE;
            icon_color = transfer->ok ? colors.primary : colors.error;
            title = !transfer->ok ? "Not completed" : sending ? "Sent" : "Received";
            body = transfer->result;
            if (!sending && transfer->ok && !state.destination.empty()) {
                body += "\nSaved to " + state.destination;
            }
            if (transfer->ok && !auto_close_) {
                auto_close_ = lv_timer_create(auto_close_cb, kAutoCloseMs, this);
                lv_timer_set_repeat_count(auto_close_, 1);
            }
            break;
        case Mode::Message:
            title = "Link from " + state.popup->from;
            body = state.popup->text;
            hint = "OK Close     (kept in Receive)";
            break;
        case Mode::Hidden:
            break;
    }
    view::set_label_text_if_changed(icon_, icon);
    view::set_text_color_if_changed(icon_, icon_color);
    view::set_label_text_if_changed(title_, title.c_str());
    view::set_label_text_if_changed(hint_, hint);
    if (mode_ == Mode::Progress) {
        render_progress(*transfer);
    } else {
        view::set_label_text_if_changed(body_, body.c_str());
        view::set_visible_if_changed(bar_, false);
    }
}

void TransferOverlay::render_progress(const net::Transfer& transfer) {
    std::string body;
    const bool waiting = transfer.phase == net::Transfer::Phase::Waiting;
    if (waiting) {
        body = "Accept the request on " + transfer.alias + ".";
    } else {
        body = view::format_bytes(transfer.done) + " of " + view::format_bytes(transfer.total);
        if (transfer.stalled) {
            body += "\nStalled: no data for 15 s. " + transfer.alias + " may be out of range.";
        } else if (transfer.speed > 0) {
            body += "  ·  " + view::format_bytes(transfer.speed) + "/s";
        }
        // Does nothing if the bar is already there.
        lv_bar_set_value(bar_, transfer.total ? static_cast<int32_t>(transfer.done * 1000 / transfer.total) : 0,
                         LV_ANIM_OFF);
    }
    view::set_label_text_if_changed(body_, body.c_str());
    view::set_visible_if_changed(bar_, !waiting);
}

bool TransferOverlay::key_handler(uint32_t key, void* user_data) {
    auto* self = static_cast<TransferOverlay*>(user_data);
    return self && self->on_key(key);
}

bool TransferOverlay::on_key(uint32_t key) {
    auto& service = net::Service::instance();
    if (mode_ == Mode::Hidden) {
        return false;
    }
    if (grace_.swallows()) {
        return true;
    }
    switch (mode_) {
        case Mode::Hidden:
            break;
        case Mode::Request: {
            const bool typing = platform::taking_text(); // then y and n are part of a text
            if (key == LV_KEY_ENTER || (!typing && (key == 'y' || key == 'Y'))) {
                service.answer(true);
            } else if (key == LV_KEY_ESC || (!typing && (key == 'n' || key == 'N'))) {
                service.answer(false);
            } else {
                grace_.start(); // still typing: not even an Enter right after this
            }
            return true;
        }
        case Mode::Progress:
            if (key == LV_KEY_ESC) {
                service.cancel();
            }
            return true;
        case Mode::Result:
            if (key == LV_KEY_ENTER || key == LV_KEY_ESC) {
                service.dismiss_transfer();
            }
            return true;
        case Mode::Message:
            if (key == LV_KEY_ENTER || key == LV_KEY_ESC) {
                service.dismiss_popup();
            }
            return true;
    }
    return false;
}

} // namespace view::widgets
