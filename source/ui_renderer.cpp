#include "ui_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

inline uint32_t packRgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

inline uint32_t lerpRgba(UiColor a, UiColor b, double t) {
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    uint8_t r = static_cast<uint8_t>(a.r + (b.r - a.r) * t);
    uint8_t g = static_cast<uint8_t>(a.g + (b.g - a.g) * t);
    uint8_t bl = static_cast<uint8_t>(a.b + (b.b - a.b) * t);
    return packRgba(r, g, bl, 255);
}

uint32_t nextUtf8(const std::string& s, size_t& i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
        ++i;
        return c;
    }
    if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
        uint32_t cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
        i += 2;
        return cp;
    }
    if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
        uint32_t cp = ((c & 0x0F) << 12) |
                      ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                      (static_cast<unsigned char>(s[i + 2]) & 0x3F);
        i += 3;
        return cp;
    }
    if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
        uint32_t cp = ((c & 0x07) << 18) |
                      ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                      ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                      (static_cast<unsigned char>(s[i + 3]) & 0x3F);
        i += 4;
        return cp;
    }
    ++i;
    return '?';
}

std::string formatBytes(int64_t b) {
    char buf[48];
    if (b < 0) b = 0;
    double mb = static_cast<double>(b) / (1024.0 * 1024.0);
    if (mb >= 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.2f GB", mb / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f MB", mb);
    }
    return buf;
}

// Signed distance from point (px, py) to axis-aligned rounded rectangle
inline float roundedRectSdf(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float qx = std::fabs(px - cx) - (hx - r);
    float qy = std::fabs(py - cy) - (hy - r);
    float ax = qx > 0.0f ? qx : 0.0f;
    float ay = qy > 0.0f ? qy : 0.0f;
    float outside = std::sqrt(ax * ax + ay * ay);
    float inside = std::fmin(std::fmax(qx, qy), 0.0f);
    return outside + inside - r;
}

// Theme Palette
constexpr UiColor kBg         {13, 18, 25, 255};
constexpr UiColor kHeaderBg   {19, 27, 38, 255};
constexpr UiColor kCardBg     {22, 31, 44, 255};
constexpr UiColor kInnerBg    {15, 21, 31, 255};
constexpr UiColor kBorder     {40, 55, 77, 255};
constexpr UiColor kTextMain   {239, 244, 251, 255};
constexpr UiColor kTextMuted  {148, 166, 191, 255};
constexpr UiColor kTextDim    {106, 125, 150, 255};
constexpr UiColor kGreen      {62, 207, 142, 255};
constexpr UiColor kGreenBg    {18, 51, 38, 255};
constexpr UiColor kCyan       {56, 189, 248, 255};
constexpr UiColor kCyanBg     {14, 42, 58, 255};
constexpr UiColor kWarn       {245, 158, 11, 255};
constexpr UiColor kWarnBg     {48, 35, 14, 255};
constexpr UiColor kErr        {239, 68, 68, 255};
constexpr UiColor kErrBg      {56, 22, 27, 255};
constexpr UiColor kKeyBg      {31, 43, 60, 255};

}  // namespace

bool UiFont::loadFromFile(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;

    struct Header {
        char magic[4];
        uint16_t pixel_size;
        uint16_t line_height;
        uint16_t ascent;
        uint16_t glyph_count;
        uint32_t bitmap_size;
    } hdr{};

    if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 ||
        std::memcmp(hdr.magic, "UIF1", 4) != 0) {
        std::fclose(f);
        return false;
    }

    pixel_size_ = hdr.pixel_size;
    line_height_ = hdr.line_height;
    ascent_ = hdr.ascent;

    glyphs_.resize(hdr.glyph_count);
    if (hdr.glyph_count > 0 &&
        std::fread(glyphs_.data(), sizeof(UiGlyph), hdr.glyph_count, f) != hdr.glyph_count) {
        glyphs_.clear();
        std::fclose(f);
        return false;
    }

    bitmap_.resize(hdr.bitmap_size);
    if (hdr.bitmap_size > 0 &&
        std::fread(bitmap_.data(), 1, hdr.bitmap_size, f) != hdr.bitmap_size) {
        glyphs_.clear();
        bitmap_.clear();
        std::fclose(f);
        return false;
    }

    std::fclose(f);
    return true;
}

