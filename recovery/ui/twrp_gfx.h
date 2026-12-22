/*
 * TWRP-Watch Circular UI Graphics Primitives & Crisp Vector Icons (480x480 AMOLED)
 * Inspired by TWRP Watch / TicWatch circular round theme.
 *
 * Expects caller to provide:
 *   static inline void px(int x, int y, uint32_t rgb);
 *   static void text_at(int x, int y, const char *s, uint32_t rgb);
 */
#ifndef GW_TWRP_GFX_H
#define GW_TWRP_GFX_H

#include <stdint.h>

typedef enum {
    ICON_FLASH = 0,
    ICON_WIFI,
    ICON_ADB_KEY,
    ICON_MORE,
    ICON_BATTERY,
    ICON_PARTITIONS,
    ICON_CONSOLE,
    ICON_REBOOT,
    ICON_WARN,
    ICON_CHECK,
    ICON_NAV_BACK,
    ICON_NAV_HOME,
    ICON_NAV_LOG
} twrp_icon_t;

static void circle_fill(int cx, int cy, int r, uint32_t rgb)
{
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2)
                px(cx + dx, cy + dy, rgb);
        }
    }
}

static void circle_ring(int cx, int cy, int r_out, int r_in, uint32_t rgb)
{
    int ro2 = r_out * r_out;
    int ri2 = r_in * r_in;
    for (int dy = -r_out; dy <= r_out; dy++) {
        for (int dx = -r_out; dx <= r_out; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 <= ro2 && d2 >= ri2)
                px(cx + dx, cy + dy, rgb);
        }
    }
}

static void rrect_fill(int x, int y, int w, int h, int r, uint32_t rgb)
{
    if (w <= 0 || h <= 0) return;
    if (r < 0) r = 0;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    int r2 = r * r;

    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int inside = 1;
            int dx = 0, dy = 0;
            if (i < r && j < r) {
                dx = r - i - 1; dy = r - j - 1;
                if (dx * dx + dy * dy > r2) inside = 0;
            } else if (i >= w - r && j < r) {
                dx = i - (w - r); dy = r - j - 1;
                if (dx * dx + dy * dy > r2) inside = 0;
            } else if (i < r && j >= h - r) {
                dx = r - i - 1; dy = j - (h - r);
                if (dx * dx + dy * dy > r2) inside = 0;
            } else if (i >= w - r && j >= h - r) {
                dx = i - (w - r); dy = j - (h - r);
                if (dx * dx + dy * dy > r2) inside = 0;
            }
            if (inside)
                px(x + i, y + j, rgb);
        }
    }
}

static void rrect_outline(int x, int y, int w, int h, int r, int thick, uint32_t rgb)
{
    if (w <= 0 || h <= 0 || thick <= 0) return;
    if (r < 0) r = 0;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    int r2_out = r * r;
    int r_in = r > thick ? r - thick : 0;
    int r2_in = r_in * r_in;

    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int in_out = 1, in_in = 1;
            /* Outer rounded rect check */
            if (i < r && j < r) {
                int dx = r - i - 1, dy = r - j - 1;
                if (dx * dx + dy * dy > r2_out) in_out = 0;
            } else if (i >= w - r && j < r) {
                int dx = i - (w - r), dy = r - j - 1;
                if (dx * dx + dy * dy > r2_out) in_out = 0;
            } else if (i < r && j >= h - r) {
                int dx = r - i - 1, dy = j - (h - r);
                if (dx * dx + dy * dy > r2_out) in_out = 0;
            } else if (i >= w - r && j >= h - r) {
                int dx = i - (w - r), dy = j - (h - r);
                if (dx * dx + dy * dy > r2_out) in_out = 0;
            }
            if (!in_out) continue;

            /* Inner cutout check */
            if (i < thick || i >= w - thick || j < thick || j >= h - thick) {
                in_in = 0;
            } else if (r_in > 0) {
                int ii = i - thick, jj = j - thick;
                int iw = w - 2 * thick, ih = h - 2 * thick;
                if (ii < r_in && jj < r_in) {
                    int dx = r_in - ii - 1, dy = r_in - jj - 1;
                    if (dx * dx + dy * dy > r2_in) in_in = 0;
                } else if (ii >= iw - r_in && jj < r_in) {
                    int dx = ii - (iw - r_in), dy = r_in - jj - 1;
                    if (dx * dx + dy * dy > r2_in) in_in = 0;
                } else if (ii < r_in && jj >= ih - r_in) {
                    int dx = r_in - ii - 1, dy = jj - (ih - r_in);
                    if (dx * dx + dy * dy > r2_in) in_in = 0;
                } else if (ii >= iw - r_in && jj >= ih - r_in) {
                    int dx = ii - (iw - r_in), dy = jj - (ih - r_in);
                    if (dx * dx + dy * dy > r2_in) in_in = 0;
                }
            }
            if (!in_in)
                px(x + i, y + j, rgb);
        }
    }
}

