#!/usr/bin/env python3
"""
Generate all crisp native 480x480 circular AMOLED PNG assets for TWRP `watch_round480`.
Deterministic, zero external binary blobs needed in Git.

Usage:
    python3 twrp/theme/watch_round480/generate_assets.py [out_images_dir]
"""
import math
import os
import sys
from pathlib import Path
from PIL import Image, ImageDraw

BG_CARD = (22, 34, 48, 255)
BG_CARD_ALT = (17, 28, 40, 255)
BORDER_CARD = (38, 62, 86, 255)
ACCENT = (0, 184, 212, 255)
ACCENT_DIM = (0, 120, 145, 255)
TEXT_FG = (240, 246, 252, 255)
MUTED = (148, 163, 184, 255)
GREEN = (74, 222, 128, 255)
RED = (248, 113, 113, 255)
TRANSP = (0, 0, 0, 0)


def rounded_panel(w: int, h: int, fill=BG_CARD, outline=BORDER_CARD, radius=16, border=2):
    img = Image.new("RGBA", (w, h), TRANSP)
    d = ImageDraw.Draw(img)
    r = min(radius, w // 2, h // 2)
    d.rounded_rectangle([1, 1, w - 2, h - 2], radius=r, fill=fill, outline=outline, width=border)
    return img


def icon_canvas(size: int = 52):
    return Image.new("RGBA", (size, size), TRANSP)


def draw_back(size=52):
    img = icon_canvas(size)
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([2, 2, size - 3, size - 3], radius=14, fill=BG_CARD_ALT, outline=BORDER_CARD, width=2)
    pts = [(31, 15), (19, 26), (31, 37)]
    d.line(pts, fill=TEXT_FG, width=4, joint="curve")
    return img


def draw_home(size=52):
    img = icon_canvas(size)
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([2, 2, size - 3, size - 3], radius=14, fill=BG_CARD_ALT, outline=ACCENT, width=2)
    d.ellipse([15, 15, 37, 37], outline=ACCENT, width=4)
    return img


def draw_console(size=52):
    img = icon_canvas(size)
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([2, 2, size - 3, size - 3], radius=14, fill=BG_CARD_ALT, outline=BORDER_CARD, width=2)
    for y in (17, 26, 35):
        d.line([(14, y), (38, y)], fill=TEXT_FG, width=3)
    return img


def draw_arrow_btn(direction: str, w=81, h=72):
    img = rounded_panel(w, h, fill=BG_CARD, outline=ACCENT, radius=16)
    d = ImageDraw.Draw(img)
    cx, cy = w // 2, h // 2
    if direction == "right":
        pts = [(cx - 8, cy - 14), (cx + 10, cy), (cx - 8, cy + 14)]
    else:
        pts = [(cx + 8, cy - 14), (cx - 10, cy), (cx + 8, cy + 14)]
    d.line(pts, fill=ACCENT, width=5, joint="curve")
    return img


def draw_qbtn_symbol(kind: str, w=81, h=72):
    img = rounded_panel(w, h, fill=BG_CARD, outline=BORDER_CARD, radius=16)
    d = ImageDraw.Draw(img)
    cx, cy = w // 2, h // 2
    if kind == "accept":
        d.line([(cx - 14, cy), (cx - 4, cy + 12), (cx + 16, cy - 12)], fill=GREEN, width=5)
    elif kind == "accept_transp":
        img = Image.new("RGBA", (w, h), TRANSP)
        d = ImageDraw.Draw(img)
        d.line([(cx - 14, cy), (cx - 4, cy + 12), (cx + 16, cy - 12)], fill=GREEN, width=5)
    elif kind == "delete":
        d.line([(cx - 12, cy - 12), (cx + 12, cy + 12)], fill=RED, width=5)
        d.line([(cx + 12, cy - 12), (cx - 12, cy + 12)], fill=RED, width=5)
    elif kind == "refresh":
        d.arc([cx - 14, cy - 14, cx + 14, cy + 14], 30, 320, fill=ACCENT, width=4)
    elif kind == "storage":
        d.rounded_rectangle([cx - 16, cy - 12, cx + 16, cy + 12], radius=4, outline=TEXT_FG, width=3)
        d.line([(cx - 10, cy + 4), (cx + 10, cy + 4)], fill=ACCENT, width=3)
    elif kind == "addzip":
        d.line([(cx - 12, cy), (cx + 12, cy)], fill=ACCENT, width=4)
        d.line([(cx, cy - 12), (cx, cy + 12)], fill=ACCENT, width=4)
    elif kind in ("enc_en", "enc_dis"):
        col = GREEN if kind == "enc_en" else MUTED
        d.rounded_rectangle([cx - 12, cy - 2, cx + 12, cy + 14], radius=3, outline=col, width=3)
        d.arc([cx - 8, cy - 14, cx + 8, cy + 2], 180, 360, fill=col, width=3)
    elif kind == "folder":
        d.rounded_rectangle([cx - 16, cy - 8, cx + 16, cy + 12], radius=3, outline=ACCENT, width=3)
        d.rectangle([cx - 16, cy - 13, cx - 2, cy - 8], fill=ACCENT)
    else:
        d.ellipse([cx - 12, cy - 12, cx + 12, cy + 12], outline=ACCENT, width=4)
    return img


def draw_check_radio(kind: str, checked: bool, size: int):
    img = icon_canvas(size)
    d = ImageDraw.Draw(img)
    pad = max(3, size // 6)
    if kind == "checkbox":
        d.rounded_rectangle(
            [pad, pad, size - pad - 1, size - pad - 1],
            radius=max(4, size // 6),
            fill=ACCENT if checked else BG_CARD_ALT,
            outline=ACCENT if checked else BORDER_CARD,
            width=2,
        )
        if checked:
            d.line(
                [(pad + 5, size // 2), (size // 2 - 2, size - pad - 6), (size - pad - 4, pad + 6)],
                fill=(11, 17, 23, 255),
                width=3,
            )
    else:
        d.ellipse(
            [pad, pad, size - pad - 1, size - pad - 1],
            fill=BG_CARD_ALT,
            outline=ACCENT if checked else BORDER_CARD,
            width=2,
        )
        if checked:
            in_pad = pad + max(4, size // 5)
            d.ellipse([in_pad, in_pad, size - in_pad - 1, size - in_pad - 1], fill=ACCENT)
    return img


def draw_small_icon(kind: str, size=34):
    img = icon_canvas(size)
    d = ImageDraw.Draw(img)
    cx, cy = size // 2, size // 2
    if kind == "folder":
        d.rounded_rectangle([4, 10, size - 5, size - 6], radius=4, fill=(24, 58, 82, 255), outline=ACCENT, width=2)
        d.rectangle([4, 7, 16, 11], fill=ACCENT)
    elif kind == "file":
        d.rounded_rectangle([7, 4, size - 7, size - 4], radius=3, fill=BG_CARD, outline=MUTED, width=2)
        d.line([(11, 13), (size - 11, 13)], fill=TEXT_FG, width=2)
        d.line([(11, 19), (size - 11, 19)], fill=MUTED, width=2)
    elif kind == "close":
        d.line([(8, 8), (size - 8, size - 8)], fill=RED, width=4)
        d.line([(size - 8, 8), (8, size - 8)], fill=RED, width=4)
    elif kind == "backspace":
        d.polygon([(7, cy), (14, 9), (size - 5, 9), (size - 5, size - 9), (14, size - 9)], outline=TEXT_FG, width=2)
    elif kind == "enter":
        d.line([(size - 7, 9), (size - 7, cy + 2), (9, cy + 2)], fill=ACCENT, width=3)
        d.line([(15, cy - 4), (9, cy + 2), (15, cy + 8)], fill=ACCENT, width=3)
    elif kind in ("shift", "shift_fill"):
        pts = [(cx, 6), (size - 6, cy + 2), (cx + 5, cy + 2), (cx + 5, size - 6),
               (cx - 5, size - 6), (cx - 5, cy + 2), (6, cy + 2)]
        d.polygon(pts, fill=ACCENT if kind == "shift_fill" else None, outline=TEXT_FG)
    elif kind == "space":
        d.line([(6, size - 10), (6, size - 6), (size - 6, size - 6), (size - 6, size - 10)], fill=TEXT_FG, width=3)
    elif kind.startswith("arrow_"):
        if kind == "arrow_left":
            d.line([(22, 9), (11, cy), (22, size - 9)], fill=TEXT_FG, width=3)
        elif kind == "arrow_right":
            d.line([(12, 9), (23, cy), (12, size - 9)], fill=TEXT_FG, width=3)
        elif kind == "arrow_up":
            d.line([(9, 22), (cx, 11), (size - 9, 22)], fill=TEXT_FG, width=3)
        else:
            d.line([(9, 12), (cx, 23), (size - 9, 12)], fill=TEXT_FG, width=3)
    else:
        d.rounded_rectangle([6, 6, size - 6, size - 6], radius=6, outline=ACCENT, width=2)
    return img


def draw_slider_assets(out_dir: Path):
    w, h = 348, 60
    # Empty track
    track = rounded_panel(w, h, fill=(14, 23, 34, 255), outline=ACCENT, radius=30, border=2)
    track.save(out_dir / "slider.png")
    # Filled / used track
    used = rounded_panel(w, h, fill=(0, 110, 132, 255), outline=ACCENT, radius=30, border=2)
    used.save(out_dir / "slider_used.png")
    # Circular cyan swipe knob
    kw, kh = 68, 56
    knob = Image.new("RGBA", (kw, kh), TRANSP)
    d = ImageDraw.Draw(knob)
    d.rounded_rectangle([2, 2, kw - 3, kh - 3], radius=26, fill=ACCENT, outline=(180, 244, 255, 255), width=2)
    # Double chevron >>
    for dx in (-6, 6):
        d.line([(kw // 2 + dx - 5, kh // 2 - 10), (kw // 2 + dx + 5, kh // 2), (kw // 2 + dx - 5, kh // 2 + 10)],
               fill=(11, 17, 23, 255), width=4)
    knob.save(out_dir / "slider_touch.png")


def draw_progress_assets(out_dir: Path):
    w, h = 348, 22
    rounded_panel(w, h, fill=BG_CARD_ALT, outline=BORDER_CARD, radius=11, border=2).save(out_dir / "progress_empty.png")
    rounded_panel(w, h, fill=ACCENT, outline=ACCENT, radius=11, border=1).save(out_dir / "progress_fill.png")
    # 12-frame indeterminate shimmer animation
    for i in range(1, 13):
        img = rounded_panel(w, h, fill=BG_CARD_ALT, outline=BORDER_CARD, radius=11, border=2)
        d = ImageDraw.Draw(img)
        seg_w = 88
        pos = int(((i - 1) / 12.0) * (w - seg_w - 8)) + 4
        d.rounded_rectangle([pos, 4, pos + seg_w, h - 5], radius=7, fill=ACCENT)
        img.save(out_dir / f"indeterminate{i:03d}.png")


def draw_splash_assets(out_dir: Path):
    logo = Image.new("RGBA", (150, 150), TRANSP)
    d = ImageDraw.Draw(logo)
    d.ellipse([6, 6, 144, 144], fill=(14, 23, 34, 255), outline=ACCENT, width=6)
    d.ellipse([24, 24, 126, 126], outline=BORDER_CARD, width=3)
    # Stylized watch crown / TWRP wave emblem
    d.line([(46, 56), (104, 56)], fill=TEXT_FG, width=7)
    d.line([(75, 56), (75, 108)], fill=ACCENT, width=7)
    logo.save(out_dir / "splashlogo.png")

    tw = Image.new("RGBA", (220, 40), TRANSP)
    d2 = ImageDraw.Draw(tw)
    d2.rounded_rectangle([2, 2, 217, 37], radius=18, fill=BG_CARD, outline=ACCENT, width=2)
    tw.save(out_dir / "splashteamwin.png")


def generate_all(out_dir: Path):
    out_dir.mkdir(parents=True, exist_ok=True)

    # Primary button backgrounds (exact safe-chord dimensions)
    rounded_panel(168, 72, fill=BG_CARD, outline=BORDER_CARD, radius=16).save(out_dir / "main_button.png")
    rounded_panel(168, 44, fill=BG_CARD, outline=BORDER_CARD, radius=12).save(out_dir / "main_button_half_height.png")
    rounded_panel(348, 72, fill=BG_CARD, outline=ACCENT_DIM, radius=16).save(out_dir / "main_button_full_width.png")
    rounded_panel(348, 44, fill=BG_CARD, outline=BORDER_CARD, radius=12).save(out_dir / "main_button_half_height_full_width.png")
    rounded_panel(81, 72, fill=BG_CARD, outline=BORDER_CARD, radius=16).save(out_dir / "main_button_quarter_width.png")
    rounded_panel(112, 48, fill=BG_CARD, outline=BORDER_CARD, radius=12).save(out_dir / "tab_3.png")

    # Quick action buttons
    draw_arrow_btn("right").save(out_dir / "q_btn_arrow_right.png")
    draw_arrow_btn("left").save(out_dir / "q_btn_arrow_left.png")
    for fname, kind in [
        ("q_btn_storage.png", "storage"),
        ("q_btn_refresh.png", "refresh"),
        ("q_btn_accept.png", "accept"),
        ("q_btn_accept_transp.png", "accept_transp"),
        ("q_btn_addzip.png", "addzip"),
        ("q_btn_encryption_dis.png", "enc_dis"),
        ("q_btn_encryption_en.png", "enc_en"),
        ("q_btn_delete.png", "delete"),
        ("q_btn_reset.png", "refresh"),
        ("q_btn_folder.png", "folder"),
    ]:
        draw_qbtn_symbol(kind).save(out_dir / fname)

    # Bottom circular navbar buttons
    draw_back(52).save(out_dir / "back.png")
    draw_home(52).save(out_dir / "home.png")
    draw_console(52).save(out_dir / "console.png")

    # Checkboxes & radio icons
    draw_check_radio("checkbox", False, 34).save(out_dir / "checkbox_false.png")
    draw_check_radio("checkbox", True, 34).save(out_dir / "checkbox_true.png")
    draw_check_radio("checkbox", False, 26).save(out_dir / "checkbox_false_small.png")
    draw_check_radio("checkbox", True, 26).save(out_dir / "checkbox_true_small.png")
    draw_check_radio("radio", False, 32).save(out_dir / "radio_false.png")
    draw_check_radio("radio", True, 32).save(out_dir / "radio_true.png")

    # Small utility & keyboard icons
    for fname, kind in [
        ("file.png", "file"),
        ("folder.png", "folder"),
        ("unlock_icon.png", "generic"),
        ("kb_hide.png", "arrow_down"),
        ("kb_show.png", "arrow_up"),
        ("grid_less.png", "generic"),
        ("grid_more.png", "generic"),
        ("handle.png", "generic"),
        ("backspace.png", "backspace"),
        ("enter.png", "enter"),
        ("shift.png", "shift"),
        ("shift_fill.png", "shift_fill"),
        ("space.png", "space"),
        ("close.png", "close"),
        ("kb_arrow_left.png", "arrow_left"),
        ("kb_arrow_right.png", "arrow_right"),
        ("kb_arrow_up.png", "arrow_up"),
        ("kb_arrow_down.png", "arrow_down"),
    ]:
        draw_small_icon(kind, 34).save(out_dir / fname)

    draw_slider_assets(out_dir)
    draw_progress_assets(out_dir)
    draw_splash_assets(out_dir)


if __name__ == "__main__":
    default_out = Path(__file__).resolve().parent / "images"
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else default_out
    generate_all(out)
    count = len(list(out.glob("*.png")))
    print(f"Generated {count} native 480x480 TWRP theme PNG assets in {out}")
