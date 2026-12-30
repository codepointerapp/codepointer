// A headless end-to-end judge of the Linux host (pkg/ui/linux/smoke_linux.c), linked against
// shell_linux.c, wgpu_linux.c and text_linux.c and run by pkg/ui/linux_shell_tests.blood:
//   smoke_linux --headless-render out.png --frames 180
// The port of mac/smoke_mac.m: it drives every blood_linux_* entry the way Window does (the
// generic input script through blood_linux_poll, a registered family and a font file, an uploaded,
// replaced and released RGBA image, a full-screen toggle, animated strokes, quads and text runs
// at 120 Hz through blood_linux_present, then blood_linux_close, which writes the PNG), reads the
// PNG back and exits 0 only when the image, the text and the strokes all landed in it, and a run
// shifted by a fraction of a pixel (TextRun.shift) landed that fraction from its rest.
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ui_linux.h"
#include "../ui_clips.h"
#if __has_include(<fontconfig/fontconfig.h>)
#include <fontconfig/fontconfig.h>
#define SMOKE_HAS_FONTCONFIG 1
#else
#define SMOKE_HAS_FONTCONFIG 0
#endif

#define W_PT 480u
#define H_PT 320u
#define PNG_MAX_DIM 16384u

// Requests bold DejaVu Sans Mono via Fontconfig and uses the readable matched font file (which may
// be a Fontconfig substitute, covering non-FHS layouts such as NixOS) before trying FHS paths.
static bool find_mono_font_file(char *out, size_t cap) {
    if (!out || cap == 0) return false;
#if SMOKE_HAS_FONTCONFIG
    if (FcInit()) {
        FcPattern *pat = FcPatternCreate();
        if (pat) {
            FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)"DejaVu Sans Mono");
            FcPatternAddInteger(pat, FC_WEIGHT, FC_WEIGHT_BOLD);
            FcConfigSubstitute(NULL, pat, FcMatchPattern);
            FcDefaultSubstitute(pat);
            FcResult res = FcResultNoMatch;
            FcPattern *m = FcFontMatch(NULL, pat, &res);
            bool found = false;
            if (m) {
                FcChar8 *path = NULL;
                if (FcPatternGetString(m, FC_FILE, 0, &path) == FcResultMatch && path) {
                    const char *s = (const char *)path;
                    size_t n = strlen(s);
                    if (n > 0 && n < cap && strchr(s, '/') != NULL && access(s, R_OK) == 0) {
                        memcpy(out, s, n + 1);
                        found = true;
                    }
                }
                FcPatternDestroy(m);
            }
            FcPatternDestroy(pat);
            if (found) return true;
        }
    }
#endif
    static const char *const fallbacks[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono-Bold.ttf",
    };
    for (size_t i = 0; i < sizeof(fallbacks) / sizeof(fallbacks[0]); i++) {
        size_t n = strlen(fallbacks[i]);
        if (n < cap && access(fallbacks[i], R_OK) == 0) {
            memcpy(out, fallbacks[i], n + 1);
            return true;
        }
    }
    out[0] = '\0';
    return false;
}

static QuadInst quad(float x, float y, float w, float h, float r, float g, float b) {
    QuadInst q;
    memset(&q, 0, sizeof(q));
    q.rect = (blood_f32x4){ x, y, w, h };
    q.radii = (blood_f16x4){ 8, 8, 8, 8 };
    q.fill = (blood_f16x4){ (_Float16)r, (_Float16)g, (_Float16)b, 1 };
    return q;
}

static TextRun run(float x, float y, float w, float h, uint32_t off, uint32_t len, uint16_t size_pt, uint8_t face) {
    TextRun t;
    memset(&t, 0, sizeof(t));
    t.rect = (blood_f32x4){ x, y, w, h };
    t.byte_off = off;
    t.byte_len = len;
    t.size_milli = (uint16_t)(size_pt * 64u);
    t.face = face;
    t.rgba[0] = 255; t.rgba[1] = 255; t.rgba[2] = 255; t.rgba[3] = 255;
    return t;
}

