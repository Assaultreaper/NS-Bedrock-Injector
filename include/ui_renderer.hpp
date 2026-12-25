#pragma once

#include "app_state.hpp"
#include "save_manager.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct UiColor {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    uint8_t a = 255;
};

struct UiGlyph {
    uint32_t codepoint;
    uint16_t w;
    uint16_t h;
    int16_t off_x;
    int16_t off_y;
    uint16_t advance;
    uint16_t pad;
    uint32_t data_offset;
};

class UiFont {
public:
    bool loadFromFile(const std::string& path);
    bool isLoaded() const { return !glyphs_.empty(); }

    int lineHeight() const { return line_height_; }
    int pixelSize() const { return pixel_size_; }

    const UiGlyph* findGlyph(uint32_t cp) const;
    const uint8_t* bitmapData() const { return bitmap_.data(); }
    int measureWidth(const std::string& utf8) const;
    std::string truncateWithEllipsis(const std::string& utf8, int max_width) const;

private:
    int pixel_size_ = 0;
    int line_height_ = 0;
    int ascent_ = 0;
    std::vector<UiGlyph> glyphs_;
    std::vector<uint8_t> bitmap_;
};

class SwitchGui {
public:
    static constexpr int kWidth = 1280;
    static constexpr int kHeight = 720;

    bool init(const std::string& fonts_dir);

    // Renders the complete 1280x720 RGBA8 frame into `pixels` (stride in uint32_t pixels).
    void render(uint32_t* pixels, int stride_px,
                const AppState& state,
                const SaveManager& save_mgr,
                uint64_t tick);

private:
    void clear(uint32_t* fb, int stride, UiColor c);
    void blendPixel(uint32_t* fb, int stride, int x, int y, UiColor c, uint8_t alpha);
    void fillRect(uint32_t* fb, int stride, int x, int y, int w, int h, UiColor c);
    void fillRoundedRect(uint32_t* fb, int stride, int x, int y, int w, int h, int radius, UiColor c);
    void strokeRoundedRect(uint32_t* fb, int stride, int x, int y, int w, int h, int radius, UiColor c);
    void fillCircle(uint32_t* fb, int stride, float cx, float cy, float r, UiColor c);
    void drawGrassLogo(uint32_t* fb, int stride, int x, int y, int size);
    void drawProgressBar(uint32_t* fb, int stride, int x, int y, int w, int h,
                         double ratio, UiColor fill_left, UiColor fill_right);
    void drawPill(uint32_t* fb, int stride, int x, int y, int h,
                  const UiFont& font, const std::string& text,
                  UiColor bg, UiColor fg, UiColor border);
    void drawText(uint32_t* fb, int stride, const UiFont& font,
                  int x, int y, const std::string& utf8, UiColor c, int max_width = -1);

    UiFont font_20_;
    UiFont font_24_;
    UiFont font_32_;
    UiFont font_42_;
};
