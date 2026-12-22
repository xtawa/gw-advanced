#!/usr/bin/env python3
"""
Audit TWRP `watch_round480` theme integrity, circular geometry containment (R=240),
libguitwrp_defaults.go Soong parser compatibility, and render 6 true-scale 480x480
circular AMOLED watch previews using the real ui.xml coordinates and generated assets.
"""
import argparse
import math
import os
import re
import shutil
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

REPO_ROOT = Path(__file__).resolve().parents[2]
THEME_DIR = REPO_ROOT / "twrp" / "theme" / "watch_round480"
GEN_SCRIPT = THEME_DIR / "generate_assets.py"

sys.path.insert(0, str(THEME_DIR))
import generate_assets  # noqa: E402


def load_font(size: int, bold: bool = False):
    candidates = [
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf" if bold else "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf" if bold else "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    ]
    for p in candidates:
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def parse_ui_vars(ui_xml_path: Path):
    tree = ET.parse(ui_xml_path)
    root = tree.getroot()
    variables = {}
    for var in root.findall("./variables/variable"):
        variables[var.attrib["name"]] = var.attrib["value"]
    resources = {}
    for res in root.findall("./resources/*"):
        resources[res.attrib["name"]] = (res.tag, res.attrib.get("filename", ""))
    return root, variables, resources


def check_soong_parser_compat(ui_xml_path: Path, splash_xml_path: Path):
    """Mirror exact parsing rules in TeamWin gui/libguitwrp_defaults.go lines 99-119."""
    ui_txt = ui_xml_path.read_text(encoding="utf-8")
    sp_txt = splash_xml_path.read_text(encoding="utf-8")
    assert "{themeversion}" in ui_txt, "ui.xml missing {themeversion} placeholder"
    assert "{themeversion}" in sp_txt, "splash.xml missing {themeversion} placeholder"
    found_font_m = False
    found_res = False
    for line in ui_txt.splitlines():
        if 'name="font_m"' in line:
            parts = line.split('"')
            assert len(parts) > 5, f"libguitwrp_defaults.go font_m split too short: {line}"
            fs = int(parts[5])
            assert 10 <= fs <= 40, f"Unexpected font_m size: {fs}"
            found_font_m = True
        if "resolution" in line:
            parts = line.split('"')
            assert len(parts) > 1, f"libguitwrp_defaults.go resolution split failed: {line}"
            w = int(parts[1])
            assert w == 480, f"Expected resolution width 480, got {w}"
            found_res = True
    assert found_font_m, "font_m line not found"
    assert found_res, "resolution line not found"


def rect_max_radius(x: int, y: int, w: int, h: int, cx=240.0, cy=240.0) -> float:
    corners = [(x, y), (x + w, y), (x, y + h), (x + w, y + h)]
    return max(math.hypot(px - cx, py - cy) for px, py in corners)


def rects_overlap(a, b) -> bool:
    ax, ay, aw, ah = a
    bx, by, bw, bh = b
    return not (ax + aw <= bx or bx + bw <= ax or ay + ah <= by or by + bh <= ay)


