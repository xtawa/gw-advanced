#!/usr/bin/env python3
"""Generate a clean 1-bit 10x18 bitmap font header for GW-Advanced 480x480 Recovery UI."""

import os
import sys
from PIL import Image, ImageDraw, ImageFont

FONT_PATH = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"
W, H = 10, 18
ROW_BYTES = (W + 7) // 8


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "recovery/ui/font.h"
    font = ImageFont.truetype(FONT_PATH, 15)
    lines = [
        "/* Auto-generated 10x18 1-bit bitmap font (ASCII 32..126) for GW-Advanced UI */",
        "#ifndef GW_FONT_H",
        "#define GW_FONT_H",
        "",
        f"#define FONT_W {W}",
        f"#define FONT_H {H}",
        f"#define FONT_ROW {ROW_BYTES}",
        "",
        f"static const unsigned char font_glyphs[95][{H * ROW_BYTES}] = {{",
    ]
    for code in range(32, 127):
        ch = chr(code)
        img = Image.new("L", (W, H), 0)
        draw = ImageDraw.Draw(img)
        draw.text((0, 0), ch, fill=255, font=font)
        buf = []
        for y in range(H):
            for rb in range(ROW_BYTES):
                byte = 0
                for bit in range(8):
                    x = rb * 8 + bit
                    if x < W and img.getpixel((x, y)) >= 110:
                        byte |= 0x80 >> bit
                buf.append(f"0x{byte:02x}")
        safe_ch = ch.replace("\\", "\\\\").replace("*/", "* /")
        lines.append(f"    {{ {', '.join(buf)} }}, /* 0x{code:02x} '{safe_ch}' */")
    lines.extend(["};", "", "#endif /* GW_FONT_H */", ""])
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "w") as f:
        f.write("\n".join(lines))
    print(f"Generated {out} ({W}x{H}, 95 glyphs)")


if __name__ == "__main__":
    main()