const UiGlyph* UiFont::findGlyph(uint32_t cp) const {
    if (glyphs_.empty()) return nullptr;
    size_t lo = 0;
    size_t hi = glyphs_.size();
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (glyphs_[mid].codepoint < cp) {
            lo = mid + 1;
        } else if (glyphs_[mid].codepoint > cp) {
            hi = mid;
        } else {
            return &glyphs_[mid];
        }
    }
    return nullptr;
}

int UiFont::measureWidth(const std::string& utf8) const {
    int w = 0;
    size_t i = 0;
    while (i < utf8.size()) {
        uint32_t cp = nextUtf8(utf8, i);
        const UiGlyph* g = findGlyph(cp);
        if (!g) g = findGlyph('?');
        if (g) w += g->advance;
    }
    return w;
}

std::string UiFont::truncateWithEllipsis(const std::string& utf8, int max_width) const {
    if (max_width <= 0 || measureWidth(utf8) <= max_width) return utf8;
    const std::string ell = "...";
    int ell_w = measureWidth(ell);
    int limit = max_width - ell_w;
    if (limit <= 0) return ell;

    std::string out;
    int w = 0;
    size_t i = 0;
    while (i < utf8.size()) {
        size_t prev = i;
        uint32_t cp = nextUtf8(utf8, i);
        const UiGlyph* g = findGlyph(cp);
        if (!g) g = findGlyph('?');
        int adv = g ? g->advance : 0;
        if (w + adv > limit) break;
        out.append(utf8, prev, i - prev);
        w += adv;
    }
    return out + ell;
}

bool SwitchGui::init(const std::string& fonts_dir) {
    bool ok = true;
    ok &= font_20_.loadFromFile(fonts_dir + "/ui_20.fnt");
    ok &= font_24_.loadFromFile(fonts_dir + "/ui_24.fnt");
    ok &= font_32_.loadFromFile(fonts_dir + "/ui_32.fnt");
    ok &= font_42_.loadFromFile(fonts_dir + "/ui_42.fnt");
    return ok;
}

void SwitchGui::clear(uint32_t* fb, int stride, UiColor c) {
    uint32_t px = packRgba(c.r, c.g, c.b, 255);
    for (int y = 0; y < kHeight; ++y) {
        uint32_t* row = fb + y * stride;
        for (int x = 0; x < kWidth; ++x) {
            row[x] = px;
        }
    }
}

void SwitchGui::blendPixel(uint32_t* fb, int stride, int x, int y, UiColor c, uint8_t alpha) {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight || alpha == 0) return;
    uint32_t& dst = fb[y * stride + x];
    uint32_t a = (static_cast<uint32_t>(alpha) * c.a) / 255;
    if (a == 0) return;
    if (a >= 255) {
        dst = packRgba(c.r, c.g, c.b, 255);
        return;
    }
    uint32_t dr = dst & 0xFF;
    uint32_t dg = (dst >> 8) & 0xFF;
    uint32_t db = (dst >> 16) & 0xFF;
    uint32_t inv = 255 - a;
    uint8_t nr = static_cast<uint8_t>((c.r * a + dr * inv) / 255);
    uint8_t ng = static_cast<uint8_t>((c.g * a + dg * inv) / 255);
    uint8_t nb = static_cast<uint8_t>((c.b * a + db * inv) / 255);
    dst = packRgba(nr, ng, nb, 255);
}

void SwitchGui::fillRect(uint32_t* fb, int stride, int x, int y, int w, int h, UiColor c) {
    int x0 = std::max(0, x);
    int y0 = std::max(0, y);
    int x1 = std::min(kWidth, x + w);
    int y1 = std::min(kHeight, y + h);
    uint32_t px = packRgba(c.r, c.g, c.b, 255);
    for (int py = y0; py < y1; ++py) {
        uint32_t* row = fb + py * stride;
        if (c.a == 255) {
            for (int px_x = x0; px_x < x1; ++px_x) row[px_x] = px;
        } else {
            for (int px_x = x0; px_x < x1; ++px_x) blendPixel(fb, stride, px_x, py, c, 255);
        }
    }
}