def audit_geometry(variables: dict, img_dir: Path):
    iv = lambda k: int(variables[k])
    btn_w, btn_h = Image.open(img_dir / "main_button.png").size
    q_w, q_h = Image.open(img_dir / "q_btn_arrow_right.png").size
    sl_w, sl_h = Image.open(img_dir / "slider.png").size
    nav_w, nav_h = Image.open(img_dir / "back.png").size

    pages_boxes = {
        "main2": [
            ("Install", iv("col1_x_left"), iv("row1_y"), btn_w, btn_h),
            ("Wipe", iv("col1_x_right"), iv("row1_y"), btn_w, btn_h),
            ("Backup", iv("col1_x_left"), iv("row6_y"), btn_w, btn_h),
            ("Restore", iv("col1_x_right"), iv("row6_y"), btn_w, btn_h),
            ("Reboot", iv("col1_x_left"), iv("row11_y"), btn_w, btn_h),
            ("NextPage", iv("btn4_col4_x"), iv("row11_y"), q_w, q_h),
        ],
        "main3": [
            ("Mount", iv("col1_x_left"), iv("row1_y"), btn_w, btn_h),
            ("Settings", iv("col1_x_right"), iv("row1_y"), btn_w, btn_h),
            ("Files", iv("col1_x_left"), iv("row6_y"), btn_w, btn_h),
            ("Wi-Fi/Web", iv("col1_x_right"), iv("row6_y"), btn_w, btn_h),
            ("PrevPage", iv("col1_x_left"), iv("row11_y"), q_w, q_h),
            ("Advanced", iv("col1_x_right"), iv("row11_y"), btn_w, btn_h),
        ],
        "gw_wifi": [
            ("Arm/Disarm", iv("col1_x_left"), iv("row8_y"), btn_w, btn_h),
            ("NewPIN", iv("col1_x_right"), iv("row8_y"), btn_w, btn_h),
            ("Reconn", iv("col1_x_left"), iv("row11_y"), btn_w, btn_h),
            ("APMode", iv("col1_x_right"), iv("row11_y"), btn_w, btn_h),
        ],
        "confirm_slider": [
            ("Slider", iv("indent"), iv("slider_y"), sl_w, sl_h),
        ],
        "navbar": [
            ("Back", iv("back_button_x") - nav_w // 2, iv("navbar_btn_y") - nav_h // 2, nav_w, nav_h),
            ("Home", iv("center_x") - nav_w // 2, iv("navbar_btn_y") - nav_h // 2, nav_w, nav_h),
            ("Console", iv("console_button_x") - nav_w // 2, iv("navbar_btn_y") - nav_h // 2, nav_w, nav_h),
        ],
    }

    report = {}
    for pname, boxes in pages_boxes.items():
        worst_r = 0.0
        for name, x, y, w, h in boxes:
            r = rect_max_radius(x, y, w, h)
            worst_r = max(worst_r, r)
            assert r <= 236.0, f"CLIPPING on {pname}.{name} ({x},{y},{w}x{h}): corner r={r:.1f} > 236"
        # Pairwise non-overlap check
        for i in range(len(boxes)):
            for j in range(i + 1, len(boxes)):
                a, b = boxes[i], boxes[j]
                assert not rects_overlap(a[1:], b[1:]), f"OVERLAP on {pname}: {a[0]} vs {b[0]}"
        report[pname] = round(worst_r, 1)
    return report


def check_resources_and_watch_parity(ui_root, resources: dict, variables: dict, img_dir: Path, watch_xml_path: Path = None):
    # Verify every image/animation declared in ui.xml exists in img_dir
    for name, (tag, fname) in resources.items():
        if tag == "image":
            p = img_dir / f"{fname}.png"
            assert p.exists(), f"Missing generated PNG for resource {name}: {p}"
        elif tag == "animation":
            p = img_dir / f"{fname}001.png"
            assert p.exists(), f"Missing animation frame 001 for {name}: {p}"
    # Verify splash assets exist
    for s in ("splashlogo.png", "splashteamwin.png"):
        assert (img_dir / s).exists(), f"Missing splash asset {s}"
    # Verify against upstream watch.xml if available
    if watch_xml_path and watch_xml_path.exists():
        txt = watch_xml_path.read_text(encoding="utf-8")
        imgs = set(re.findall(r'(?:resource|checked|unchecked|folder|file|selected|unselected|empty|full)="([^"]+)"', txt))
        missing_imgs = imgs - set(resources.keys())
        assert not missing_imgs, f"Resources referenced in watch.xml missing from ui.xml: {sorted(missing_imgs)}"
    # Verify variable parity against upstream watch_mdpi/ui.xml if available
    mdpi_ui = Path("/tmp/twrp_upstream/gui/theme/watch_mdpi/ui.xml")
    if mdpi_ui.exists():
        _, mdpi_vars, _ = parse_ui_vars(mdpi_ui)
        missing_vars = set(mdpi_vars.keys()) - set(variables.keys())
        assert not missing_vars, f"Variables from watch_mdpi missing in watch_round480: {sorted(missing_vars)}"


def make_watch_frame(variables: dict, img_dir: Path, batt_text="86%+ WPC 33.4C", wifi_text="STA 192.168.1.42", hot=False):
    iv = lambda k: int(variables[k])
    canvas = Image.new("RGBA", (480, 480), (11, 17, 23, 255))
    d = ImageDraw.Draw(canvas)
    # Status bar background + accent divider
    d.rectangle([0, 0, 480, iv("header_height")], fill=(14, 23, 34, 255))
    d.rectangle([88, 82, 392, 84], fill=(0, 184, 212, 255))
    f_s = load_font(16, bold=True)
    batt_col = (248, 113, 113, 255) if hot else (74, 222, 128, 255)
    d.text((240, 38), batt_text, fill=batt_col, font=f_s, anchor="mm")
    d.text((240, 62), wifi_text, fill=(0, 184, 212, 255), font=f_s, anchor="mm")

    # Navbar
    d.rectangle([0, iv("navbar_y"), 480, 480], fill=(7, 11, 16, 255))
    d.rectangle([88, iv("navbar_y"), 392, iv("navbar_y") + 2], fill=(28, 43, 58, 255))
    for res_name, cx in [
        ("back", iv("back_button_x")),
        ("home", iv("center_x")),
        ("console", iv("console_button_x")),
    ]:
        ic = Image.open(img_dir / f"{res_name}.png").convert("RGBA")
        canvas.alpha_composite(ic, (cx - ic.width // 2, iv("navbar_btn_y") - ic.height // 2))
    return canvas


def paste_btn(canvas, img_dir: Path, x: int, y: int, label: str, res="main_button", font_sz=22, accent_border=False):
    im = Image.open(img_dir / f"{res}.png").convert("RGBA")
    if accent_border:
        d0 = ImageDraw.Draw(im)
        d0.rounded_rectangle([1, 1, im.width - 2, im.height - 2], radius=16, outline=(0, 184, 212, 255), width=3)
    canvas.alpha_composite(im, (x, y))
    if label:
        d = ImageDraw.Draw(canvas)
        f = load_font(font_sz, bold=True)
        d.text((x + im.width // 2, y + im.height // 2), label, fill=(240, 246, 252, 255), font=f, anchor="mm")


def apply_circular_watch_mask(canvas: Image.Image) -> Image.Image:
    out = Image.new("RGBA", (480, 480), (0, 0, 0, 255))
    mask = Image.new("L", (480, 480), 0)
    md = ImageDraw.Draw(mask)
    md.ellipse([2, 2, 477, 477], fill=255)
    out.paste(canvas, (0, 0), mask)
    d = ImageDraw.Draw(out)
    # Subtle titanium watch bezel ring
    d.ellipse([1, 1, 478, 478], outline=(58, 76, 94, 255), width=3)
    return out.convert("RGB")


def render_previews(variables: dict, img_dir: Path, out_dir: Path):
    out_dir.mkdir(parents=True, exist_ok=True)
    iv = lambda k: int(variables[k])
    f_title = load_font(18, bold=True)
    f_m = load_font(17, bold=False)
    f_s = load_font(15, bold=False)

    # 1. main2 (TWRP Home 1)
    c = make_watch_frame(variables, img_dir, "86%+ WPC 33.4C", "STA 192.168.1.42")
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row1_y"), "Install")
    paste_btn(c, img_dir, iv("col1_x_right"), iv("row1_y"), "Wipe")
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row6_y"), "Backup")
    paste_btn(c, img_dir, iv("col1_x_right"), iv("row6_y"), "Restore")
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row11_y"), "Reboot")
    paste_btn(c, img_dir, iv("btn4_col4_x"), iv("row11_y"), "", res="q_btn_arrow_right")
    apply_circular_watch_mask(c).save(out_dir / "01_twrp_main2.png")

    # 2. main3 (TWRP Home 2 with Wi-Fi / Web entry)
    c = make_watch_frame(variables, img_dir, "87%+ WPC 33.8C", "STA 192.168.1.42")
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row1_y"), "Mount")
    paste_btn(c, img_dir, iv("col1_x_right"), iv("row1_y"), "Settings")
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row6_y"), "Files")
    paste_btn(c, img_dir, iv("col1_x_right"), iv("row6_y"), "Wi-Fi / Web", font_sz=20, accent_border=True)
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row11_y"), "", res="q_btn_arrow_left")
    paste_btn(c, img_dir, iv("col1_x_right"), iv("row11_y"), "Advanced", font_sz=21)
    apply_circular_watch_mask(c).save(out_dir / "02_twrp_main3.png")

    # 3. gw_wifi (Wi-Fi ADB & Web Portal :8080 page)
    c = make_watch_frame(variables, img_dir, "88%+ WPC 34.1C", "STA 192.168.1.42")
    d = ImageDraw.Draw(c)
    d.text((240, iv("row1_y") + 10), "Wi-Fi ADB & Web Portal (:8080)", fill=(0, 184, 212, 255), font=f_title, anchor="mm")
    d.text((240, iv("row3_y") + 10), "STA: 192.168.1.42  (HomeWiFi)", fill=(240, 246, 252, 255), font=f_m, anchor="mm")
    d.text((240, iv("row5_y") + 10), "ADB:5555 [READY]  PIN: 482917", fill=(74, 222, 128, 255), font=f_m, anchor="mm")
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row8_y"), "Disarm Web", font_sz=20, accent_border=True)
    paste_btn(c, img_dir, iv("col1_x_right"), iv("row8_y"), "New PIN", font_sz=20)
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row11_y"), "Wi-Fi Reconn", font_sz=19)
    paste_btn(c, img_dir, iv("col1_x_right"), iv("row11_y"), "AP Mode", font_sz=20)
    apply_circular_watch_mask(c).save(out_dir / "03_twrp_gw_wifi.png")

    # 4. reboot (including NetOdin Wireless Download)
    c = make_watch_frame(variables, img_dir, "88%+ WPC 34.2C", "STA 192.168.1.42")
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row1_y"), "System")
    paste_btn(c, img_dir, iv("col1_x_right"), iv("row1_y"), "Power Off", font_sz=20)
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row6_y"), "Recovery", font_sz=21)
    paste_btn(c, img_dir, iv("col1_x_right"), iv("row6_y"), "Download", font_sz=21)
    paste_btn(c, img_dir, iv("col1_x_left"), iv("row11_y"), "Fastboot", font_sz=21)
    paste_btn(c, img_dir, iv("col1_x_right"), iv("row11_y"), "NetOdin DL", font_sz=20, accent_border=True)
    apply_circular_watch_mask(c).save(out_dir / "04_twrp_reboot.png")

    # 5. confirm_slider (ergonomic 82% swipe trigger + 2x vertical corridor)
    c = make_watch_frame(variables, img_dir, "88%+ WPC 34.5C", "STA 192.168.1.42")
    d = ImageDraw.Draw(c)
    d.text((240, 126), "Install Image -> /recovery", fill=(0, 184, 212, 255), font=load_font(20, True), anchor="mm")
    d.text((240, 166), "twrp-sm-l705f-v1.0.img (62 MB)", fill=(240, 246, 252, 255), font=f_m, anchor="mm")
    d.text((240, 204), "Swipe >= 82% right to confirm", fill=(148, 163, 184, 255), font=f_s, anchor="mm")
    d.text((240, 234), "(2x vertical margin, zero bezel clip)", fill=(74, 222, 128, 255), font=f_s, anchor="mm")
    sl = Image.open(img_dir / "slider.png").convert("RGBA")
    kn = Image.open(img_dir / "slider_touch.png").convert("RGBA")
    sx, sy = iv("indent"), iv("slider_y")
    c.alpha_composite(sl, (sx, sy))
    c.alpha_composite(kn, (sx + 4, sy + 2))
    d = ImageDraw.Draw(c)
    d.text((sx + sl.width // 2 + 24, sy + sl.height // 2), "Swipe to Flash", fill=(240, 246, 252, 255), font=load_font(20, True), anchor="mm")
    apply_circular_watch_mask(c).save(out_dir / "05_twrp_confirm_slider.png")

    # 6. list_install (58px ergonomic touch rows inside safe chord)
    c = make_watch_frame(variables, img_dir, "89%+ WPC 34.0C", "AP 192.168.49.1")
    d = ImageDraw.Draw(c)
    lx, ly, lw = iv("indent"), iv("row1_y"), iv("content_width")
    # Header
    d.text((lx + 4, ly + 14), "Storage: /cache (178 MB free)", fill=(0, 184, 212, 255), font=load_font(17, True), anchor="lm")
    d.line([(lx, ly + 30), (lx + lw, ly + 30)], fill=(0, 184, 212, 255), width=2)
    rows = [
        ("folder", "gw-recovery/", False),
        ("file", "magisk_init_boot_L705F.img", True),
        ("file", "stock_recovery_BZF4.img", False),
        ("file", "bakasu_boot_6.1.134.img", False),
    ]
    ry = ly + 34
    row_h = 54
    for kind, label, selected in rows:
        if selected:
            d.rounded_rectangle([lx, ry + 2, lx + lw - 26, ry + row_h - 2], radius=8, fill=(22, 50, 74, 255))
        ic = Image.open(img_dir / f"{kind}.png").convert("RGBA")
        c.alpha_composite(ic, (lx + 6, ry + (row_h - ic.height) // 2))
        d = ImageDraw.Draw(c)
        d.text((lx + 46, ry + row_h // 2), label, fill=(240, 246, 252, 255), font=load_font(16, selected), anchor="lm")
        d.line([(lx, ry + row_h), (lx + lw - 26, ry + row_h)], fill=(36, 52, 71, 255), width=2)
        ry += row_h
    # Wide grabbable fastscroll thumb
    d.rectangle([lx + lw - 16, ly + 36, lx + lw - 14, ly + 250], fill=(36, 52, 71, 255))
    d.rounded_rectangle([lx + lw - 20, ly + 72, lx + lw - 2, ly + 116], radius=6, fill=(0, 184, 212, 255))
    apply_circular_watch_mask(c).save(out_dir / "06_twrp_list_install.png")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-previews", default=str(REPO_ROOT / "docs" / "twrp" / "previews"))
    ap.add_argument("--copy-to", default="")
    ap.add_argument("--watch-xml", default="/tmp/twrp_upstream/gui/theme/common/watch.xml")
    args = ap.parse_args()

    ui_xml = THEME_DIR / "ui.xml"
    splash_xml = THEME_DIR / "splash.xml"
    check_soong_parser_compat(ui_xml, splash_xml)
    ui_root, variables, resources = parse_ui_vars(ui_xml)
    ET.parse(splash_xml)

    with tempfile.TemporaryDirectory(prefix="twrp_assets_") as td:
        img_dir = Path(td)
        generate_assets.generate_all(img_dir)
        watch_xml = Path(args.watch_xml) if args.watch_xml else None
        check_resources_and_watch_parity(ui_root, resources, variables, img_dir, watch_xml)
        geo = audit_geometry(variables, img_dir)
        out_dir = Path(args.out_previews)
        render_previews(variables, img_dir, out_dir)
        if args.copy_to:
            dst = Path(args.copy_to)
            dst.mkdir(parents=True, exist_ok=True)
            for p in sorted(out_dir.glob("*.png")):
                shutil.copy2(p, dst / p.name)
    print("PASS: watch_round480 theme audit & 6 previews rendered!")
    print("Max corner radius per page (must be <= 236.0 px on R=240 dial):", geo)


if __name__ == "__main__":
    main()