// A pulse window [s0, s1] sliding along a Bezier wire, and an arc turned by angle.
static StrokeInst wire(float s0, float s1) {
    StrokeInst s;
    memset(&s, 0, sizeof(s));
    s.ctrl = (blood_f32x4){ 24, 300, 200, 230 };
    s.end_w = (blood_f32x4){ 456, 300, 3, 450 };
    s.arc = (blood_f16x4){ (_Float16)s0, (_Float16)s1, 16, 0 };
    s.ink = (blood_f16x4){ 0.8f, 0.5f, 0.05f, 1 };
    s.meta = (blood_u32x4){ 0xFFFFFFFFu, 255, 1, 1 };
    return s;
}

static StrokeInst arc(float a0) {
    StrokeInst s;
    memset(&s, 0, sizeof(s));
    s.ctrl = (blood_f32x4){ 400, 180, a0, a0 + 2.0f };
    s.end_w = (blood_f32x4){ 30, 0, 3, 60 };
    s.arc = (blood_f16x4){ 0, 1, 0, 0 };
    s.ink = (blood_f16x4){ 0.8f, 0.5f, 0.05f, 1 };
    s.meta = (blood_u32x4){ 0xFFFFFFFFu, 255, 1, 2 };
    return s;
}

// The PNG the host writes, read back: 8-bit RGBA rows filtered None (0) or Sub (1) in stored or
// fixed-Huffman deflate blocks.
typedef struct { uint8_t *px; size_t w, h; } Png;

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

typedef struct {
    const uint8_t *src;
    size_t         len;
    size_t         pos;
    uint8_t        bits;
    uint8_t        nbits;
} PngBitR;

static bool png_br_bits(PngBitR *br, uint32_t n, uint32_t *out) {
    uint32_t v = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        if (br->nbits == 0u) {
            if (br->pos >= br->len) return false;
            br->bits = br->src[br->pos++];
            br->nbits = 8u;
        }
        v |= (uint32_t)(br->bits & 1u) << i;
        br->bits >>= 1u;
        br->nbits--;
    }
    *out = v;
    return true;
}

static bool png_br_huff(PngBitR *br, uint32_t n, uint32_t *out) {
    uint32_t v = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t bit = 0u;
        if (!png_br_bits(br, 1u, &bit)) return false;
        v = (v << 1u) | bit;
    }
    *out = v;
    return true;
}