static void hline_thick(int x, int y, int w, int thick, uint32_t rgb)
{
    for (int j = 0; j < thick; j++)
        for (int i = 0; i < w; i++)
            px(x + i, y + j, rgb);
}

/* 2x scaled crisp text (20x36 per character) for big 6-digit PIN display */
static void text_at_2x(int x, int y, const char *s, uint32_t rgb)
{
    for (; *s; s++, x += FONT_W * 2) {
        unsigned char c = (unsigned char)*s;
        if (c < 32 || c > 126) c = '?';
        const unsigned char *g = font_glyphs[c - 32];
        for (int r = 0; r < FONT_H; r++) {
            for (int col = 0; col < FONT_W; col++) {
                if (g[r * FONT_ROW + col / 8] & (0x80 >> (col % 8))) {
                    int px0 = x + col * 2;
                    int py0 = y + r * 2;
                    px(px0,     py0,     rgb);
                    px(px0 + 1, py0,     rgb);
                    px(px0,     py0 + 1, rgb);
                    px(px0 + 1, py0 + 1, rgb);
                }
            }
        }
    }
}

static void text_center_2x(int y, int screen_w, const char *s, uint32_t rgb)
{
    int len = (int)strlen(s);
    int x = (screen_w - len * FONT_W * 2) / 2;
    text_at_2x(x, y, s, rgb);
}

