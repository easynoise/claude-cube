"""Bilder fuer das README: bildet die Anzeige des Wuerfels pixelgenau nach.

Die Szene folgt drawScene()/drawCat() aus src/main.cpp (inkl. 8-Bit-Farbreduktion des Sprites),
der Text nutzt dieselben Plex-Mono-Glyphen wie tools/make_vlw.py. Aendert sich die Szene in
main.cpp, muss sie hier nachgezogen werden.

Benoetigt: pip install freetype-py pillow
Aufruf:    python render_preview.py <ordner mit IBMPlexMono-*.ttf> <ausgabeordner>
Erzeugt:   cube-cat.gif (Katzenauftritt), cube-overview.png, cube-details.png, cube-codex.png
"""
import os
import sys

from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from make_vlw import load_glyphs  # noqa: E402

W = H = 240
SCALE = 2
FRAME_MS = 140

C_BG, C_FRAME, C_YELLOW, C_CYAN, C_PINK = 0x0841, 0x4810, 0xFEA0, 0x5EFF, 0xFB39
C_WHITE, C_GREY, C_ORANGE, C_RED, C_GREEN, C_MUTED = 0xFFFF, 0xAD55, 0xFC60, 0xF8A3, 0x5F2D, 0x4208
BLACK = 0x0000


# ---------- Farben wie TFT_eSPI ----------
def to332(c):
    return ((c & 0xE000) >> 8) | ((c & 0x0700) >> 6) | ((c & 0x0018) >> 3)


def from332(c8):
    blue = (0, 11, 21, 31)
    c = ((c8 & 0x1C) << 6) | ((c8 & 0xC0) << 5) | ((c8 & 0xE0) << 8)
    return c | ((c8 & 0x1C) << 3) | blue[c8 & 3]


def rgb(c):
    r = (c >> 8) & 0xF8
    g = (c >> 3) & 0xFC
    b = (c << 3) & 0xF8
    return (r | r >> 5, g | g >> 6, b | b >> 5)


def blend(a, fg, bg):
    fr, fgc, fb = rgb(fg)
    br, bgc, bb = rgb(bg)
    mix = lambda f, b: (f * a + b * (255 - a)) // 255
    r, g, b = mix(fr, br), mix(fgc, bgc), mix(fb, bb)
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


class Surface:
    """Bildschirm mit 565-Farben."""

    def __init__(self, w, h, fill=C_BG):
        self.w, self.h = w, h
        self.p = [[fill] * w for _ in range(h)]

    def fill_rect(self, x, y, w, h, c):
        for yy in range(max(0, y), min(self.h, y + h)):
            row = self.p[yy]
            for xx in range(max(0, x), min(self.w, x + w)):
                row[xx] = c

    def pixel(self, x, y, c):
        if 0 <= x < self.w and 0 <= y < self.h:
            self.p[y][x] = c


class Font:
    def __init__(self, ttf, size):
        glyphs, ascent, descent = load_glyphs(ttf, size)
        self.g = {cp: (h, w, adv, dy, dx, bmp) for cp, h, w, adv, dy, dx, bmp in glyphs}
        self.max_asc, self.max_desc = ascent, descent
        for cp, (h, w, adv, dy, dx, _) in self.g.items():
            self.max_asc = max(self.max_asc, dy)
            self.max_desc = max(self.max_desc, h - dy)
        self.y_adv = self.max_asc + self.max_desc
        self.space = self.width("0")  # wie useFont() in main.cpp

    def width(self, s):
        w = 0
        for i, ch in enumerate(s):
            if ch == " ":
                w += self.space
                continue
            h, gw, adv, dy, dx, _ = self.g[ord(ch)]
            if w == 0 and dx < 0:
                w -= dx
            w += adv if i < len(s) - 1 else dx + gw
        return w

    def draw(self, surf, s, x, y, datum, fg, bg):
        w = self.width(s)
        if datum in ("MR", "TR"):
            x -= w
        elif datum == "TC":
            x -= w // 2
        if datum in ("ML", "MR"):
            y -= self.y_adv // 2
        cx = x
        for ch in s:
            if ch == " ":
                cx += self.space
                continue
            h, gw, adv, dy, dx, bmp = self.g[ord(ch)]
            top = y + self.max_asc - dy
            for r in range(h):
                for c in range(gw):
                    a = bmp[r * gw + c]
                    if a:
                        surf.pixel(cx + dx + c, top + r, fg if a == 255 else blend(a, fg, bg))
            cx += adv
        return w