static bool load_png(const char *path, Png *out) {
    if (!path || !out) return false;
    out->px = NULL;
    out->w = 0;
    out->h = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long n = ftell(f);
    if (n < 8 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return false; }
    size_t fsize = (size_t)n;
    uint8_t *file = malloc(fsize);
    bool read_ok = file && fread(file, 1, fsize, f) == fsize;
    fclose(f);
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    if (!read_ok || memcmp(file, sig, 8) != 0) { free(file); return false; }
    uint8_t *z = malloc(fsize);
    if (!z) { free(file); return false; }
    bool ihdr_ok = false;
    bool iend = false;
    size_t zn = 0, at = 8;
    while (at <= fsize && fsize - at >= 12u) {
        uint32_t len = be32(file + at);
        if ((size_t)len > fsize - at - 12u) { ihdr_ok = false; break; }
        const uint8_t *tag = file + at + 4;
        const uint8_t *body = file + at + 8;
        if (memcmp(tag, "IHDR", 4) == 0) {
            if (ihdr_ok || len != 13u) { ihdr_ok = false; break; }
            uint32_t w = be32(body);
            uint32_t h = be32(body + 4);
            if (w == 0u || h == 0u || w > PNG_MAX_DIM || h > PNG_MAX_DIM
                || body[8] != 8u || body[9] != 6u || body[10] != 0u || body[11] != 0u || body[12] != 0u) {
                ihdr_ok = false;
                break;
            }
            out->w = (size_t)w;
            out->h = (size_t)h;
            ihdr_ok = true;
        } else if (memcmp(tag, "IDAT", 4) == 0) {
            if (!ihdr_ok || (size_t)len > fsize - zn) { ihdr_ok = false; break; }
            if (len > 0u) {
                memcpy(z + zn, body, (size_t)len);
                zn += (size_t)len;
            }
        } else if (memcmp(tag, "IEND", 4) == 0) {
            if (len != 0u) { ihdr_ok = false; break; }
            iend = true;
            break;
        }
        at += 12u + (size_t)len;
    }
    free(file);
    if (!ihdr_ok || !iend || zn < 6u) {
        free(z);
        out->w = 0;
        out->h = 0;
        return false;
    }
    // Validate zlib header: deflate method (8), no preset dictionary, FCHECK mod 31 == 0.
    uint16_t zhdr = (uint16_t)(((uint16_t)z[0] << 8) | (uint16_t)z[1]);
    if ((z[0] & 0x0Fu) != 8u || (z[1] & 0x20u) != 0u || (zhdr % 31u) != 0u) {
        free(z);
        out->w = 0;
        out->h = 0;
        return false;
    }
    if (out->w > (SIZE_MAX - 1u) / 4u) {
        free(z);
        out->w = 0;
        out->h = 0;
        return false;
    }
    size_t row = out->w * 4u + 1u;
    if (out->h > SIZE_MAX / row) {
        free(z);
        out->w = 0;
        out->h = 0;
        return false;
    }
    size_t total_raw = row * out->h;
    size_t bpr = out->w * 4u;
    size_t px_bytes = bpr * out->h;
    out->px = malloc(px_bytes);
    uint8_t *raw = malloc(total_raw);
    if (!out->px || !raw) {
        free(z);
        free(out->px);
        free(raw);
        out->px = NULL;
        out->w = 0;
        out->h = 0;
        return false;
    }
    static const uint16_t lbase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t lext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t dbase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const uint8_t dext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    size_t zend = zn - 4u;
    PngBitR br = { .src = z, .len = zend, .pos = 2u };
    size_t raw_pos = 0u;
    bool last = false;
    bool ok = true;
    while (!last && ok) {
        uint32_t bfinal = 0u, btype = 0u;
        if (!png_br_bits(&br, 1u, &bfinal) || !png_br_bits(&br, 2u, &btype)) { ok = false; break; }
        last = bfinal != 0u;
        if (btype == 0u) {
            br.bits = 0u;
            br.nbits = 0u;
            if (zend - br.pos < 4u) { ok = false; break; }
            uint16_t blen = (uint16_t)((uint16_t)z[br.pos] | ((uint16_t)z[br.pos + 1u] << 8u));
            uint16_t bnlen = (uint16_t)((uint16_t)z[br.pos + 2u] | ((uint16_t)z[br.pos + 3u] << 8u));
            if ((uint16_t)(blen ^ bnlen) != 0xFFFFu) { ok = false; break; }
            br.pos += 4u;
            if ((size_t)blen > zend - br.pos || (size_t)blen > total_raw - raw_pos) { ok = false; break; }
            if (blen > 0u) memcpy(raw + raw_pos, z + br.pos, (size_t)blen);
            br.pos += (size_t)blen;
            raw_pos += (size_t)blen;
        } else if (btype == 1u) {
            for (;;) {
                uint32_t code = 0u, bit = 0u, sym = 0u;
                if (!png_br_huff(&br, 7u, &code)) { ok = false; break; }
                if (code <= 0x17u) {
                    sym = 256u + code;
                } else {
                    if (!png_br_bits(&br, 1u, &bit)) { ok = false; break; }
                    code = (code << 1u) | bit;
                    if (code <= 0xBFu) {
                        sym = code - 0x30u;
                    } else if (code <= 0xC7u) {
                        sym = 280u + (code - 0xC0u);
                    } else {
                        if (!png_br_bits(&br, 1u, &bit)) { ok = false; break; }
                        code = (code << 1u) | bit;
                        sym = 144u + (code - 0x190u);
                    }
                }
                if (sym < 256u) {
                    if (raw_pos >= total_raw) { ok = false; break; }
                    raw[raw_pos++] = (uint8_t)sym;
                } else if (sym == 256u) {
                    break;
                } else if (sym <= 285u) {
                    uint32_t li = sym - 257u;
                    uint32_t extra = 0u, dcode = 0u, dextra = 0u;
                    if (!png_br_bits(&br, lext[li], &extra)) { ok = false; break; }
                    size_t mlen = (size_t)lbase[li] + (size_t)extra;
                    if (!png_br_huff(&br, 5u, &dcode) || dcode >= 30u) { ok = false; break; }
                    if (!png_br_bits(&br, dext[dcode], &dextra)) { ok = false; break; }
                    size_t dist = (size_t)dbase[dcode] + (size_t)dextra;
                    if (dist == 0u || dist > raw_pos || mlen > total_raw - raw_pos) { ok = false; break; }
                    for (size_t k = 0u; k < mlen; k++) raw[raw_pos + k] = raw[raw_pos - dist + k];
                    raw_pos += mlen;
                } else {
                    ok = false;
                    break;
                }
            }
        } else {
            ok = false;
        }
    }
    free(z);
    if (ok && (raw_pos != total_raw || br.pos != zend)) ok = false;
    for (size_t y = 0u; ok && y < out->h; y++) {
        const uint8_t *srow = raw + y * row;
        uint8_t *drow = out->px + y * bpr;
        uint8_t flt = srow[0];
        if (flt == 0u) {
            memcpy(drow, srow + 1u, bpr);
        } else if (flt == 1u) {
            for (size_t x = 0u; x < bpr; x++) {
                drow[x] = (uint8_t)(srow[1u + x] + (x >= 4u ? drow[x - 4u] : 0u));
            }
        } else {
            ok = false;
        }
    }
    free(raw);
    if (!ok) {
        free(out->px);
        out->px = NULL;
        out->w = 0;
        out->h = 0;
        return false;
    }
    return true;
}