void SwitchGui::fillRoundedRect(uint32_t* fb, int stride, int x, int y, int w, int h, int radius, UiColor c) {
    if (w <= 0 || h <= 0) return;
    if (radius > w / 2) radius = w / 2;
    if (radius > h / 2) radius = h / 2;

    // Fast solid fill for interior bands; anti-aliased SDF only in corner strips
    int x0 = std::max(0, x);
    int y0 = std::max(0, y);
    int x1 = std::min(kWidth, x + w);
    int y1 = std::min(kHeight, y + h);

    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float hx = w * 0.5f;
    float hy = h * 0.5f;
    float fr = static_cast<float>(radius);
    uint32_t solid = packRgba(c.r, c.g, c.b, 255);

    for (int py = y0; py < y1; ++py) {
        bool in_corner_y = (py < y + radius + 1) || (py >= y + h - radius - 1);
        uint32_t* row = fb + py * stride;
        if (!in_corner_y && c.a == 255) {
            for (int px = x0; px < x1; ++px) row[px] = solid;
            continue;
        }
        for (int px = x0; px < x1; ++px) {
            if (!in_corner_y) {
                blendPixel(fb, stride, px, py, c, 255);
                continue;
            }
            bool in_corner_x = (px < x + radius + 1) || (px >= x + w - radius - 1);
            if (!in_corner_x) {
                if (c.a == 255) row[px] = solid;
                else blendPixel(fb, stride, px, py, c, 255);
                continue;
            }
            float d = roundedRectSdf(px + 0.5f, py + 0.5f, cx, cy, hx, hy, fr);
            if (d <= -0.5f) {
                if (c.a == 255) row[px] = solid;
                else blendPixel(fb, stride, px, py, c, 255);
            } else if (d < 0.5f) {
                uint8_t cov = static_cast<uint8_t>((0.5f - d) * 255.0f);
                blendPixel(fb, stride, px, py, c, cov);
            }
        }
    }
}

void SwitchGui::strokeRoundedRect(uint32_t* fb, int stride, int x, int y, int w, int h, int radius, UiColor c) {
    if (w <= 2 || h <= 2) return;
    if (radius > w / 2) radius = w / 2;
    if (radius > h / 2) radius = h / 2;

    int x0 = std::max(0, x);
    int y0 = std::max(0, y);
    int x1 = std::min(kWidth, x + w);
    int y1 = std::min(kHeight, y + h);

    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float hx = w * 0.5f;
    float hy = h * 0.5f;
    float fr = static_cast<float>(radius);

    for (int py = y0; py < y1; ++py) {
        bool top_or_bot = (py < y + radius + 2) || (py >= y + h - radius - 2);
        if (!top_or_bot) {
            blendPixel(fb, stride, x, py, c, 255);
            blendPixel(fb, stride, x + w - 1, py, c, 255);
            continue;
        }
        for (int px = x0; px < x1; ++px) {
            float d = roundedRectSdf(px + 0.5f, py + 0.5f, cx, cy, hx, hy, fr);
            float dist_edge = std::fabs(d + 0.5f);
            if (dist_edge < 1.0f) {
                uint8_t cov = static_cast<uint8_t>((1.0f - dist_edge) * 255.0f);
                blendPixel(fb, stride, px, py, c, cov);
            }
        }
    }
}

void SwitchGui::fillCircle(uint32_t* fb, int stride, float cx, float cy, float r, UiColor c) {
    int x0 = std::max(0, static_cast<int>(std::floor(cx - r - 1)));
    int y0 = std::max(0, static_cast<int>(std::floor(cy - r - 1)));
    int x1 = std::min(kWidth, static_cast<int>(std::ceil(cx + r + 1)));
    int y1 = std::min(kHeight, static_cast<int>(std::ceil(cy + r + 1)));
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            float dx = (px + 0.5f) - cx;
            float dy = (py + 0.5f) - cy;
            float d = std::sqrt(dx * dx + dy * dy) - r;
            if (d <= -0.5f) {
                blendPixel(fb, stride, px, py, c, 255);
            } else if (d < 0.5f) {
                uint8_t cov = static_cast<uint8_t>((0.5f - d) * 255.0f);
                blendPixel(fb, stride, px, py, c, cov);
            }
        }
    }
}

