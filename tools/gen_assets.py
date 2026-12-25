"""Generate Homebrew Menu icon.jpg and anti-aliased UTF-8 font atlases for 1280x720 Switch GUI."""
import os
import struct
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Codepoints to bake: ASCII + full Russian Cyrillic + UI punctuation/symbols
CODEPOINTS = (
    list(range(0x20, 0x7F)) +
    list(range(0x0400, 0x0460)) +
    [0x00A0, 0x00AB, 0x00BB, 0x2013, 0x2014, 0x2022, 0x2026,
     0x2190, 0x2192, 0x25B6, 0x25C0, 0x2713]
)


def bake_font_atlas(ttf_path: str, pixel_size: int, out_path: str):
    font = ImageFont.truetype(ttf_path, pixel_size)
    ascent, descent = font.getmetrics()
    line_height = ascent + descent

    glyph_records = []
    bitmap_blob = bytearray()

    for cp in CODEPOINTS:
        ch = chr(cp)
        advance = int(round(font.getlength(ch)))
        if advance <= 0 and cp == 0x20:
            advance = max(4, pixel_size // 3)

        # Render glyph onto scratch image with padding so antialiasing never clips
        pad = 4
        canvas_w = max(pixel_size * 2, advance + pad * 4)
        canvas_h = line_height + pad * 4
        img = Image.new("L", (canvas_w, canvas_h), 0)
        draw = ImageDraw.Draw(img)
        draw.text((pad, pad), ch, fill=255, font=font)

        bbox = img.getbbox()
        if bbox is None:
            glyph_records.append((cp, 0, 0, 0, 0, advance, 0))
            continue

        x0, y0, x1, y1 = bbox
        gw = x1 - x0
        gh = y1 - y0
        off_x = x0 - pad
        off_y = y0 - pad

        data_off = len(bitmap_blob)
        cropped = img.crop((x0, y0, x1, y1))
        bitmap_blob.extend(cropped.tobytes())
        glyph_records.append((cp, gw, gh, off_x, off_y, advance, data_off))

    # Sort by codepoint for O(log N) binary search at runtime
    glyph_records.sort(key=lambda g: g[0])

    # Binary format ("UIF1"):
    # Header (16 bytes): magic(4)='UIF1', pixel_size(u16), line_height(u16), ascent(u16), glyph_count(u16), bitmap_size(u32)
    # Glyph table (16 bytes each): codepoint(u32), w(u16), h(u16), off_x(i16), off_y(i16), advance(u16), pad(u16), data_offset(u32) -> 20 bytes each!
    header = struct.pack(
        "<4sHHHHI",
        b"UIF1",
        pixel_size,
        line_height,
        ascent,
        len(glyph_records),
        len(bitmap_blob),
    )

    table = bytearray()
    for cp, gw, gh, off_x, off_y, adv, doff in glyph_records:
        table.extend(struct.pack("<IHHhhHHI", cp, gw, gh, off_x, off_y, adv, 0, doff))

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(header)
        f.write(table)
        f.write(bitmap_blob)

    print(f"Baked {os.path.basename(out_path)}: {len(glyph_records)} glyphs, {os.path.getsize(out_path)} bytes")


def generate_fonts():
    reg = r"C:\Windows\Fonts\segoeui.ttf"
    bold = r"C:\Windows\Fonts\segoeuib.ttf"
    semi = r"C:\Windows\Fonts\seguisb.ttf"
    if not os.path.exists(semi):
        semi = bold

    fonts_dir = os.path.join(ROOT, "romfs", "fonts")
    bake_font_atlas(reg, 20, os.path.join(fonts_dir, "ui_20.fnt"))
    bake_font_atlas(semi, 24, os.path.join(fonts_dir, "ui_24.fnt"))
    bake_font_atlas(bold, 32, os.path.join(fonts_dir, "ui_32.fnt"))
    bake_font_atlas(bold, 42, os.path.join(fonts_dir, "ui_42.fnt"))


def generate_icon():
    out_path = os.path.join(ROOT, "icon.jpg")
    size = 256
    img = Image.new("RGB", (size, size), (18, 22, 32))
    draw = ImageDraw.Draw(img)

    for y in range(size):
        t = y / (size - 1)
        r = int(18 + 10 * t)
        g = int(24 + 18 * t)
        b = int(38 + 20 * t)
        draw.line([(0, y), (size, y)], fill=(r, g, b))

    bx, by, bs = 48, 34, 160
    draw.rounded_rectangle([bx - 4, by - 4, bx + bs + 4, by + bs + 4], radius=14, fill=(10, 14, 20))
    cell = 20
    dirt_colors = [(121, 85, 58), (134, 96, 67), (109, 75, 50), (145, 104, 72)]
    grass_colors = [(76, 166, 64), (92, 188, 76), (65, 148, 54), (106, 202, 85)]
    grass_depth = [2, 3, 2, 2, 3, 2, 3, 2]

    for gx in range(8):
        for gy in range(8):
            px = bx + gx * cell
            py = by + gy * cell
            col = grass_colors[(gx * 3 + gy * 5) % len(grass_colors)] if gy < grass_depth[gx] else dirt_colors[(gx * 7 + gy * 3) % len(dirt_colors)]
            draw.rectangle([px, py, px + cell - 1, py + cell - 1], fill=col)

    draw.rectangle([bx, by, bx + bs - 1, by + bs - 1], outline=(255, 255, 255), width=2)

    cx, cy, rad = 186, 174, 38
    draw.ellipse([cx - rad - 3, cy - rad - 3, cx + rad + 3, cy + rad + 3], fill=(16, 22, 32))
    draw.ellipse([cx - rad, cy - rad, cx + rad, cy + rad], fill=(38, 184, 232))
    draw.rectangle([cx - 8, cy - 20, cx + 8, cy + 4], fill=(255, 255, 255))
    draw.polygon([(cx - 20, cy + 2), (cx + 20, cy + 2), (cx, cy + 22)], fill=(255, 255, 255))

    font_path = r"C:\Windows\Fonts\segoeuib.ttf"
    f_title = ImageFont.truetype(font_path, 22)
    title = "MC ADDON INJECTOR"
    tb = draw.textbbox((0, 0), title, font=f_title)
    tx = (size - (tb[2] - tb[0])) // 2
    draw.text((tx, 212), title, fill=(235, 245, 255), font=f_title)

    img.save(out_path, "JPEG", quality=92)
    print(f"Wrote {out_path} ({os.path.getsize(out_path)} bytes)")


if __name__ == "__main__":
    generate_fonts()
    generate_icon()