// How many pixels of the point rect (x, y, w, h) are lit (any channel above 40), at 2x.
static size_t lit(const Png *p, float x, float y, float w, float h) {
    size_t n = 0;
    for (size_t py = (size_t)(y * 2); py < (size_t)((y + h) * 2) && py < p->h; py++) {
        for (size_t px = (size_t)(x * 2); px < (size_t)((x + w) * 2) && px < p->w; px++) {
            const uint8_t *c = p->px + (py * p->w + px) * 4;
            if (c[0] > 40 || c[1] > 40 || c[2] > 40) n++;
        }
    }
    return n;
}

static double undo_white_text_cov(double b) {
    if (b <= 0.002) return 0.0;
    const double bg_srgb = 0.06;
    const double bg_lin = 0.004776953480693729;
    double l = bg_lin + b * (1.0 - bg_lin);
    double s = (l <= 0.0031308) ? (12.92 * l) : (1.055 * pow(l, 1.0 / 2.4) - 0.055);
    double a = (s - bg_srgb) / (1.0 - bg_srgb);
    return a > 1.0 ? 1.0 : (a > 0.0 ? a : 0.0);
}

// Where the text in the point rect (x, y, w, h) is: the centre of its coverage in pixels, and how
// much there is. The red byte is undone back to coverage (sRGB, the backdrop at the rect's corner,
// then glyph_fs's sRGB-blend inverse transfer), which a glyph moved between pixels shares out linearly, so the
// centre moves by exactly the distance the glyph did.
static double ink_centre(const Png *p, float x, float y, float w, float h, double *cx, double *cy) {
    size_t x0 = (size_t)(x * 2), y0 = (size_t)(y * 2);
    double sum = 0, sx = 0, sy = 0, base = 0;
    for (size_t py = y0; py < (size_t)((y + h) * 2) && py < p->h; py++) {
        for (size_t px = x0; px < (size_t)((x + w) * 2) && px < p->w; px++) {
            double c = p->px[(py * p->w + px) * 4] / 255.0;
            double lin = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
            if (py == y0 && px == x0) base = lin;
            double span = 1.0 - base;
            double cov = (span <= 1e-6 || lin <= base + 0.004) ? 0.0 : undo_white_text_cov((lin - base) / span);
            sum += cov; sx += cov * ((double)px + 0.5); sy += cov * ((double)py + 0.5);
        }
    }
    *cx = sum > 0 ? sx / sum : 0;
    *cy = sum > 0 ? sy / sum : 0;
    return sum;
}

static void count_pass(void *ctx, void *device, void *encoder, void *target, uint32_t w, uint32_t h) {
    if (device && encoder && target && w && h) ++*(unsigned *)ctx;
}

static bool expect_origin(uint64_t host, int x, int y) {
    // A managed panel's ConfigureRequest is asynchronous.
    float xy[2] = {0};
    for (unsigned i = 0; i < 100; ++i) {
        HostEvent events[8];
        blood_linux_poll(host, 10, events, 8);
        if (blood_ui_panel_origin(host, xy, 2) && xy[0] == x && xy[1] == y) return true;
    }
    fprintf(stderr, "expected (%d,%d), got (%g,%g)\n", x, y, xy[0], xy[1]);
    return false;
}