void SwitchGui::drawGrassLogo(uint32_t* fb, int stride, int x, int y, int size) {
    static const UiColor kGrass[4] = {
        {76, 166, 64, 255}, {92, 188, 76, 255}, {65, 148, 54, 255}, {106, 202, 85, 255}
    };
    static const UiColor kDirt[4] = {
        {121, 85, 58, 255}, {134, 96, 67, 255}, {109, 75, 50, 255}, {145, 104, 72, 255}
    };
    static const int kDepth[6] = {2, 3, 2, 2, 3, 2};

    int cell = size / 6;
    int actual = cell * 6;
    for (int gx = 0; gx < 6; ++gx) {
        for (int gy = 0; gy < 6; ++gy) {
            UiColor col = (gy < kDepth[gx])
                              ? kGrass[(gx * 3 + gy * 5) % 4]
                              : kDirt[(gx * 7 + gy * 3) % 4];
            fillRect(fb, stride, x + gx * cell, y + gy * cell, cell, cell, col);
        }
    }
    strokeRoundedRect(fb, stride, x - 1, y - 1, actual + 2, actual + 2, 4, UiColor{255, 255, 255, 90});
}

void SwitchGui::drawProgressBar(uint32_t* fb, int stride, int x, int y, int w, int h,
                                double ratio, UiColor fill_left, UiColor fill_right) {
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;

    int rad = h / 2;
    fillRoundedRect(fb, stride, x, y, w, h, rad, kInnerBg);
    strokeRoundedRect(fb, stride, x, y, w, h, rad, kBorder);

    int fw = static_cast<int>(w * ratio + 0.5);
    if (fw < 4) return;
    if (fw > w) fw = w;

    float cx = x + fw * 0.5f;
    float cy = y + h * 0.5f;
    float hx = fw * 0.5f;
    float hy = h * 0.5f;
    float fr = static_cast<float>(std::min(rad, fw / 2));

    int x0 = std::max(0, x);
    int y0 = std::max(0, y);
    int x1 = std::min(kWidth, x + fw);
    int y1 = std::min(kHeight, y + h);

    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            float d = roundedRectSdf(px + 0.5f, py + 0.5f, cx, cy, hx, hy, fr);
            if (d < 0.5f) {
                double t = (w > 1) ? static_cast<double>(px - x) / static_cast<double>(w - 1) : 0.0;
                uint32_t grad = lerpRgba(fill_left, fill_right, t);
                UiColor gc{
                    static_cast<uint8_t>(grad & 0xFF),
                    static_cast<uint8_t>((grad >> 8) & 0xFF),
                    static_cast<uint8_t>((grad >> 16) & 0xFF),
                    255
                };
                uint8_t cov = (d <= -0.5f) ? 255 : static_cast<uint8_t>((0.5f - d) * 255.0f);
                blendPixel(fb, stride, px, py, gc, cov);
            }
        }
    }
}

void SwitchGui::drawPill(uint32_t* fb, int stride, int x, int y, int h,
                         const UiFont& font, const std::string& text,
                         UiColor bg, UiColor fg, UiColor border) {
    int tw = font.measureWidth(text);
    int pw = tw + 26;
    fillRoundedRect(fb, stride, x, y, pw, h, h / 2, bg);
    strokeRoundedRect(fb, stride, x, y, pw, h, h / 2, border);
    int ty = y + (h - font.lineHeight()) / 2 - 1;
    drawText(fb, stride, font, x + 13, ty, text, fg);
}