/* Draw crisp TWRP-style geometric icon centered around (cx, cy), ~30x30 px */
static void draw_twrp_icon(int cx, int cy, twrp_icon_t icon, uint32_t col, uint32_t bg_cut)
{
    switch (icon) {
    case ICON_FLASH: {
        /* Crisp classic lightning bolt silhouette */
        for (int row = -12; row <= 12; row++) {
            int x0, x1;
            if (row < 0) {
                /* Upper blade: top-right tip widening down-left */
                int t = row + 12; /* 0..11 */
                x0 = cx + 2 - (t * 10 / 11);
                x1 = cx + 5 - (t * 4 / 11);
            } else if (row <= 2) {
                /* Center crossbar */
                x0 = cx - 8;
                x1 = cx + 8;
            } else {
                /* Lower blade: tapering down-left to sharp tip */
                int t = row - 2; /* 1..10 */
                x0 = cx - 1 - (t * 4 / 10);
                x1 = cx + 8 - (t * 11 / 10);
            }
            for (int x = x0; x <= x1; x++)
                px(x, cy + row, col);
        }
        break;
    }
    case ICON_WIFI: {
        /* 3 upward concentric Wi-Fi arcs + center dot */
        int oy = cy + 10;
        circle_fill(cx, oy, 3, col);
        const int radii[3][2] = {{7, 10}, {13, 16}, {19, 22}};
        for (int a = 0; a < 3; a++) {
            int ri2 = radii[a][0] * radii[a][0];
            int ro2 = radii[a][1] * radii[a][1];
            for (int dy = -radii[a][1]; dy <= 0; dy++) {
                for (int dx = -radii[a][1]; dx <= radii[a][1]; dx++) {
                    int d2 = dx * dx + dy * dy;
                    /* Restrict to ~90-degree upper cone: |dx| <= -dy */
                    if (d2 >= ri2 && d2 <= ro2 && (dx >= 0 ? dx : -dx) <= -dy)
                        px(cx + dx, oy + dy, col);
                }
            }
        }
        break;
    }
    case ICON_ADB_KEY: {
        /* Classic key icon (circular head + shaft + 2 teeth) */
        circle_ring(cx - 7, cy, 8, 4, col);
        rrect_fill(cx, cy - 2, 15, 4, 1, col);
        rrect_fill(cx + 6, cy + 2, 3, 6, 1, col);
        rrect_fill(cx + 11, cy + 2, 3, 4, 1, col);
        break;
    }
    case ICON_MORE: {
        /* 2x2 rounded micro-squares (Tools / More) */
        rrect_fill(cx - 12, cy - 12, 10, 10, 3, col);
        rrect_fill(cx + 2,  cy - 12, 10, 10, 3, col);
        rrect_fill(cx - 12, cy + 2,  10, 10, 3, col);
        rrect_fill(cx + 2,  cy + 2,  10, 10, 3, col);
        break;
    }
    case ICON_BATTERY: {
        /* Vertical battery gauge */
        rrect_fill(cx - 4, cy - 14, 8, 3, 1, col);
        rrect_outline(cx - 9, cy - 11, 18, 25, 3, 2, col);
        rrect_fill(cx - 5, cy - 4, 10, 14, 1, col);
        break;
    }
    case ICON_PARTITIONS: {
        /* 3 stacked storage cylinders/bars */
        rrect_fill(cx - 13, cy - 12, 26, 6, 2, col);
        rrect_fill(cx - 13, cy - 3,  26, 6, 2, col);
        rrect_fill(cx - 13, cy + 6,  26, 6, 2, col);
        circle_fill(cx + 8, cy - 9, 1, bg_cut);
        circle_fill(cx + 8, cy,     1, bg_cut);
        circle_fill(cx + 8, cy + 9, 1, bg_cut);
        break;
    }
    case ICON_CONSOLE: {
        /* Terminal window with >_ prompt */
        rrect_outline(cx - 14, cy - 11, 28, 22, 4, 2, col);
        for (int i = 0; i < 6; i++) {
            px(cx - 9 + i, cy - 5 + i, col);
            px(cx - 8 + i, cy - 5 + i, col);
            px(cx - 9 + i, cy + 5 - i, col);
            px(cx - 8 + i, cy + 5 - i, col);
        }
        rrect_fill(cx, cy + 3, 9, 2, 0, col);
        break;
    }
    case ICON_REBOOT: {
        /* Power / Reboot symbol (open top ring + vertical bar) */
        for (int dy = -12; dy <= 12; dy++) {
            for (int dx = -12; dx <= 12; dx++) {
                int d2 = dx * dx + dy * dy;
                if (d2 >= 81 && d2 <= 144) {
                    if (dy < -4 && dx > -5 && dx < 5) continue; /* top gap */
                    px(cx + dx, cy + dy + 1, col);
                }
            }
        }
        rrect_fill(cx - 2, cy - 14, 4, 12, 1, col);
        break;
    }
    case ICON_WARN: {
        /* Bold warning triangle with exclamation mark */
        for (int r = -12; r <= 12; r++) {
            int half = (r + 13) * 14 / 25;
            for (int dx = -half; dx <= half; dx++)
                px(cx + dx, cy + r, col);
        }
        rrect_fill(cx - 2, cy - 5, 4, 9, 1, bg_cut);
        rrect_fill(cx - 2, cy + 6, 4, 4, 1, bg_cut);
        break;
    }
    case ICON_CHECK: {
        /* Green success circle with bold checkmark */
        circle_fill(cx, cy, 14, col);
        for (int i = 0; i < 6; i++) {
            rrect_fill(cx - 7 + i, cy + i - 1, 3, 3, 1, bg_cut);
        }
        for (int i = 0; i < 11; i++) {
            rrect_fill(cx - 2 + i, cy + 4 - i, 3, 3, 1, bg_cut);
        }
        break;
    }
    case ICON_NAV_BACK: {
        /* Left pointing chevron/triangle */
        for (int dx = -7; dx <= 6; dx++) {
            int half = (dx + 8) * 8 / 14;
            for (int dy = -half; dy <= half; dy++)
                px(cx + dx, cy + dy, col);
        }
        break;
    }
    case ICON_NAV_HOME: {
        /* Signature TWRP circular Home button */
        circle_ring(cx, cy, 10, 7, col);
        circle_fill(cx, cy, 3, col);
        break;
    }
    case ICON_NAV_LOG: {
        /* Signature TWRP 3-line console drawer icon */
        rrect_fill(cx - 10, cy - 7, 20, 3, 1, col);
        rrect_fill(cx - 10, cy - 1, 20, 3, 1, col);
        rrect_fill(cx - 10, cy + 5, 14, 3, 1, col);
        break;
    }
    }
}

#endif /* GW_TWRP_GFX_H */