# ---------- Szene (Nachbau von drawScene / drawCat) ----------
P = 3
BAYER = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))
CAT_FUR, CAT_STRIPE, CAT_LIGHT, CAT_EYE = 0xEC66, 0xAAC3, 0xFEF6, 0x2104
CAT_START, CAT_SPOT, CAT_PET_MS = -12, 35, 10000


class Scene:
    def __init__(self):
        self.buf = [[0] * W for _ in range(102)]  # 8-Bit-Sprite (332)
        self.cat_state, self.cat_x, self.cat_lie_since = "OFF", 0, 0
        self.type_tick = 0

    def rect(self, x, y, w, h, c):
        c8 = to332(c)
        for yy in range(max(0, y), min(102, y + h)):
            for xx in range(max(0, x), min(W, x + w)):
                self.buf[yy][xx] = c8

    def px(self, x, y, w, h, c):
        self.rect(x * P, y * P, w * P, h * P, c)

    def start_cat(self):
        if self.cat_state == "OFF":
            self.cat_state, self.cat_x = "IN", CAT_START

    def update_cat(self, now):
        if self.cat_state == "IN":
            self.cat_x += 1
            if self.cat_x >= CAT_SPOT:
                self.cat_state, self.cat_lie_since = "LIE", now
        elif self.cat_state == "LIE":
            if now - self.cat_lie_since >= CAT_PET_MS:
                self.cat_state = "OUT"
        elif self.cat_state == "OUT":
            self.cat_x -= 1
            if self.cat_x <= CAT_START:
                self.cat_state = "OFF"

    def wall(self):
        self.rect(0, 0, W, 24 * P, BLACK)
        for lx, ly, lr, col in ((123, 45, 46, 0x2109), (160, 51, 36, 0x4920)):
            r2 = lr * lr
            for y in range(max(0, ly - lr), min(24 * P, ly + lr)):
                for x in range(max(0, lx - lr), min(W, lx + lr)):
                    d2 = (x - lx) ** 2 + (y - ly) ** 2
                    if d2 < r2 and 16 - d2 * 16 // r2 > BAYER[y & 3][x & 3]:
                        self.rect(x, y, 1, 1, col)

    def cat(self, frame):
        if self.cat_state == "OFF":
            return
        right = self.cat_state != "OUT"

        def c(dx, y, w, h, col):
            x = self.cat_x + dx if right else self.cat_x + 11 - dx - w
            self.px(x, y, w, h, col)

        if self.cat_state == "LIE":
            swish = (frame // 3) % 2
            c(1, 23, 2, 1, CAT_FUR)
            c(0, 22 if swish else 23, 1, 1, CAT_STRIPE)
            c(3, 20, 6, 1, CAT_FUR)
            c(2, 21, 8, 3, CAT_FUR)
            c(4, 20, 1, 1, CAT_STRIPE)
            c(6, 20, 1, 1, CAT_STRIPE)
            c(5, 22, 1, 1, CAT_STRIPE)
            c(8, 19, 3, 3, CAT_FUR)
            c(8, 18, 1, 1, CAT_FUR)
            c(10, 18, 1, 1, CAT_FUR)
            c(9, 20, 1, 1, CAT_STRIPE)
            c(10, 21, 1, 1, CAT_LIGHT)
            c(9, 23, 2, 1, CAT_LIGHT)
            t = frame % 16
            if t < 8:
                hx, hy = self.cat_x + 12, 17 - t // 2
                self.px(hx, hy, 1, 1, C_PINK)
                self.px(hx + 2, hy, 1, 1, C_PINK)
                self.px(hx, hy + 1, 3, 1, C_PINK)
                self.px(hx + 1, hy + 2, 1, 1, C_PINK)
        else:
            step = frame % 2
            c(1, 18, 1, 2, CAT_FUR)
            c(0 if step else 2, 17, 1, 1, CAT_STRIPE)
            c(2, 20, 7, 2, CAT_FUR)
            c(3, 21, 5, 1, CAT_LIGHT)
            c(4, 20, 1, 1, CAT_STRIPE)
            c(6, 20, 1, 1, CAT_STRIPE)
            c(8, 19, 3, 2, CAT_FUR)
            c(8, 18, 1, 1, CAT_FUR)
            c(10, 18, 1, 1, CAT_FUR)
            c(9, 19, 1, 1, CAT_EYE)
            c(10, 20, 1, 1, CAT_LIGHT)
            if step:
                c(3, 22, 1, 2, CAT_FUR)
                c(7, 22, 1, 2, CAT_FUR)
            else:
                c(4, 22, 1, 2, CAT_FUR)
                c(6, 22, 1, 2, CAT_FUR)

    def draw(self, frame):
        px = self.px
        self.wall()
        WIN_FRAME, SHELF = 0x2109, 0x2120
        px(56, 2, 18, 13, WIN_FRAME)
        px(57, 3, 16, 11, 0x0866)
        px(64, 3, 1, 11, WIN_FRAME)
        px(57, 8, 16, 1, WIN_FRAME)
        px(69, 4, 2, 2, 0xFF9A)
        stars = ((59, 4), (62, 6), (58, 11), (67, 10), (71, 12), (61, 12), (66, 5))
        for i, (sx, sy) in enumerate(stars):
            if ((frame // 4) + i * 3) % 7 != 0:
                px(sx, sy, 1, 1, 0xCE7F)
        px(2, 3, 13, 20, SHELF)
        px(3, 4, 11, 18, BLACK)
        book_col = (0x4000, 0x0008, 0x4240, 0x0240, 0x4008, 0x0128)
        for s in range(3):
            base = 9 + s * 6
            px(3, base, 11, 1, SHELF)
            for b in range(9):
                hgt = 3 + ((b * 7 + s * 3) % 3)
                if (b + s) % 5 == 4:
                    continue
                px(4 + b, base - hgt, 1, hgt, book_col[(b + s * 2) % 6])
        px(51, 12, 5, 2, C_YELLOW)
        px(53, 14, 1, 9, 0x7BCF)
        px(52, 23, 3, 1, 0x7BCF)
        px(0, 24, 80, 2, 0x6A24)
        px(0, 26, 80, 8, 0x1882)
        px(3, 26, 2, 8, 0x40E3)
        px(75, 26, 2, 8, 0x40E3)
        px(17, 13, 3, 13, 0x3150)
        px(17, 26, 13, 2, 0x3150)
        px(22, 28, 2, 6, 0x2108)
        px(32, 8, 18, 14, 0x18E5)
        px(33, 9, 16, 12, 0x0A0C)
        px(40, 22, 2, 1, 0x4A69)
        px(37, 23, 8, 1, 0x4A69)
        px(34, 23, 12, 1, 0x8C71)
        line_len, indent = (10, 7, 12, 5, 9), (0, 2, 2, 4, 0)
        line_col = (0x7EBF, 0xFE8C, 0x9F53, 0xFC76, 0x7EBF)
        if self.cat_state != "LIE":
            self.type_tick += 1
        typed = self.type_tick % (sum(line_len) + 20)
        for i in range(5):
            if typed <= 0:
                break
            n = min(line_len[i], typed)
            px(34 + indent[i], 10 + i * 2, n, 1, line_col[i])
            if n < line_len[i] and (frame % 4) < 2:
                px(34 + indent[i] + n, 10 + i * 2, 1, 1, C_WHITE)
            typed -= line_len[i]
        self.cat(frame)
        px(22, 7, 6, 3, 0x39C2)
        px(21, 9, 4, 5, 0x39C2)
        px(25, 10, 3, 3, 0xF60F)
        px(27, 11, 1, 1, 0x2104)
        px(21, 14, 8, 9, 0x6A59)
        px(21, 23, 11, 3, 0x2B4D)
        if self.cat_state == "LIE":
            ph = frame % 10
            hx = self.cat_x + 2 + (ph if ph < 5 else 9 - ph)
            px(28, 18, 4, 2, 0x5A38)
            px(32, 19, hx - 32, 1, 0x5A38)
            px(hx, 19, 2, 1, 0xF60F)
        else:
            typing = (frame // 2) % 2
            px(28, 18, 5, 2, 0x5A38)
            px(33, 21 if typing else 22, 2, 1, 0xF60F)
        px(57, 21, 3, 3, 0xE73C)
        px(60, 22, 1, 1, 0xE73C)
        for i in range(4):
            off = ((frame // 3 + i) % 3) - 1
            px(58 + off, 20 - i - 1, 1, 1, 0x8C92)

    def blit(self, screen):
        for y in range(102):
            for x in range(W):
                screen.p[28 + y][x] = from332(self.buf[y][x])


# ---------- Text-Bereiche (Nachbau von drawHeader / drawUsageRow / drawResetRow / drawDetails) ----------
SESSION, WEEKLY, RESET_IN = 42, 78, "2h 14m"
CODEX_SESSION, CODEX_WEEKLY, CODEX_RESET_IN = 67, 27, "1h 22m"


def bar_color(v, base):
    return C_RED if v >= 90 else C_ORANGE if v >= 75 else base


def draw_static(screen, F, page):
    screen.fill_rect(0, 0, W, H, C_BG)
    f14, f12, b16, b20 = F
    cw = f14.width("0")
    f14.draw(screen, ">", 6, 13, "ML", C_GREEN, C_BG)
    codex = page == "codex"
    f14.draw(screen, "codex --usage" if codex else "claude --usage", 6 + 2 * cw, 13, "ML", C_YELLOW, C_BG)
    f12.draw(screen, "[ok]", 234, 13, "MR", C_GREEN, C_BG)
    screen.fill_rect(0, 27, W, 1, C_FRAME)
    screen.fill_rect(0, 130, W, 1, C_FRAME)
    if page in ("overview", "codex"):
        rows = ((132, "session", C_CYAN, SESSION), (168, "weekly", C_PINK, WEEKLY))
        if codex:
            rows = ((132, "session", C_GREEN, CODEX_SESSION), (168, "weekly", C_CYAN, CODEX_WEEKLY))
        for top, label, col, v in rows:
            row = Surface(W, 36)
            f14.draw(row, label, 6, 8, "ML", col, C_BG)
            bw = b16.width("0")
            filled = int(v / 100 * 14 + 0.5)
            x = 6
            b16.draw(row, "[", x, 25, "ML", C_GREY, C_BG)
            x += bw
            if filled:
                b16.draw(row, "#" * filled, x, 25, "ML", bar_color(v, col), C_BG)
                x += bw * filled
            if filled < 14:
                b16.draw(row, "-" * (14 - filled), x, 25, "ML", C_MUTED, C_BG)
                x += bw * (14 - filled)
            b16.draw(row, "]", x, 25, "ML", C_GREY, C_BG)
            b16.draw(row, f"{v}%", 234, 25, "MR", C_WHITE, C_BG)
            paste(screen, row, top)
        row = Surface(W, 36)
        f14.draw(row, "reset_in", 6, 18, "ML", C_GREY, C_BG)
        b20.draw(row, CODEX_RESET_IN if codex else RESET_IN, 234, 18, "MR", C_YELLOW, C_BG)
        paste(screen, row, 203)
    else:
        lines = [("session_reset", "16:00", C_CYAN), ("weekly_reset", "Mi 23.12. 09:00", C_PINK),
                 ("status", "aktuell (vor 12 s)", C_WHITE), ("source", "ratelimit-header", C_GREY),
                 ("ip", "192.168.1.42", C_GREY), ("web_pin", "12345678", C_GREY)]
        for chunk in range(3):
            row = Surface(W, 36)
            for j in range(2):
                i = chunk * 2 + j
                if i < len(lines):
                    k, v, c = lines[i]
                    f12.draw(row, k, 6, 8 + j * 17, "ML", C_GREY, C_BG)
                    f12.draw(row, v, 234, 8 + j * 17, "MR", c, C_BG)
            paste(screen, row, 135 + chunk * 34)


def paste(screen, row, top):
    for y in range(row.h):
        if top + y < H:
            screen.p[top + y] = list(row.p[y])


def to_image(screen):
    img = Image.new("RGB", (W, H))
    img.putdata([rgb(c) for row in screen.p for c in row])
    return img.resize((W * SCALE, H * SCALE), Image.NEAREST)


def main():
    font_dir, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    F = (Font(f"{font_dir}/IBMPlexMono-Regular.ttf", 14), Font(f"{font_dir}/IBMPlexMono-Regular.ttf", 12),
         Font(f"{font_dir}/IBMPlexMono-Bold.ttf", 16), Font(f"{font_dir}/IBMPlexMono-Bold.ttf", 20))
    base = {p: Surface(W, H) for p in ("overview", "details", "codex")}
    for p, s in base.items():
        draw_static(s, F, p)

    scene = Scene()
    frames, frame, now = [], 100, 0
    lead_in, after, cat_started, after_left = 14, 14, False, None
    cursor_x = 6 + 17 * F[0].width("0")
    while True:
        if not cat_started and len(frames) == lead_in:
            scene.start_cat()
            cat_started = True
        scene.update_cat(now)
        frame += 1
        scene.draw(frame)
        screen = Surface(W, H)
        screen.p = [list(r) for r in base["overview"].p]
        scene.blit(screen)
        screen.fill_rect(cursor_x, 6, 7, 14, C_YELLOW if (now // 500) % 2 else C_BG)
        frames.append(to_image(screen))
        now += FRAME_MS
        if cat_started and scene.cat_state == "OFF":
            after_left = after if after_left is None else after_left - 1
            if after_left <= 0:
                break

    # Standbilder: Katze liegt und wird gestreichelt
    lie_index = next(i for i in range(len(frames)) if i > lead_in + 50)
    frames[lie_index].save(f"{out}/cube-overview.png")
    for page in ("details", "codex"):
        still = Surface(W, H)
        still.p = [list(r) for r in base[page].p]
        scene.blit(still)  # Szene des letzten Frames (ohne Katze)
        to_image(still).save(f"{out}/cube-{page}.png")

    pal_src = Image.new("RGB", (W * SCALE, H * SCALE * 3))
    for i, f in enumerate((frames[0], frames[lie_index], frames[len(frames) // 3])):
        pal_src.paste(f, (0, i * H * SCALE))
    pal = pal_src.quantize(colors=255, method=Image.Quantize.MEDIANCUT)
    gif = [f.quantize(palette=pal, dither=Image.Dither.NONE) for f in frames]
    gif[0].save(f"{out}/cube-cat.gif", save_all=True, append_images=gif[1:], duration=FRAME_MS,
                loop=0, optimize=True, disposal=1)
    print(f"{len(frames)} Frames, {len(frames) * FRAME_MS / 1000:.1f} s")


if __name__ == "__main__":
    main()
