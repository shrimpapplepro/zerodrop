/*
 * SPDX-FileCopyrightText: 2026 ZeroDrop contributors
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "lvgl.h"

#include <cstring>

namespace view {

// LVGL redraws a label on every lv_label_set_text() and an object on every
// hidden-flag change, even when nothing changes. Periodic updates (the clock,
// status lines) go through these so an idle screen does not repaint -- on the
// CP0 each repaint is an SPI transfer and a wakeup.
inline bool set_label_text_if_changed(lv_obj_t* label, const char* text) {
    const char* current = lv_label_get_text(label);
    if (current && std::strcmp(current, text) == 0) {
        return false;
    }
    lv_label_set_text(label, text);
    return true;
}

// One line, cut with dots. LVGL's dot mode only cuts at a fixed height; with a
// width alone, a long name with a space or a slash in it wraps to a second line.
inline void set_single_line(lv_obj_t* label, const lv_font_t* font, int32_t width) {
    lv_obj_set_style_text_font(label, font, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_size(label, width, lv_font_get_line_height(font));
}

inline void set_text_color_if_changed(lv_obj_t* obj, lv_color_t color) {
    if (!lv_color_eq(lv_obj_get_style_text_color(obj, LV_PART_MAIN), color)) {
        lv_obj_set_style_text_color(obj, color, 0);
    }
}

inline void set_visible_if_changed(lv_obj_t* obj, bool visible) {
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) != visible) {
        return;
    }
    if (visible) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

} // namespace view
