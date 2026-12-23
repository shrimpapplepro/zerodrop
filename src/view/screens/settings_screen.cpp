/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "settings_screen.h"

#include "bindings.h"
#include "label_util.h"
#include "linux_input.h"
#include "theme.h"
#include "airdrop_service.h"
#include "app_update.h"

#include <string>

namespace screen {
namespace {

constexpr int kRowHeight = 17; // seven rows fill the 120 px
constexpr std::size_t kMaxInput = 120;

const char* row_label(int row) {
    static constexpr const char* kLabels[] = {
        "Device name", "Auto accept", "Save to", "Dark mode", "Update check", "Adapter", "About",
    };
    return kLabels[row];
}

// Drops the last UTF-8 character, not the last byte.
void pop_utf8(std::string& text) {
    while (!text.empty()) {
        const auto byte = static_cast<unsigned char>(text.back());
        text.pop_back();
        if ((byte & 0xC0) != 0x80) {
            break;
        }
    }
}

} // namespace

SettingsScreen::SettingsScreen(viewmodel::BaseViewModel& view_model, app::AssetManager& assets)
    : TabScreen(view_model, assets) {
    init();
}

SettingsScreen::~SettingsScreen() {
    if (editing_) {
        platform::set_text_input_mode(false);
    }
}

void SettingsScreen::build_content(lv_obj_t* content) {
    font_body_ = font("inter-regular.ttf", 12, &lv_font_montserrat_12);
    font_small_ = font("inter-regular.ttf", 11, &lv_font_montserrat_12);

    list_ = lv_obj_create(content);
    lv_obj_remove_style_all(list_);
    lv_obj_set_size(list_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_flex_flow(list_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(list_, 4, 0);
    lv_obj_set_scroll_dir(list_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list_, LV_SCROLLBAR_MODE_OFF);

    reactive::observe_obj(content, net::Service::instance().revision_subject(), changed_cb, this);
    reactive::observe_obj(content, net::AppUpdate::instance().revision_subject(), changed_cb, this);
    reactive::observe_obj(content, view_model().dark_mode_subject(), changed_cb, this);
    install_key_handler();
    render();
}

void SettingsScreen::changed_cb(lv_observer_t* observer, lv_subject_t* subject) {
    LV_UNUSED(subject);
    auto* self = static_cast<SettingsScreen*>(lv_observer_get_user_data(observer));
    if (self) {
        self->render();
    }
}

bool SettingsScreen::editable(Row row) {
    return row == Row::Alias || row == Row::Destination;
}

std::string SettingsScreen::value_of(Row row) {
    const auto& service = net::Service::instance();
    const auto& state = service.state();
    const auto& options = service.options();
    switch (row) {
        case Row::Alias:
            return !options.alias.empty() ? options.alias : state.alias;
        case Row::AutoAccept:
            return options.auto_accept ? "On  (from anyone nearby)" : "Off  (ask first)";
        case Row::Destination:
            return !options.destination.empty() ? options.destination : state.destination;
        case Row::DarkMode:
            return view_model().is_dark_mode() ? "On" : "Off";
        case Row::UpdateCheck:
            return options.update_check ? "On  (once a day)" : "Off";
        case Row::Adapter:
            switch (state.radio) {
                case net::ServiceState::Radio::Up:
                    return state.driver + ", channel " + std::to_string(state.channel);
                case net::ServiceState::Radio::Starting:
                    return "Starting...";
                case net::ServiceState::Radio::NoAdapter:
                    return "Not plugged in";
                case net::ServiceState::Radio::NeedsSetup:
                    return "Not set up";
                case net::ServiceState::Radio::Down:
                    return state.radio_text;
            }
            return {};
        case Row::About:
            return about();
        default:
            return {};
    }
}

std::string SettingsScreen::about() const {
    const auto& update = net::AppUpdate::instance();
    const bool active = static_cast<Row>(cursor_) == Row::About;
    switch (update.state()) {
        case net::AppUpdate::State::Checking:
            return "Looking for a newer version...";
        case net::AppUpdate::State::Available:
            return APP_VERSION "  ·  " + update.latest().version + " is out";
        case net::AppUpdate::State::Current:
            return "ZeroDrop " APP_VERSION ", the newest";
        case net::AppUpdate::State::Failed:
            return "Could not look. No internet?";
        case net::AppUpdate::State::Idle:
            break;
    }
    return active ? APP_VERSION "  ·  OK looks for updates" : "ZeroDrop " APP_VERSION " on Owly";
}

void SettingsScreen::render() {
    const auto colors = view::palette(view_model().is_dark_mode());
    lv_obj_clean(list_);

    for (int index = 0; index < static_cast<int>(Row::Count); ++index) {
        const auto row_kind = static_cast<Row>(index);
        const bool active = index == cursor_;
        const bool info = row_kind == Row::Adapter || (row_kind == Row::About && !active);

        auto* row = lv_obj_create(list_);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_PCT(100), kRowHeight);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_bg_color(row, colors.button, 0);
        lv_obj_set_style_bg_opa(row, active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(row, colors.primary, 0);
        lv_obj_set_style_border_width(row, active && editing_ ? 1 : 0, 0);

        auto* label = lv_label_create(row);
        lv_label_set_text(label, row_label(index));
        lv_obj_set_style_text_font(label, font_small_, 0);
        lv_obj_set_style_text_color(label, active ? colors.primary : colors.text, 0);
        lv_obj_set_style_text_opa(label, info && !active ? LV_OPA_60 : LV_OPA_COVER, 0);
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 6, 0);

        auto* value = lv_label_create(row);
        const auto text = active && editing_ ? input_ + "_" : value_of(row_kind);
        lv_label_set_text(value, text.c_str());
        view::set_single_line(value, font_body_, 205);
        if (active && editing_) {
            lv_label_set_long_mode(value, LV_LABEL_LONG_CLIP);
        }
        lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_text_color(value, colors.text, 0);
        lv_obj_set_style_text_opa(value, info ? LV_OPA_60 : LV_OPA_COVER, 0);
        lv_obj_align(value, LV_ALIGN_RIGHT_MID, -6, 0);

        if (active) {
            lv_obj_update_layout(list_);
            lv_obj_scroll_to_view(row, LV_ANIM_OFF);
        }
    }
}

void SettingsScreen::activate() {
    auto& service = net::Service::instance();
    const auto row = static_cast<Row>(cursor_);
    if (editable(row)) {
        editing_ = true;
        input_ = value_of(row);
        platform::set_text_input_mode(true);
        render();
        return;
    }
    if (row == Row::AutoAccept) {
        auto options = service.options();
        options.auto_accept = !options.auto_accept;
        service.update_options(options);
    } else if (row == Row::DarkMode) {
        view_model().toggle_dark_mode();
    } else if (row == Row::UpdateCheck) {
        auto options = service.options();
        options.update_check = !options.update_check;
        service.update_options(options);
        net::AppUpdate::instance().set_automatic(options.update_check);
    } else if (row == Row::About) {
        net::AppUpdate::instance().look();
    }
    render();
}

void SettingsScreen::commit_edit() {
    auto& service = net::Service::instance();
    auto options = service.options();
    switch (static_cast<Row>(cursor_)) {
        case Row::Alias:
            if (!input_.empty()) {
                options.alias = input_;
            }
            break;
        case Row::Destination:
            if (!input_.empty()) {
                options.destination = input_;
            }
            break;
        default:
            break;
    }
    stop_editing();
    service.update_options(options); // restarts the daemon when the name or folder changed
}

void SettingsScreen::stop_editing() {
    editing_ = false;
    input_.clear();
    platform::set_text_input_mode(false);
    render();
}

bool SettingsScreen::on_key(uint32_t key) {
    if (editing_) {
        switch (key) {
            case LV_KEY_ENTER:
                commit_edit();
                return true;
            case LV_KEY_ESC:
                stop_editing();
                return true;
            case LV_KEY_BACKSPACE:
            case LV_KEY_DEL:
                pop_utf8(input_);
                render();
                return true;
            default:
                break;
        }
        if (key >= 32 && key < 127 && input_.size() < kMaxInput) {
            input_.push_back(static_cast<char>(key));
            render();
        }
        return true; // editing owns the keyboard, digits included
    }

    switch (key) {
        case LV_KEY_UP:
            if (cursor_ > 0) {
                --cursor_;
                render();
            }
            return true;
        case LV_KEY_DOWN:
            if (cursor_ + 1 < static_cast<int>(Row::Count)) {
                ++cursor_;
                render();
            }
            return true;
        case LV_KEY_ENTER:
            activate();
            return true;
        default:
            return false;
    }
}

} // namespace screen