// Run with --x11-origin on a dedicated X11 display (e.g. Xvfb with Openbox).
static int smoke_x11_origin(void) {
    if (!(blood_ui_capabilities() & UI_CAP_PANEL_ORIGIN)) return 1;
    for (unsigned kind = UI_WINDOW_FLOATING_PANEL; kind <= UI_WINDOW_OVERLAY_HUD; ++kind) {
        uint64_t host = blood_linux_open_kind(160, 80, NULL, 0, kind | UI_WINDOW_START_HIDDEN);
        if (!host) return 2;
        float xy[2];
        bool ok = !blood_ui_panel_origin(host, xy, 1) && !blood_ui_panel_origin(host, NULL, 2)
            && !blood_ui_set_panel_origin(host, NAN, 0) && !blood_ui_set_panel_origin(host, 0, INFINITY)
            && blood_ui_set_panel_origin(host, 101, 82) && blood_ui_set_min_size(host, 100, 40)
            && blood_linux_set_visible(host, 1) && expect_origin(host, 101, 82)
            && blood_ui_set_panel_origin(host, 310, 142) && expect_origin(host, 310, 142);
        if (ok && kind == UI_WINDOW_OVERLAY_HUD) {
            ok = blood_ui_set_panel_origin(host, -10, 42) && expect_origin(host, -10, 42);
        }
        blood_linux_close(host);
        if (!ok || blood_ui_panel_origin(host, xy, 2) || blood_ui_set_panel_origin(host, 0, 0)) return 3;
    }
    puts("X11 panel and HUD: initial origin, move, readback and invalid inputs -> ok");
    return 0;
}

static uint64_t rss_bytes(void) {
    unsigned long long total = 0, resident = 0;
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return 0;
    int n = fscanf(f, "%llu %llu", &total, &resident);
    fclose(f);
    return n == 2 ? resident * (uint64_t)sysconf(_SC_PAGESIZE) : 0;
}

// Replaces one 1024x1024 image 400 times (1.6 GB) with no frame between, as an app behind another
// window does. A software Vulkan driver keeps GPU memory in the process, so its growth shows here.
static bool replace_unseen(uint64_t host, uint32_t image, uint64_t *grew) {
    enum { DIM = 1024, TIMES = 400 };
    size_t len = (size_t)DIM * DIM * 4u;
    uint8_t *px = malloc(len);
    uint64_t before = rss_bytes();
    bool ok = px && before;
    for (int i = 0; ok && i < TIMES; i++) {
        memset(px, i & 0xFF, len);
        ok = blood_linux_image(host, image, px, len, DIM, DIM) == image;
        // Paced, so a busy machine's driver keeps up.
        nanosleep(&(struct timespec){ .tv_nsec = 2000000L }, NULL);
        uint64_t now = rss_bytes();
        if (now > before && now - before > *grew) *grew = now - before;
        if (!now || *grew > 384uLL << 20) ok = false;
    }
    free(px);
    return ok;
}

static StrokeInst dash(float x, float y) {
    StrokeInst s = wire(0.0f, 1.0f);
    s.ctrl = (blood_f32x4){ x, y, x + 4, y };
    s.end_w = (blood_f32x4){ x + 8, y, 3, 8 };
    s.arc = (blood_f16x4){ 0, 1, 0, 0 };
    return s;
}

static TriInst corner(float x, float y) {
    return (TriInst){ .a = { x, y }, .b = { x + 16, y }, .c = { x, y + 16 },
                      .ink_a = { 1, 1, 1, 1 }, .ink_b = { 1, 1, 1, 1 }, .ink_c = { 1, 1, 1, 1 },
                      .meta = { UI_NO_CLIP, 0, 0, 0 } };
}

// Whether a w x h frame of the 128x64 window is lit at a point.
static bool lit_at(const uint8_t *px, uint32_t w, uint32_t h, uint32_t x, uint32_t y) {
    const uint8_t *c = px + ((size_t)(y * h / 64u) * w + x * w / 128u) * 4u;
    return c[0] > 128 || c[1] > 128 || c[2] > 128;
}

