/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include "asset_manager.h"

#include "logger.h"

#if LV_USE_FREETYPE
#include "src/libs/freetype/lv_freetype.h"
#endif

#include <algorithm>
#include <utility>

#ifndef APP_NAME
#define APP_NAME "zerodrop"
#endif

#ifndef APP_CMAKE_ASSETS_ROOT
#define APP_CMAKE_ASSETS_ROOT ""
#endif

#ifndef APP_SOURCE_ASSETS_ROOT
#define APP_SOURCE_ASSETS_ROOT "assets"
#endif

namespace app {
namespace {

bool path_exists(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

std::filesystem::path weakly_canonical_path(const std::filesystem::path& path) {
    std::error_code ec;
    auto canonical = std::filesystem::weakly_canonical(path, ec);
    return ec ? path.lexically_normal() : canonical;
}

// Inter has no Chinese, Japanese or Korean, and people's names and files do.
// The CP0 image ships Noto (fonts-noto-cjk).
std::filesystem::path cjk_font_path(bool heavy) {
    const char* const candidates[] = {
        heavy ? "/usr/share/fonts/opentype/noto/NotoSansCJK-Medium.ttc"
              : "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
        "/System/Library/Fonts/Hiragino Sans GB.ttc", // the macOS simulator
    };
    for (const char* candidate : candidates) {
        if (path_exists(candidate)) {
            return candidate;
        }
    }
    return {};
}

bool is_cjk(uint32_t letter) {
    return (letter >= 0x1100 && letter <= 0x11FF) ||   // Hangul Jamo
           (letter >= 0x2E80 && letter <= 0xD7FF) ||   // radicals, kana, ideographs, Hangul
           (letter >= 0xF900 && letter <= 0xFAFF) ||   // compatibility ideographs
           (letter >= 0xFE30 && letter <= 0xFE4F) ||   // vertical punctuation
           (letter >= 0xFF00 && letter <= 0xFFEF) ||   // full-width forms
           (letter >= 0x20000 && letter <= 0x3FFFF);
}

} // namespace

struct AssetManager::LoadedFont {
    std::string file_name;
    uint32_t size{0};
    lv_font_t* font{nullptr};
    // Stands behind `font` until a CJK character is drawn, then puts the real
    // one behind itself. Nobody else pays for opening an 18 MB file.
    lv_font_t placeholder{};
    lv_font_t* cjk{nullptr};
    bool tried{false};
};

bool AssetManager::load_cjk(const lv_font_t* placeholder, lv_font_glyph_dsc_t*, uint32_t letter, uint32_t) {
#if LV_USE_FREETYPE
    auto* self = static_cast<LoadedFont*>(placeholder->user_data);
    if (!self->tried && is_cjk(letter)) {
        self->tried = true;
        const auto path = cjk_font_path(self->file_name.find("semibold") != std::string::npos);
        if (!path.empty()) {
            self->cjk = lv_freetype_font_create(path.string().c_str(), LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
                                                self->size, LV_FREETYPE_FONT_STYLE_NORMAL);
        }
        if (self->cjk) {
            self->placeholder.fallback = self->cjk;
            LOG_INFO("loaded {} ({}) for {}", path.string(), self->size, self->file_name);
        }
    }
#else
    LV_UNUSED(placeholder);
    LV_UNUSED(letter);
#endif
    return false; // LVGL goes on to the fallback, which may just have been set
}

AssetManager::AssetManager(std::string app_name, std::filesystem::path cmake_assets_root) {
    add_root_if_valid(std::move(cmake_assets_root));
    add_root_if_valid(default_cmake_assets_root());
    add_root_if_valid(APP_SOURCE_ASSETS_ROOT);
    add_root_if_valid(std::filesystem::path{"/usr/share"} / app_name);
}

AssetManager::~AssetManager() {
#if LV_USE_FREETYPE
    for (auto& loaded_font : loaded_fonts_) {
        if (loaded_font->cjk) {
            lv_freetype_font_delete(loaded_font->cjk);
        }
        lv_freetype_font_delete(loaded_font->font);
    }

#endif
}

std::string AssetManager::default_app_name() {
    return APP_NAME;
}

std::filesystem::path AssetManager::default_cmake_assets_root() {
    return APP_CMAKE_ASSETS_ROOT;
}

const std::vector<std::filesystem::path>& AssetManager::roots() const {
    return roots_;
}

std::filesystem::path AssetManager::resolve(const std::filesystem::path& relative_path) const {
    if (relative_path.is_absolute() && path_exists(relative_path)) {
        return weakly_canonical_path(relative_path);
    }

    for (const auto& root : roots_) {
        auto candidate = root / relative_path;
        if (path_exists(candidate)) {
            return weakly_canonical_path(candidate);
        }
    }

    return {};
}

std::filesystem::path AssetManager::resolve_font(const std::filesystem::path& file_name) const {
    return resolve(std::filesystem::path{"fonts"} / file_name);
}

lv_font_t* AssetManager::load_font(const std::filesystem::path& file_name, uint32_t size) {
#if LV_USE_FREETYPE
    const auto name = file_name.string();
    for (const auto& loaded : loaded_fonts_) {
        if (loaded->size == size && loaded->file_name == name) {
            return loaded->font;
        }
    }
    const auto path = resolve_font(file_name);
    if (path.empty()) {
        LOG_WARN("font asset not found: {}", name);
        return nullptr;
    }
    lv_font_t* font = lv_freetype_font_create(path.string().c_str(),
                                              LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
                                              size,
                                              LV_FREETYPE_FONT_STYLE_NORMAL);
    if (!font) {
        LOG_WARN("failed to load freetype font: {}", path.string());
        return nullptr;
    }

    loaded_fonts_.push_back(std::make_unique<LoadedFont>());
    auto& loaded = *loaded_fonts_.back();
    loaded.file_name = name;
    loaded.size = size;
    loaded.font = font;
    if (name.rfind("Phosphor", 0) != 0) { // the icons
        loaded.placeholder.get_glyph_dsc = load_cjk;
        loaded.placeholder.line_height = font->line_height;
        loaded.placeholder.base_line = font->base_line;
        loaded.placeholder.user_data = &loaded;
        font->fallback = &loaded.placeholder;
    }
    LOG_INFO("loaded freetype font: {} ({})", path.string(), size);
    return font;
#else
    LV_UNUSED(file_name);
    LV_UNUSED(size);
    LOG_WARN("FreeType font loading requested but LV_USE_FREETYPE is disabled");
    return nullptr;
#endif
}

void AssetManager::add_root_if_valid(std::filesystem::path path) {
    if (path.empty()) {
        return;
    }

    path = weakly_canonical_path(path);
    if (!path_exists(path)) {
        return;
    }

    auto it = std::find(roots_.begin(), roots_.end(), path);
    if (it == roots_.end()) {
        roots_.push_back(std::move(path));
    }
}

} // namespace app