void SwitchGui::drawText(uint32_t* fb, int stride, const UiFont& font,
                         int x, int y, const std::string& utf8, UiColor c, int max_width) {
    if (!font.isLoaded()) return;
    std::string text = (max_width > 0) ? font.truncateWithEllipsis(utf8, max_width) : utf8;
    const uint8_t* bmp = font.bitmapData();

    int pen_x = x;
    size_t i = 0;
    while (i < text.size()) {
        uint32_t cp = nextUtf8(text, i);
        const UiGlyph* g = font.findGlyph(cp);
        if (!g) g = font.findGlyph('?');
        if (!g) continue;

        if (g->w > 0 && g->h > 0) {
            const uint8_t* src = bmp + g->data_offset;
            int gx0 = pen_x + g->off_x;
            int gy0 = y + g->off_y;
            for (int row = 0; row < g->h; ++row) {
                int py = gy0 + row;
                if (py < 0 || py >= kHeight) continue;
                const uint8_t* srow = src + row * g->w;
                for (int col = 0; col < g->w; ++col) {
                    uint8_t a = srow[col];
                    if (a == 0) continue;
                    int px = gx0 + col;
                    if (px < 0 || px >= kWidth) continue;
                    blendPixel(fb, stride, px, py, c, a);
                }
            }
        }
        pen_x += g->advance;
    }
}