// Frames of MANY strokes, triangles and quads, all but one of each piled up on the left and the last
// alone on the right, so a renderer that stops early leaves the right dark. Small frames before and
// after show that the right is dark without them.
static bool draws_every_instance(void) {
    enum { MANY = 6000, FEW = 2 };
    static StrokeInst strokes[MANY], swapped[MANY];
    static TriInst tris[MANY];
    static QuadInst quads[MANY];
    for (int i = 0; i < MANY; i++) {
        bool last = i == MANY - 1;
        strokes[i] = dash(last ? 100 : 8, 12);
        tris[i] = corner(last ? 100 : 8, 24);
        quads[i] = last ? quad(100, 44, 16, 16, 1, 1, 1) : quad(8, 44, 16, 16, 1, 1, 1);
        // An overlay stroke declared first is drawn last, and takes the host's sorting path.
        swapped[i] = dash(i == 0 ? 100 : 8, 12);
        if (i == 0) swapped[i].meta[2] |= UI_STROKE_OVERLAY;
    }
    static const char title[] = "Many";
    uint64_t host = blood_linux_open(128, 64, (const uint8_t *)title, sizeof(title) - 1);
    if (!host) return false;
    // Strokes grow alone, then everything grows, then the sorting path runs in the grown buffer.
    const struct { const StrokeInst *strokes; uint64_t sn, tn, qn; } frames[] = {
        { strokes, FEW, FEW, FEW }, { strokes, MANY, FEW, FEW }, { strokes, MANY, MANY, MANY },
        { swapped, MANY, 0, 0 }, { strokes, FEW, FEW, FEW }, { strokes, 0, 0, 0 },
    };
    uint64_t dim = blood_ui_read_pixels(host, NULL, 0);
    uint32_t w = (uint32_t)(dim >> 32), h = (uint32_t)dim;
    size_t len = (size_t)w * h * 4u;
    uint8_t *px = len ? malloc(len) : NULL;
    bool ok = px != NULL;
    for (size_t i = 0; ok && i < sizeof(frames) / sizeof(frames[0]); i++) {
        uint64_t sn = frames[i].sn, tn = frames[i].tn, qn = frames[i].qn;
        if (!blood_ui_present_frame(host, quads, qn, tris, tn, NULL, 0, NULL, 0, NULL, 0, frames[i].strokes, sn, NULL, 0, NULL, 0, 2u, 0)
            || blood_ui_read_pixels(host, px, len) != len) {
            printf("smoke_linux: frame %zu was not presented and read back\n", i);
            ok = false;
            break;
        }
        bool s = lit_at(px, w, h, 104, 12), t = lit_at(px, w, h, 104, 28), q = lit_at(px, w, h, 108, 52);
        if (s == (sn == MANY) && t == (tn == MANY) && q == (qn == MANY)) continue;
        printf("smoke_linux: frame %zu of %llu strokes, %llu triangles, %llu quads lit stroke=%d triangle=%d quad=%d\n", i,
               (unsigned long long)sn, (unsigned long long)tn, (unsigned long long)qn, s, t, q);
        ok = false;
    }
    free(px);
    blood_linux_close(host);
    return ok;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--x11-origin")) return smoke_x11_origin();
    const char *png = NULL;
    int frames_arg = 0;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--headless-render") == 0) png = argv[i + 1];
        else if (strcmp(argv[i], "--frames") == 0) {
            int n = atoi(argv[i + 1]);
            frames_arg = n < 1 ? 1 : (n > 100000 ? 100000 : n);
        }
    }
    if (!png) { fprintf(stderr, "usage: smoke_linux --headless-render out.png [--frames N]\n"); return 2; }
    // Default --headless-render stays silent for --frames N polls unless opted into the script.
    unsetenv("BLOOD_UI_HEADLESS_SCRIPT");
    bool silent_ok = true;
    if (frames_arg > 0) {
        static const char stitle[] = "Silent";
        uint64_t sh = blood_linux_open(64, 64, (const uint8_t *)stitle, sizeof(stitle) - 1);
        HostEvent sev[4];
        silent_ok = sh != 0;
        for (int f = 0; f < frames_arg && silent_ok; f++) {
            silent_ok = blood_linux_poll(sh, 0, sev, 4) == 0;
        }
        silent_ok = silent_ok && blood_linux_poll(sh, 0, sev, 4) == 1 && sev[0].kind == 10u;
        if (sh) blood_linux_close(sh);
    }
    // Its window closes first: the PNG checked below is the one the main window writes.
    bool many_ok = draws_every_instance();
    printf("smoke_linux: many_instances=%s silent=%s\n",
           many_ok ? "ok" : "FAILED", silent_ok ? "ok" : "FAILED");
    setenv("BLOOD_UI_HEADLESS_SCRIPT", "1", 1);
    static const char title[] = "UI Smoke";
    uint64_t host = blood_linux_open(W_PT, H_PT, (const uint8_t *)title, sizeof(title) - 1);
    if (!host) { fprintf(stderr, "smoke_linux: no host\n"); return 2; }

    unsigned passes = 0;
    if (!blood_linux_post_next(host, count_pass, &passes)) return 2;
    static const char family[] = "DejaVu Serif";
    char file[1024];
    (void)find_mono_font_file(file, sizeof(file));
    static const char missing[] = "No Such Family Anywhere";
    uint64_t fam_ok = blood_linux_font(host, 16, (const uint8_t *)family, sizeof(family) - 1, 2);
    uint64_t file_ok = blood_linux_font(host, 17, (const uint8_t *)file, strlen(file), 0);
    uint64_t miss_ok = blood_linux_font(host, 18, (const uint8_t *)missing, sizeof(missing) - 1, 0);

    // A 64x64 checker of blue and green, opaque.
    static uint8_t rgba[64 * 64 * 4];
    for (uint32_t y = 0; y < 64; y++) for (uint32_t x = 0; x < 64; x++) {
        uint8_t *c = rgba + (y * 64 + x) * 4;
        bool on = ((x / 8) + (y / 8)) % 2 == 0;
        c[0] = on ? 30 : 20; c[1] = on ? 90 : 200; c[2] = on ? 230 : 60; c[3] = 255;
    }
    uint64_t image = blood_linux_image(host, 0, rgba, sizeof(rgba), 64, 64);
    uint64_t again = blood_linux_image(host, image, rgba, sizeof(rgba), 64, 64);
    uint32_t external = UI_IMAGE_EXTERNAL | 1u;
    if (blood_linux_image(host, external, rgba, sizeof(rgba), 64, 64) != external) return 2;
    if (blood_linux_image(host, UI_IMAGE_EXTERNAL, rgba, sizeof(rgba), 64, 64)) return 2;
    uint64_t spare = blood_linux_image(host, 0, rgba, sizeof(rgba), 64, 64);
    uint64_t freed = blood_linux_image_release(host, spare);
    uint64_t short_ok = blood_linux_image(host, 0, rgba, 16, 64, 64);
    uint64_t full = blood_linux_toggle_fullscreen(host);

    static const char text[] = "Blood UI on Linux" "serif" "let x = 1";
    uint32_t keys = 0, frames = 0, ticks = 0;
    uint64_t unseen_grew = 0;
    bool unseen_ok = false;
    bool quit = false;
    HostEvent ev[8];
    while (!quit && frames < 100000) {
        uint64_t n = blood_linux_poll(host, 0, ev, 8);
        uint64_t t_ns = 0;
        for (uint64_t i = 0; i < n; i++) {
            if (ev[i].kind == 7 || ev[i].kind == 8) keys++;
            if (ev[i].kind == 1) ticks++;
            if (ev[i].kind == 10) quit = true;
            t_ns = ev[i].t_ns;
        }
        if (quit) break;
        float phase = (float)(t_ns % 1000000000uLL) / 1e9f;
        QuadInst quads[2] = { quad(0, 0, W_PT, H_PT, 0.012f, 0.012f, 0.016f), quad(24, 100, 320, 60, 0.05f, 0.05f, 0.07f) };
        // The last two are one run at rest and the same run 24 points lower, shifted half a pixel
        // right and a quarter down (TextRun.shift), for the PNG to measure.
        TextRun runs[5] = {
            run(24, 20, 400, 40, 0, 17, 28, 16), run(24, 64, 300, 30, 17, 5, 20, 17), run(36, 110, 300, 40, 22, 9, 16, 4),
            run(180, 172, 160, 20, 0, 8, 14, 0), run(180, 196, 160, 20, 0, 8, 14, 0),
        };
        runs[4].shift = (blood_f32x2){ 0.25f, 0.125f };
        StrokeInst strokes[2] = { wire(phase * 1.25f - 0.25f, phase * 1.25f), arc(phase * 6.2831855f) };
        ImageInst img;
        memset(&img, 0, sizeof(img));
        img.rect = (blood_f32x4){ 24, 170, 128, 100 };
        img.uv = (blood_f32x4){ 0, 0, 1, 1 };
        img.tint = (blood_f16x4){ 1, 1, 1, 1 };
        img.image = frames ? external : (uint32_t)image;
        TriInst tri = { .a = {390, 20}, .b = {450, 20}, .c = {390, 80},
                        .ink_a = {1, 0, 0, 1}, .ink_b = {0, 1, 0, 1}, .ink_c = {0, 0, 1, 1},
                        .meta = {UINT32_MAX, 0, 0, 0} };
        blood_ui_present_frame(host, quads, 2, &tri, 1, NULL, 0, runs, 5, (const uint8_t *)text, sizeof(text) - 1, strokes, 2, &img, 1, NULL, 0, 2u, 0);
        frames++;
        // The frames after this one must show the checker, the newest of these uploads.
        if (frames == 60) {
            unseen_ok = replace_unseen(host, external, &unseen_grew)
                && blood_linux_image(host, external, rgba, sizeof(rgba), 64, 64) == external;
        }
    }
    blood_linux_close(host);

    if (passes != 1) return 2;
    Png p = { 0 };
    bool loaded = load_png(png, &p);
    size_t pic = loaded ? lit(&p, 30, 176, 116, 88) : 0;
    size_t words = loaded ? lit(&p, 24, 20, 260, 40) : 0;
    size_t serif = loaded ? lit(&p, 24, 64, 120, 30) : 0;
    size_t lines = loaded ? lit(&p, 360, 140, 80, 80) + lit(&p, 0, 228, 480, 80) : 0;
    // The checker is blue and green: its pixels must not be grey.
    size_t coloured = 0;
    if (loaded) {
        for (size_t py = 352; py < 528 && py < p.h; py++) for (size_t px = 60; px < 292 && px < p.w; px++) {
            const uint8_t *c = p.px + (py * p.w + px) * 4;
            int hi = c[0] > c[1] ? (c[0] > c[2] ? c[0] : c[2]) : (c[1] > c[2] ? c[1] : c[2]);
            int lo = c[0] < c[1] ? (c[0] < c[2] ? c[0] : c[2]) : (c[1] < c[2] ? c[1] : c[2]);
            if (hi - lo > 60) coloured++;
        }
    }
    // The shifted run is the resting one moved 48 pixels down by its rect and (0.5, 0.25) by its shift.
    double rx = 0, ry = 0, sx = 0, sy = 0;
    double rest_ink = loaded ? ink_centre(&p, 176, 170, 168, 24, &rx, &ry) : 0;
    double shift_ink = loaded ? ink_centre(&p, 176, 194, 168, 24, &sx, &sy) : 0;
    bool shift_ok = rest_ink > 100 && fabs(shift_ink - rest_ink) < 0.02 * rest_ink && fabs(sx - rx - 0.5) < 0.06 && fabs(sy - ry - 48.25) < 0.06;
    printf("smoke_linux: unseen_replace=%s grew=%lluMB\n", unseen_ok ? "ok" : "FAILED", (unsigned long long)(unseen_grew >> 20));
    bool ok = loaded && many_ok && unseen_ok && lit(&p, 394, 24, 12, 12) > 200 && shift_ok && fam_ok == 1 && file_ok == 1 && miss_ok == 0 && image == 1 && again == 1 && spare == 2 && freed == 1
        && short_ok == 0 && full == 0 && keys == 6 && ticks > 100 && frames > 100 && loaded
        && pic > 30000 && coloured > 30000 && words > 500 && serif > 200 && lines > 500;
    ok = ok && silent_ok;
    free(p.px);
    printf("smoke_linux: family=%llu file=%llu missing=%llu image=%llu replace=%llu spare=%llu freed=%llu short=%llu fullscreen=%llu keys=%u ticks=%u frames=%u png=%zux%zu image_px=%zu coloured=%zu title_px=%zu serif_px=%zu stroke_px=%zu text_shift=%s (%.3f, %.3f) -> %s\n",
           (unsigned long long)fam_ok, (unsigned long long)file_ok, (unsigned long long)miss_ok, (unsigned long long)image,
           (unsigned long long)again, (unsigned long long)spare, (unsigned long long)freed, (unsigned long long)short_ok,
           (unsigned long long)full, keys, ticks, frames, p.w, p.h, pic, coloured, words, serif, lines, shift_ok ? "ok" : "FAILED", sx - rx, sy - ry, ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
