/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "send_screen.h"

#include "bindings.h"
#include "format.h"
#include "label_util.h"
#include "theme.h"
#include "airdrop_service.h"
#include "radio_setup.h"

#include <algorithm>
#include <filesystem>
#include <string>

namespace screen {
namespace {

constexpr int kSelectionHeight = 26;
constexpr int kHeadingHeight = 16;
constexpr int kRowHeight = 26;

} // namespace

SendScreen::SendScreen(viewmodel::BaseViewModel& view_model, app::AssetManager& assets)
    : TabScreen(view_model, assets) {
    init();
}

SendScreen::~SendScreen() {
    net::Service::instance().set_browsing(false);
}

void SendScreen::build_content(lv_obj_t* content) {
    font_title_ = font("inter-semibold.ttf", 13, &lv_font_montserrat_14);
    font_body_ = font("inter-regular.ttf", 12, &lv_font_montserrat_12);
    font_small_ = font("inter-regular.ttf", 10, &lv_font_montserrat_12);
    font_icon_ = font("Phosphor-Fill.ttf", 16, &lv_font_montserrat_16);

    // Selection card.
    selection_ = lv_obj_create(content);
    lv_obj_remove_style_all(selection_);
    lv_obj_set_size(selection_, 308, kSelectionHeight - 4);
    lv_obj_align(selection_, LV_ALIGN_TOP_MID, 0, 3);
    lv_obj_set_style_radius(selection_, 5, 0);
    lv_obj_set_style_bg_opa(selection_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(selection_, 1, 0);
    lv_obj_remove_flag(selection_, LV_OBJ_FLAG_SCROLLABLE);

    selection_icon_ = lv_label_create(selection_);
    lv_obj_set_style_text_font(selection_icon_, font_icon_, 0);
    lv_obj_align(selection_icon_, LV_ALIGN_LEFT_MID, 6, 0);

    selection_text_ = lv_label_create(selection_);
    view::set_single_line(selection_text_, font_body_, 270);
    lv_obj_align(selection_text_, LV_ALIGN_LEFT_MID, 28, 0);

    heading_ = lv_label_create(content);
    lv_label_set_text(heading_, "Nearby devices");
    lv_obj_set_style_text_font(heading_, font_small_, 0);
    lv_obj_align(heading_, LV_ALIGN_TOP_LEFT, 8, kSelectionHeight + 1);

    scanning_ = lv_label_create(content);
    lv_obj_set_style_text_font(scanning_, font_small_, 0);
    lv_obj_align(scanning_, LV_ALIGN_TOP_RIGHT, -8, kSelectionHeight + 1);

    list_ = lv_obj_create(content);
    lv_obj_remove_style_all(list_);
    lv_obj_set_size(list_, LV_PCT(100), 120 - kSelectionHeight - kHeadingHeight);
    lv_obj_align(list_, LV_ALIGN_TOP_LEFT, 0, kSelectionHeight + kHeadingHeight);
    lv_obj_set_flex_flow(list_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(list_, 4, 0);
    lv_obj_set_scroll_dir(list_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list_, LV_SCROLLBAR_MODE_OFF);

    auto& service = net::Service::instance();
    reactive::observe_obj(content, service.revision_subject(), changed_cb, this);
    reactive::observe_obj(content, view_model().dark_mode_subject(), changed_cb, this);
    reactive::observe_obj(content, view_model().selection_subject(), changed_cb, this);
    install_key_handler();
    service.set_browsing(true);
    render();
}

void SendScreen::changed_cb(lv_observer_t* observer, lv_subject_t* subject) {
    LV_UNUSED(subject);
    auto* self = static_cast<SendScreen*>(lv_observer_get_user_data(observer));
    if (self) {
        self->render();
    }
}

int SendScreen::cursor() {
    const auto& devices = net::Service::instance().state().devices;
    const auto& selected = view_model().selected_device();
    for (std::size_t row = 0; row < devices.size(); ++row) {
        if (devices[row].fingerprint == selected) {
            return static_cast<int>(row);
        }
    }
    return -1;
}

void SendScreen::select_row(int row) {
    const auto& devices = net::Service::instance().state().devices;
    if (devices.empty()) {
        return;
    }
    row = std::clamp(row, 0, static_cast<int>(devices.size()) - 1);
    view_model().set_selected_device(devices[row].fingerprint);
    render();
}

void SendScreen::render() {
    const auto& state = net::Service::instance().state();
    const auto& selection = view_model().selection();
    const auto colors = view::palette(view_model().is_dark_mode());

    lv_obj_set_style_bg_color(selection_, colors.button, 0);
    lv_obj_set_style_border_color(selection_, selection.empty() ? colors.border : colors.primary, 0);
    std::string summary;
    if (!selection.text.empty()) {
        lv_label_set_text(selection_icon_, view::ICON_CHAT_TEXT);
        summary = "\"" + view::first_line(selection.text, 90) + "\"";
    } else if (!selection.paths.empty()) {
        lv_label_set_text(selection_icon_, selection.paths.size() == 1 ? view::ICON_FILE : view::ICON_FOLDER);
        if (selection.paths.size() == 1) {
            summary = std::filesystem::path(selection.paths.front()).filename().string() + "  ·  " +
                      view::format_bytes(selection.total_bytes);
        } else {
            summary = std::to_string(selection.paths.size()) + " items  ·  " +
                      view::format_bytes(selection.total_bytes);
        }
    } else {
        lv_label_set_text(selection_icon_, view::ICON_PAPER_PLANE);
        summary = "Nothing selected:  P files  ·  T link or text";
    }
    lv_label_set_text(selection_text_, summary.c_str());
    lv_obj_set_style_text_color(selection_text_, colors.text, 0);
    lv_obj_set_style_text_opa(selection_text_, selection.empty() ? LV_OPA_60 : LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(selection_icon_, selection.empty() ? colors.text : colors.primary, 0);

    lv_obj_set_style_text_color(heading_, colors.text, 0);
    lv_obj_set_style_text_opa(heading_, LV_OPA_60, 0);
    // Phones on Contacts Only are heard but give no name. Saying so beats a
    // list that looks broken.
    const std::string note = state.hidden > 0 ? std::to_string(state.hidden) + " not visible to everyone"
                             : state.scanning ? "Looking..."
                                              : "";
    lv_label_set_text(scanning_, note.c_str());
    lv_obj_set_style_text_color(scanning_, colors.primary, 0);

    lv_obj_clean(list_);
    const int count = static_cast<int>(state.devices.size());
    // The cursor follows its device, not its row: phones come and go while the
    // list is open, and Enter must not send to whoever moved up. If its device
    // is gone, no row has it until that one is back or the user picks another.
    if (count > 0 && view_model().selected_device().empty()) {
        view_model().set_selected_device(state.devices.front().fingerprint);
    }
    const int cursor = this->cursor();
    if (cursor >= 0) {
        last_row_ = cursor;
    }

    if (count == 0) {
        auto* empty = lv_label_create(list_);
        const char* text = state.status == net::ServiceState::Status::Failed
                               ? state.status_text.c_str()
                           : state.radio == net::ServiceState::Radio::Starting
                               ? "Starting the AirDrop radio..."
                           : state.radio != net::ServiceState::Radio::Up
                               ? state.radio_text.c_str()
                               : "On the iPhone: Control Center > hold the\nWi-Fi tile > AirDrop > Everyone for 10 Minutes.";
        lv_label_set_text(empty, text);
        lv_obj_set_style_text_font(empty, font_body_, 0);
        lv_obj_set_style_text_color(
            empty, state.status == net::ServiceState::Status::Failed ? colors.error : colors.text, 0);
        lv_obj_set_style_text_opa(empty, LV_OPA_70, 0);
        lv_obj_set_width(empty, LV_PCT(100));
        lv_obj_set_style_pad_top(empty, 14, 0);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(empty, LV_LABEL_LONG_WRAP);
        return;
    }

    for (int index = 0; index < count; ++index) {
        const auto& device = state.devices[index];
        const bool active = index == cursor;

        auto* row = lv_obj_create(list_);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_PCT(100), kRowHeight);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_bg_color(row, colors.button, 0);
        lv_obj_set_style_bg_opa(row, active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);

        auto* accent = lv_obj_create(row);
        lv_obj_remove_style_all(accent);
        lv_obj_set_size(accent, 3, 16);
        lv_obj_align(accent, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_style_radius(accent, 2, 0);
        lv_obj_set_style_bg_color(accent, colors.primary, 0);
        lv_obj_set_style_bg_opa(accent, active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);

        auto* icon = lv_label_create(row);
        lv_label_set_text(icon, view::device_icon(device.type));
        lv_obj_set_style_text_font(icon, font_icon_, 0);
        lv_obj_set_style_text_color(icon, active ? colors.primary : colors.text, 0);
        lv_obj_align(icon, LV_ALIGN_LEFT_MID, 9, 0);

        auto* name = lv_label_create(row);
        lv_label_set_text(name, device.alias.c_str());
        view::set_single_line(name, font_title_, 240);
        lv_obj_set_style_text_color(name, active ? colors.primary : colors.text, 0);
        lv_obj_align(name, LV_ALIGN_TOP_LEFT, 32, 1);

        auto* detail = lv_label_create(row);
        lv_label_set_text(detail, device.model.empty() ? "AirDrop" : device.model.c_str());
        view::set_single_line(detail, font_small_, 240);
        lv_obj_set_style_text_color(detail, colors.text, 0);
        lv_obj_set_style_text_opa(detail, LV_OPA_60, 0);
        lv_obj_align(detail, LV_ALIGN_BOTTOM_LEFT, 32, -1);

        if (active) {
            lv_obj_update_layout(list_);
            lv_obj_scroll_to_view(row, LV_ANIM_OFF);
        }
    }
}

void SendScreen::send_to_selected() {
    auto& service = net::Service::instance();
    const int row = cursor();
    if (row < 0) {
        select_row(last_row_); // Enter picks first; only the next one sends
        return;
    }
    const auto device = service.state().devices[row];
    const auto& selection = view_model().selection();
    if (selection.empty()) {
        view_model().compose_to(device.fingerprint, device.alias);
    } else if (!selection.text.empty()) {
        service.send_text(device.fingerprint, selection.text);
    } else {
        service.send_files(device.fingerprint, selection.paths);
    }
}

bool SendScreen::on_key(uint32_t key) {
    const int row = cursor();
    switch (key) {
        case LV_KEY_UP:
            select_row(row < 0 ? last_row_ : row - 1);
            return true;
        case LV_KEY_DOWN:
            select_row(row < 0 ? last_row_ : row + 1);
            return true;
        case LV_KEY_ENTER:
            if (net::Service::instance().state().radio == net::ServiceState::Radio::NeedsSetup) {
                net::radio_setup::begin();
                return true;
            }
            send_to_selected();
            return true;
        case 'p':
        case 'P':
            view_model().open_page(model::AppPage::Files);
            return true;
        case 't':
        case 'T':
            view_model().compose_selection();
            return true;
        case 'r':
        case 'R':
            net::Service::instance().refresh();
            return true;
        case LV_KEY_DEL:
        case LV_KEY_BACKSPACE:
            view_model().clear_selection();
            return true;
        default:
            return false;
    }
}

} // namespace screen