void SwitchGui::render(uint32_t* fb, int stride,
                       const AppState& state,
                       const SaveManager& save_mgr,
                       uint64_t tick) {
    bool ru = (state.getLang() == AppLang::RU);
    SaveInfoSnapshot snap = save_mgr.getSnapshot();
    auto profiles = save_mgr.getProfiles();
    JobSnapshot job = state.getJobSnapshot();
    auto logs = state.getRecentLogs(5);

    clear(fb, stride, kBg);

    // =========================================================================
    // 1. TOP HEADER BAR (0..78)
    // =========================================================================
    fillRect(fb, stride, 0, 0, kWidth, 76, kHeaderBg);
    fillRect(fb, stride, 0, 76, kWidth, 2, kBorder);

    drawGrassLogo(fb, stride, 32, 17, 42);
    drawText(fb, stride, font_32_, 90, 17, "NS Bedrock Injector", kTextMain);
    drawPill(fb, stride, 90 + font_32_.measureWidth("NS Bedrock Injector") + 20, 22, 32, font_20_, "v1.0.0", kInnerBg, kTextMuted, kBorder);

    // Right status pills in header
    int right_x = kWidth - 32;

    // Language badge
    std::string lang_txt = ru ? "RU" : "EN";
    int lang_w = font_20_.measureWidth(lang_txt) + 26;
    right_x -= lang_w;
    drawPill(fb, stride, right_x, 22, 32, font_20_, lang_txt, kCyanBg, kCyan, UiColor{56, 189, 248, 120});
    right_x -= 12;

    // Network badge
    std::string net_txt = state.has_network ? (ru ? "Wi-Fi подключён" : "LAN Online")
                                            : (ru ? "Нет сети" : "Offline");
    int net_w = font_20_.measureWidth(net_txt) + 26;
    right_x -= net_w;
    drawPill(fb, stride, right_x, 22, 32, font_20_, net_txt,
             state.has_network ? kGreenBg : kErrBg,
             state.has_network ? kGreen : kErr,
             state.has_network ? UiColor{62, 207, 142, 120} : UiColor{239, 68, 68, 120});

    // Optional Applet Mode warning pill
    if (state.is_applet_mode) {
        right_x -= 12;
        std::string app_txt = ru ? "Applet Mode (лучше через R)" : "Applet Mode (hold R)";
        int app_w = font_20_.measureWidth(app_txt) + 26;
        right_x -= app_w;
        drawPill(fb, stride, right_x, 22, 32, font_20_, app_txt,
                 kWarnBg, kWarn, UiColor{245, 158, 11, 140});
    }

    // =========================================================================
    // 2. TOP CARDS ROW (y = 98..328)
    // =========================================================================

    // --- LEFT CARD: LAN WEB SERVER HERO (x = 32..792, w = 760, h = 230) ---
    fillRoundedRect(fb, stride, 32, 98, 760, 230, 16, kCardBg);
    strokeRoundedRect(fb, stride, 32, 98, 760, 230, 16, kBorder);

    drawText(fb, stride, font_20_, 58, 118,
             ru ? "ВЕБ-ИНТЕРФЕЙС В ЛОКАЛЬНОЙ СЕТИ" : "LAN WEB INTERFACE",
             kTextMuted);

    if (state.has_network && !state.server_ip.empty()) {
        std::string url = "http://" + state.server_ip + ":" + std::to_string(state.server_port);
        fillRoundedRect(fb, stride, 56, 154, 712, 74, 14, kInnerBg);
        strokeRoundedRect(fb, stride, 56, 154, 712, 74, 14, UiColor{62, 207, 142, 130});

        int url_w = font_42_.measureWidth(url);
        int url_x = 56 + std::max(20, (712 - url_w) / 2);
        drawText(fb, stride, font_42_, url_x, 164, url, kGreen, 680);

        drawText(fb, stride, font_20_, 58, 244,
                 ru ? "Откройте этот адрес в браузере на ПК или телефоне в той же Wi-Fi сети."
                    : "Open this address in a browser on your PC or phone on the same Wi-Fi.",
                 kTextMain, 708);
        drawText(fb, stride, font_20_, 58, 276,
                 ru ? "Просто перетащите .mcaddon / .mcpack / .zip — всё распакуется само."
                    : "Drag & drop .mcaddon / .mcpack / .zip — extracts straight into the save.",
                 kTextMuted, 708);
    } else {
        fillRoundedRect(fb, stride, 56, 154, 712, 74, 14, kErrBg);
        strokeRoundedRect(fb, stride, 56, 154, 712, 74, 14, kErr);
        drawText(fb, stride, font_32_, 80, 170,
                 ru ? "Нет подключения к Wi-Fi / LAN" : "No Wi-Fi / LAN Connection",
                 kErr, 660);
        drawText(fb, stride, font_20_, 58, 250,
                 ru ? "Подключите Switch к локальной сети и нажмите кнопку Y для обновления."
                    : "Connect your Switch to Wi-Fi/LAN and press Y to refresh.",
                 kTextMuted, 708);
    }

    // --- RIGHT CARD: MINECRAFT SAVE INFO (x = 812..1248, w = 436, h = 230) ---
    fillRoundedRect(fb, stride, 812, 98, 436, 230, 16, kCardBg);
    strokeRoundedRect(fb, stride, 812, 98, 436, 230, 16, kBorder);

    drawText(fb, stride, font_20_, 836, 118,
             ru ? "СЕЙВ MINECRAFT BEDROCK" : "MINECRAFT BEDROCK SAVE",
             kTextMuted);

    bool save_ok = snap.mounted && snap.structure_valid;
    std::string ok_lbl = save_ok ? "OK" : "ERR";
    int ok_w = font_20_.measureWidth(ok_lbl) + 26;
    drawPill(fb, stride, 1224 - ok_w, 112, 30, font_20_, ok_lbl,
             save_ok ? kGreenBg : kErrBg,
             save_ok ? kGreen : kErr,
             save_ok ? UiColor{62, 207, 142, 120} : UiColor{239, 68, 68, 120});

    if (profiles.empty()) {
        drawText(fb, stride, font_24_, 836, 170,
                 ru ? "Сейв не найден" : "Save not found",
                 kErr, 388);
        drawText(fb, stride, font_20_, 836, 212,
                 ru ? "Запустите Minecraft хотя бы один раз." : "Launch Minecraft at least once.",
                 kTextMuted, 388);
    } else {
        std::string prof_line = snap.active_profile_name;
        if (profiles.size() > 1) {
            prof_line += " (" + std::to_string(snap.active_profile_index + 1) +
                         "/" + std::to_string(profiles.size()) + ")";
        }
        drawText(fb, stride, font_32_, 836, 152, prof_line, kTextMain, 388);

        if (save_ok) {
            drawText(fb, stride, font_20_, 836, 202,
                     (ru ? "Папка: " : "Path: ") + snap.display_base_path,
                     kCyan, 388);

            double used_ratio = 0.0;
            if (snap.total_bytes > 0) {
                used_ratio = static_cast<double>(snap.total_bytes - snap.free_bytes) /
                             static_cast<double>(snap.total_bytes);
            }
            UiColor bar_l = (used_ratio > 0.85) ? kWarn : kGreen;
            UiColor bar_r = (used_ratio > 0.85) ? kErr : kCyan;
            drawProgressBar(fb, stride, 836, 240, 388, 18, used_ratio, bar_l, bar_r);

            std::string space_str = (ru ? "Свободно: " : "Free: ") +
                                    formatBytes(snap.free_bytes) +
                                    (ru ? " из " : " / ") +
                                    formatBytes(snap.total_bytes);
            drawText(fb, stride, font_20_, 836, 270, space_str, kTextMuted, 388);
        } else {
            drawText(fb, stride, font_20_, 836, 208, snap.mount_error, kErr, 388);
        }
    }

    // =========================================================================
    // 3. LIVE INSTALLATION STATUS CARD (y = 346..478, h = 132)
    // =========================================================================
    fillRoundedRect(fb, stride, 32, 346, 1216, 132, 16, kCardBg);
    strokeRoundedRect(fb, stride, 32, 346, 1216, 132, 16, kBorder);

    drawText(fb, stride, font_20_, 58, 362,
             ru ? "СТАТУС УСТАНОВКИ" : "INSTALLATION STATUS",
             kTextMuted);

    if (job.phase == JobPhase::Idle) {
        // Gentle pulsing emerald dot
        uint8_t pulse = static_cast<uint8_t>(180 + 75 * std::sin(tick * 0.15));
        fillCircle(fb, stride, 68.0f, 422.0f, 8.0f, UiColor{62, 207, 142, pulse});
        drawText(fb, stride, font_24_, 90, 405,
                 ru ? "Готов к приёму аддонов из браузера..."
                    : "Ready — waiting for addon upload from browser...",
                 kTextMain, 1120);
    } else if (job.phase == JobPhase::Uploading) {
        double r = (job.bytes_total > 0)
                       ? static_cast<double>(job.bytes_done) / static_cast<double>(job.bytes_total)
                       : 0.0;
        std::string pct = std::to_string(static_cast<int>(r * 100.0)) + "%";
        drawText(fb, stride, font_24_, 58, 392,
                 (ru ? "Загрузка файла: " : "Receiving file: ") + job.filename,
                 kCyan, 1020);
        int pw = font_24_.measureWidth(pct);
        drawText(fb, stride, font_24_, 1220 - pw, 392, pct, kCyan);
        drawProgressBar(fb, stride, 58, 434, 1162, 18, r, kCyan, kGreen);
    } else if (job.phase == JobPhase::Analyzing) {
        drawText(fb, stride, font_24_, 58, 404,
                 (ru ? "Анализ архива: " : "Analyzing archive: ") + job.filename + "...",
                 kWarn, 1160);
    } else if (job.phase == JobPhase::Extracting || job.phase == JobPhase::Committing) {
        double r = (job.files_total > 0)
                       ? static_cast<double>(job.files_done) / static_cast<double>(job.files_total)
                       : 0.0;
        std::string pct = std::to_string(static_cast<int>(r * 100.0)) + "%";
        std::string act = (job.phase == JobPhase::Committing)
                              ? (ru ? "Сохранение сейва (commit): " : "Committing save: ")
                              : (ru ? "Распаковка в сейв: " : "Extracting to save: ");
        drawText(fb, stride, font_24_, 58, 390, act + job.current_pack, kWarn, 820);

        std::string stats = std::to_string(job.files_done) + " / " + std::to_string(job.files_total) +
                            (ru ? " файлов  •  коммитов: " : " files  •  commits: ") +
                            std::to_string(job.commits_done) + "  •  " + pct;
        int sw = font_20_.measureWidth(stats);
        drawText(fb, stride, font_20_, 1220 - sw, 395, stats, kTextMuted);

        drawProgressBar(fb, stride, 58, 434, 1162, 18, r, kWarn, kGreen);
    } else if (job.phase == JobPhase::Done) {
        fillCircle(fb, stride, 68.0f, 412.0f, 8.0f, kGreen);
        std::string headline = (ru ? "Готово! Установлено паков: " : "Done! Installed packs: ") +
                               std::to_string(job.results.size()) +
                               "  (" + std::to_string(job.files_done) +
                               (ru ? " файлов, коммитов: " : " files, commits: ") +
                               std::to_string(job.commits_done) + ")";
        drawText(fb, stride, font_24_, 90, 395, headline, kGreen, 1120);
        drawProgressBar(fb, stride, 58, 438, 1162, 14, 1.0, kGreen, kCyan);
    } else if (job.phase == JobPhase::Error) {
        fillCircle(fb, stride, 68.0f, 420.0f, 8.0f, kErr);
        drawText(fb, stride, font_24_, 90, 403,
                 (ru ? "Ошибка: " : "Error: ") + job.error,
                 kErr, 1120);
    }

    // =========================================================================
    // 4. RECENT ACTIVITY LOG CARD (y = 496..642, h = 146)
    // =========================================================================
    fillRoundedRect(fb, stride, 32, 496, 1216, 146, 16, kCardBg);
    strokeRoundedRect(fb, stride, 32, 496, 1216, 146, 16, kBorder);

    drawText(fb, stride, font_20_, 58, 510,
             ru ? "ПОСЛЕДНИЕ СОБЫТИЯ" : "RECENT ACTIVITY",
             kTextMuted);

    int log_y = 540;
    for (size_t i = 0; i < logs.size() && i < 4; ++i) {
        const auto& e = logs[logs.size() - std::min<size_t>(logs.size(), 4) + i];
        UiColor dot = kTextMuted;
        UiColor txt = kTextMain;
        if (e.level == "ok") { dot = kGreen; }
        else if (e.level == "warn") { dot = kWarn; txt = kWarn; }
        else if (e.level == "err") { dot = kErr; txt = kErr; }

        fillCircle(fb, stride, 64.0f, log_y + 12.0f, 4.5f, dot);
        drawText(fb, stride, font_20_, 80, log_y, e.timestamp, kTextDim);
        drawText(fb, stride, font_20_, 176, log_y, e.message, txt, 1046);
        log_y += 24;
    }

    // =========================================================================
    // 5. BOTTOM CONTROLS BAR (y = 658..720)
    // =========================================================================
    fillRect(fb, stride, 0, 658, kWidth, 2, kBorder);
    fillRect(fb, stride, 0, 660, kWidth, 60, kHeaderBg);

    int fx = 32;
    auto drawHint = [&](const std::string& key, const std::string& label, bool disabled = false) {
        UiColor kc = disabled ? kTextDim : kTextMain;
        UiColor lc = disabled ? kTextDim : kTextMuted;
        int kw = font_20_.measureWidth(key) + 20;
        fillRoundedRect(fb, stride, fx, 673, kw, 32, 8, kKeyBg);
        strokeRoundedRect(fb, stride, fx, 673, kw, 32, 8, kBorder);
        drawText(fb, stride, font_20_, fx + 10, 676, key, kc);
        fx += kw + 10;
        drawText(fb, stride, font_20_, fx, 676, label, lc);
        fx += font_20_.measureWidth(label) + 30;
    };

    bool busy = state.isBusy();
    drawHint("← →", ru ? "Профиль" : "Profile", busy || profiles.size() <= 1);
    drawHint("L", ru ? "Язык: RU/EN" : "Lang: RU/EN", false);
    drawHint("Y", ru ? "Обновить" : "Refresh", busy);

    if (busy) {
        std::string lock_txt = ru ? "Идёт запись — выход заблокирован" : "Writing save — exit locked";
        int lw = font_20_.measureWidth(lock_txt) + 26;
        drawPill(fb, stride, kWidth - 32 - lw, 673, 32, font_20_, lock_txt, kWarnBg, kWarn, kWarn);
    } else {
        std::string exit_lbl = ru ? "Выход" : "Exit";
        int kw = font_20_.measureWidth("+") + 22;
        int lw = font_20_.measureWidth(exit_lbl);
        int ex = kWidth - 32 - lw - 10 - kw;
        fillRoundedRect(fb, stride, ex, 673, kw, 32, 8, kKeyBg);
        strokeRoundedRect(fb, stride, ex, 673, kw, 32, 8, kBorder);
        drawText(fb, stride, font_20_, ex + 11, 676, "+", kTextMain);
        drawText(fb, stride, font_20_, ex + kw + 10, 676, exit_lbl, kTextMuted);
    }
}
