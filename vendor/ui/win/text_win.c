// Owned DirectWrite grayscale R8 text engine for ui on Windows (pkg/ui/win/text_win.c):
// - IDWriteFactory3::CreateGlyphRunAnalysis with DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC,
//   DWRITE_GRID_FIT_MODE_ENABLED, DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, and
//   CreateAlphaTexture(DWRITE_TEXTURE_ALIASED_1x1) feeding a 2048x2048 R8 shelf atlas
//   with 4 quarter-pixel horizontal subbins (subbin * 0.25f).
// - 1:1 logical pixel sizing: fontEmSize = (size_milli / 64.0f) * scale, pixelsPerDip = 1.0f
//   (never scaled by 96/72).
// - UTF-16 IDWriteFontFallback::MapCharacters (Segoe UI Variable Text / Segoe UI / Cascadia Mono / Consolas + custom
//   .ttf/.otf files via IDWriteFontSetBuilder1::AddFontFile + IDWriteFontFamily::GetFamilyNames
//   for CJK/symbol fallback), reusable shaping scratch buffers (0 per-frame calloc/free),
//   and a bounded <= 4 MB shaped-glyph + width cache keyed by (face_slot, slot_rev, em_q4, opsz_bucket, utf8_hash).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include "ui_win.h"
#include "dwrite_c.h"
#include "../ui_ime.h"
#include "../ui_clips.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GLYPH_BITS            14u
#define GLYPH_CAP             (1u << GLYPH_BITS)
#define FACE_ID_CAP           UI_FACE_SLOTS
_Static_assert(FACE_ID_CAP >= UI_FACE_SLOTS && FACE_ID_CAP <= 0x3FFFu, "face_cache must hold every slot with non-zero 14-bit IDs");
#define SHAPE_INIT_CAP        512u
#define SHAPE_MAX             65536u
// DirectWrite GetGlyphs returns E_INVALIDARG for maxGlyphCount > UINT16_MAX or
// textLength >= 32767 (cluster_map is UINT16), so chunk long script runs below that.
#define SHAPE_CALL_GLYPH_MAX  65535u
#define SHAPE_CHUNK_U16       16384u
#define GLYPH_MAX_PX          256u
#define FAMILY_CAP            128u
#define PATH_CAP              1024u
#define SCRIPT_CAP            128u
#define UI_CLUSTER_SPACE      0x80000000u
#define UI_CLUSTER_ICON       0x40000000u
#define UI_CLUSTER_FLAGS      (UI_CLUSTER_SPACE | UI_CLUSTER_ICON)

// Bounded <= 4 MB shaped-glyph + width cache (~3.59 MB ceiling), grown lazily on demand.
#define SHAPE_CACHE_BITS       11u
#define SHAPE_CACHE_SLOTS      (1u << SHAPE_CACHE_BITS)
#define SHAPE_CACHE_GLYPH_INIT 4096u
#define SHAPE_CACHE_GLYPH_CAP  98304u
#define SHAPE_CACHE_TEXT_INIT  32768u
#define SHAPE_CACHE_TEXT_CAP   524288u
#define SHAPE_CACHE_PROBES     16u

#define DW_RELEASE(p) do { if (p) { (p)->lpVtbl->Release(p); (p) = NULL; } } while (0)

// Optical-size buckets for default Segoe UI Variable sans slots (0..3, 5).
typedef enum UiOpszBucket {
    UI_OPSZ_SMALL   = 0u, // < 12.0 pt    -> opsz = 8.0
    UI_OPSZ_TEXT    = 1u, // 12..<20.0 pt -> opsz = 10.5 (slot->face)
    UI_OPSZ_DISPLAY = 2u, // >= 20.0 pt   -> opsz = 36.0
    UI_OPSZ_COUNT   = 3u,
} UiOpszBucket;

typedef struct FaceSlot {
    WCHAR                  family[FAMILY_CAP];
    DWRITE_FONT_WEIGHT     weight;
    DWRITE_FONT_STYLE      style;
    IDWriteFontCollection *collection; // NULL => system font collection
    IDWriteFontFace       *face;       // Resolved primary face (Text bucket when has_opsz)
    IDWriteFontFace       *opsz_face[UI_OPSZ_COUNT]; // Lazily instantiated Small/Display faces
    DWRITE_FONT_METRICS    metrics;    // Kept from primary face for consistent line heights
    uint16_t               face_id;
    bool                   opsz_tried[UI_OPSZ_COUNT];
    bool                   has_opsz;    // True on default Segoe UI Variable sans slots
    bool                   axis_weight; // True when face uses a variable wght axis override
    bool                   set;
} FaceSlot;

typedef struct FaceCacheEntry {
    IDWriteFontFace    *face;
    DWRITE_FONT_METRICS metrics;
    uint16_t            id;
} FaceCacheEntry;

typedef struct GlyphEntry {
    uint64_t key;
    uint16_t x, y, w, h;
    int16_t  bx, by;
    bool     used;
    bool     has_ct;
} GlyphEntry;

typedef struct ShapedGlyph {
    IDWriteFontFace *face;
    uint16_t         face_id;
    uint16_t         gid;
    uint32_t         em_q4;
    uint32_t         u16_cluster; // bit 31: UI_CLUSTER_SPACE, bit 30: UI_CLUSTER_ICON (grayscale-only)
    float            adv;
    float            dx;
    float            dy;
} ShapedGlyph;

typedef struct ShapeCacheEntry {
    uint64_t hash;
    uint32_t face_slot;
    uint32_t slot_rev;
    uint32_t em_q4;
    uint32_t text_off;
    uint32_t text_len;
    uint32_t glyph_off;
    uint32_t glyph_count;
    float    width_px;
    uint8_t  opsz_bucket;
    bool     used;
} ShapeCacheEntry;

_Static_assert(
    sizeof(ShapeCacheEntry) * SHAPE_CACHE_SLOTS
        + sizeof(ShapedGlyph) * SHAPE_CACHE_GLYPH_CAP
        + SHAPE_CACHE_TEXT_CAP <= 4u * 1024u * 1024u,
    "shaped-glyph cache must remain bounded <= 4 MB"
);

typedef struct ScriptRun {
    uint32_t               start;
    uint32_t               len;
    DWRITE_SCRIPT_ANALYSIS sa;
} ScriptRun;

struct UiText {
    IDWriteFactory3       *factory;
    IDWriteFontCollection *sys_col;
    IDWriteTextAnalyzer   *analyzer;
    IDWriteFontFallback   *fallback;
    float                  scale;
    FaceSlot               slots[UI_FACE_SLOTS];
    uint32_t               slot_rev[UI_FACE_SLOTS];
    FaceCacheEntry         face_cache[FACE_ID_CAP];
    uint32_t               face_cache_n;
    uint16_t               next_face_id;
    GlyphEntry             glyphs[GLYPH_CAP];
    uint8_t               *atlas;
    uint8_t               *atlas_rgba;  // Lazily allocated UI_ATLAS_DIM^2 * 4 ClearType 3x1 atlas
    uint8_t               *scratch;     // GLYPH_MAX_PX * GLYPH_MAX_PX
    uint8_t               *scratch_rgb; // Lazily allocated GLYPH_MAX_PX * GLYPH_MAX_PX * 3
    uint32_t               shelf_x, shelf_y, shelf_h;
    uint32_t               dirty_y0, dirty_y1;
    uint32_t               ct_dirty_y0, ct_dirty_y1;
    uint32_t              *ct_mask;
    uint32_t               ct_mask_cap;
    bool                   cleartype;
    bool                   atlas_full;
    bool                   last_shape_complete;
    ShapedGlyph           *shaped;
    uint32_t               shaped_cap;

    // Reusable UTF-16 & shaping scratch buffers (0 per-frame calloc/free churn).
    WCHAR                           *u16_buf;
    uint32_t                         u16_cap;
    UINT16                          *sh_cmap;
    DWRITE_SHAPING_TEXT_PROPERTIES  *sh_tprops;
    uint32_t                         sh_text_cap;
    UINT16                          *sh_gids;
    DWRITE_SHAPING_GLYPH_PROPERTIES *sh_gprops;
    FLOAT                           *sh_advs;
    DWRITE_GLYPH_OFFSET             *sh_offs;
    uint32_t                        *sh_glyph_cl;
    uint32_t                         sh_glyph_cap;

    // Bounded <= 4 MB shaped-glyph + width cache (glyph/text arenas grow lazily).
    ShapeCacheEntry       *sc_entries;
    ShapedGlyph           *sc_glyphs;
    uint8_t               *sc_text;
    uint32_t               sc_glyph_cap;
    uint32_t               sc_text_cap;
    uint32_t               sc_glyph_used;
    uint32_t               sc_text_used;
    uint64_t               shape_cache_hits;
    uint64_t               shape_cache_misses;
};

static DWRITE_FONT_WEIGHT map_weight(uint32_t w) {
    switch (w) {
        case 0u: return DWRITE_FONT_WEIGHT_REGULAR;
        case 1u: return DWRITE_FONT_WEIGHT_MEDIUM;
        case 2u: return DWRITE_FONT_WEIGHT_SEMI_BOLD;
        case 3u: return DWRITE_FONT_WEIGHT_BOLD;
        case 5u: return DWRITE_FONT_WEIGHT_LIGHT;
        default: return DWRITE_FONT_WEIGHT_BOLD;
    }
}

static uint64_t hash_utf8_bytes(const uint8_t *s, uint32_t len) {
    uint64_t h = 0xCBF29CE484222325uLL;
    for (uint32_t i = 0u; i < len; i++) {
        h ^= (uint64_t)s[i];
        h *= 0x100000001B3uLL;
    }
    return h;
}

static void clear_shape_cache(UiText *t) {
    if (!t) return;
    if (t->sc_entries) memset(t->sc_entries, 0, sizeof(ShapeCacheEntry) * SHAPE_CACHE_SLOTS);
    t->sc_glyph_used = 0u;
    t->sc_text_used = 0u;
}

static bool ensure_u16_scratch(UiText *t, uint32_t need) {
    if (!t || need == 0u) return false;
    if (need <= t->u16_cap) return true;
    uint32_t cap = t->u16_cap ? t->u16_cap : 512u;
    while (cap < need) {
        if (cap > 0x200000u) return false;
        cap *= 2u;
    }
    WCHAR *buf = malloc((size_t)cap * sizeof(WCHAR));
    if (!buf) return false;
    free(t->u16_buf);
    t->u16_buf = buf;
    t->u16_cap = cap;
    return true;
}

static bool ensure_shape_scratch(UiText *t, uint32_t need_text, uint32_t need_glyphs) {
    if (!t) return false;
    if (need_text > t->sh_text_cap) {
        uint32_t cap = t->sh_text_cap ? t->sh_text_cap : 256u;
        while (cap < need_text) {
            if (cap > 0x200000u) return false;
            cap *= 2u;
        }
        UINT16 *cmap = malloc((size_t)cap * sizeof(UINT16));
        DWRITE_SHAPING_TEXT_PROPERTIES *tprops = malloc((size_t)cap * sizeof(DWRITE_SHAPING_TEXT_PROPERTIES));
        if (!cmap || !tprops) {
            free(cmap);
            free(tprops);
            return false;
        }
        free(t->sh_cmap);
        free(t->sh_tprops);
        t->sh_cmap = cmap;
        t->sh_tprops = tprops;
        t->sh_text_cap = cap;
    }
    if (need_glyphs > SHAPE_CALL_GLYPH_MAX) return false;
    if (need_glyphs > t->sh_glyph_cap) {
        uint32_t cap = t->sh_glyph_cap ? t->sh_glyph_cap : SHAPE_INIT_CAP;
        while (cap < need_glyphs) {
            if (cap > SHAPE_CALL_GLYPH_MAX / 2u) { cap = SHAPE_CALL_GLYPH_MAX; break; }
            cap *= 2u;
        }
        UINT16 *gids = malloc((size_t)cap * sizeof(UINT16));
        DWRITE_SHAPING_GLYPH_PROPERTIES *gprops = malloc((size_t)cap * sizeof(DWRITE_SHAPING_GLYPH_PROPERTIES));
        FLOAT *advs = malloc((size_t)cap * sizeof(FLOAT));
        DWRITE_GLYPH_OFFSET *offs = malloc((size_t)cap * sizeof(DWRITE_GLYPH_OFFSET));
        uint32_t *glyph_cl = malloc((size_t)cap * sizeof(uint32_t));
        if (!gids || !gprops || !advs || !offs || !glyph_cl) {
            free(gids);
            free(gprops);
            free(advs);
            free(offs);
            free(glyph_cl);
            return false;
        }
        free(t->sh_gids);
        free(t->sh_gprops);
        free(t->sh_advs);
        free(t->sh_offs);
        free(t->sh_glyph_cl);
        t->sh_gids = gids;
        t->sh_gprops = gprops;
        t->sh_advs = advs;
        t->sh_offs = offs;
        t->sh_glyph_cl = glyph_cl;
        t->sh_glyph_cap = cap;
    }
    return true;
}

static uint32_t grow_cap_u32(uint32_t cur, uint32_t init, uint32_t need, uint32_t max_cap) {
    uint32_t cap = cur ? cur : init;
    if (cap > max_cap) cap = max_cap;
    while (cap < need) {
        if (cap > max_cap / 2u) return max_cap;
        cap *= 2u;
    }
    return cap;
}

static bool ensure_shaped_cap(UiText *t, uint32_t need) {
    if (!t || need > SHAPE_MAX) return false;
    if (need <= t->shaped_cap) return true;
    uint32_t cap = grow_cap_u32(t->shaped_cap, SHAPE_INIT_CAP, need, SHAPE_MAX);
    ShapedGlyph *buf = realloc(t->shaped, (size_t)cap * sizeof(ShapedGlyph));
    if (!buf) return false;
    t->shaped = buf;
    t->shaped_cap = cap;
    return true;
}

static bool ensure_shape_cache_cap(UiText *t, uint32_t need_glyphs, uint32_t need_text) {
    if (!t || need_glyphs > SHAPE_CACHE_GLYPH_CAP || need_text > SHAPE_CACHE_TEXT_CAP) return false;
    if (need_glyphs > t->sc_glyph_cap) {
        uint32_t cap = grow_cap_u32(t->sc_glyph_cap, SHAPE_CACHE_GLYPH_INIT, need_glyphs, SHAPE_CACHE_GLYPH_CAP);
        ShapedGlyph *buf = realloc(t->sc_glyphs, (size_t)cap * sizeof(ShapedGlyph));
        if (!buf) return false;
        t->sc_glyphs = buf;
        t->sc_glyph_cap = cap;
    }
    if (need_text > t->sc_text_cap) {
        uint32_t cap = grow_cap_u32(t->sc_text_cap, SHAPE_CACHE_TEXT_INIT, need_text, SHAPE_CACHE_TEXT_CAP);
        uint8_t *buf = realloc(t->sc_text, (size_t)cap);
        if (!buf) return false;
        t->sc_text = buf;
        t->sc_text_cap = cap;
    }
    return true;
}

// -----------------------------------------------------------------------------
// Stack-allocated pure-C COM objects: IDWriteTextAnalysisSource & Sink
// -----------------------------------------------------------------------------
typedef struct CTextSource {
    IDWriteTextAnalysisSource iface;
    const WCHAR              *text;
    uint32_t                  len;
    const WCHAR              *locale;
} CTextSource;

static HRESULT STDMETHODCALLTYPE src_qi(IDWriteTextAnalysisSource *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &UI_IID_IDWriteTextAnalysisSource)) {
        *ppv = This;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE src_addref(IDWriteTextAnalysisSource *This) { (void)This; return 1u; }
static ULONG STDMETHODCALLTYPE src_release(IDWriteTextAnalysisSource *This) { (void)This; return 1u; }

static HRESULT STDMETHODCALLTYPE src_text_at(IDWriteTextAnalysisSource *This, UINT32 pos, const WCHAR **str, UINT32 *len) {
    CTextSource *s = (CTextSource *)This;
    if (pos >= s->len) { *str = NULL; *len = 0u; return S_OK; }
    *str = s->text + pos;
    *len = s->len - pos;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE src_text_before(IDWriteTextAnalysisSource *This, UINT32 pos, const WCHAR **str, UINT32 *len) {
    CTextSource *s = (CTextSource *)This;
    if (pos == 0u || pos > s->len) { *str = NULL; *len = 0u; return S_OK; }
    *str = s->text;
    *len = pos;
    return S_OK;
}

static DWRITE_READING_DIRECTION STDMETHODCALLTYPE src_dir(IDWriteTextAnalysisSource *This) {
    (void)This;
    return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
}

static HRESULT STDMETHODCALLTYPE src_locale(IDWriteTextAnalysisSource *This, UINT32 pos, UINT32 *len, const WCHAR **locale) {
    CTextSource *s = (CTextSource *)This;
    *len = pos < s->len ? (s->len - pos) : 0u;
    *locale = s->locale;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE src_numsub(IDWriteTextAnalysisSource *This, UINT32 pos, UINT32 *len, void **sub) {
    CTextSource *s = (CTextSource *)This;
    *len = pos < s->len ? (s->len - pos) : 0u;
    *sub = NULL;
    return S_OK;
}

static const IDWriteTextAnalysisSourceVtbl g_src_vtbl = {
    .QueryInterface = src_qi,
    .AddRef = src_addref,
    .Release = src_release,
    .GetTextAtPosition = src_text_at,
    .GetTextBeforePosition = src_text_before,
    .GetParagraphReadingDirection = src_dir,
    .GetLocaleName = src_locale,
    .GetNumberSubstitution = src_numsub,
};

typedef struct CTextSink {
    IDWriteTextAnalysisSink iface;
    ScriptRun               runs[SCRIPT_CAP];
    uint32_t                count;
    bool                    overflow;
} CTextSink;

static HRESULT STDMETHODCALLTYPE sink_qi(IDWriteTextAnalysisSink *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &UI_IID_IDWriteTextAnalysisSink)) {
        *ppv = This;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE sink_addref(IDWriteTextAnalysisSink *This) { (void)This; return 1u; }
static ULONG STDMETHODCALLTYPE sink_release(IDWriteTextAnalysisSink *This) { (void)This; return 1u; }

static HRESULT STDMETHODCALLTYPE sink_set_script(IDWriteTextAnalysisSink *This, UINT32 pos, UINT32 len, const DWRITE_SCRIPT_ANALYSIS *sa) {
    CTextSink *sk = (CTextSink *)This;
    if (!sa) return E_INVALIDARG;
    if (sk->count >= SCRIPT_CAP) {
        sk->overflow = true;
        return E_FAIL;
    }
    sk->runs[sk->count++] = (ScriptRun){ .start = pos, .len = len, .sa = *sa };
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_set_lb(IDWriteTextAnalysisSink *This, UINT32 p, UINT32 l, const void *b) { (void)This; (void)p; (void)l; (void)b; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_set_bidi(IDWriteTextAnalysisSink *This, UINT32 p, UINT32 l, UINT8 e, UINT8 r) { (void)This; (void)p; (void)l; (void)e; (void)r; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_set_num(IDWriteTextAnalysisSink *This, UINT32 p, UINT32 l, void *s) { (void)This; (void)p; (void)l; (void)s; return S_OK; }

static const IDWriteTextAnalysisSinkVtbl g_sink_vtbl = {
    .QueryInterface = sink_qi,
    .AddRef = sink_addref,
    .Release = sink_release,
    .SetScriptAnalysis = sink_set_script,
    .SetLineBreakpoints = sink_set_lb,
    .SetBidiLevel = sink_set_bidi,
    .SetNumberSubstitution = sink_set_num,
};

// -----------------------------------------------------------------------------
// Face cache & glyph atlas management
// -----------------------------------------------------------------------------
static void clear_face_cache(UiText *t) {
    for (uint32_t i = 0u; i < t->face_cache_n; i++) {
        DW_RELEASE(t->face_cache[i].face);
    }
    t->face_cache_n = 0u;
    t->next_face_id = 1u;
}

static uint16_t intern_face(UiText *t, IDWriteFontFace *face, DWRITE_FONT_METRICS *out_metrics) {
    if (!face) return 0u;
    for (uint32_t i = 0u; i < t->face_cache_n; i++) {
        if (t->face_cache[i].face == face) {
            if (out_metrics) *out_metrics = t->face_cache[i].metrics;
            return t->face_cache[i].id;
        }
    }
    if (t->face_cache_n >= FACE_ID_CAP) {
        t->atlas_full = true;
        return 0u;
    }
    face->lpVtbl->AddRef(face);
    DWRITE_FONT_METRICS fm;
    memset(&fm, 0, sizeof(fm));
    face->lpVtbl->GetMetrics(face, &fm);
    uint16_t id = t->next_face_id++;
    if (id == 0u) id = t->next_face_id++;
    t->face_cache[t->face_cache_n++] = (FaceCacheEntry){ .face = face, .metrics = fm, .id = id };
    if (out_metrics) *out_metrics = fm;
    return id;
}

static void forget_glyphs(UiText *t) {
    clear_shape_cache(t);
    memset(t->glyphs, 0, sizeof(t->glyphs));
    memset(t->atlas, 0, (size_t)UI_ATLAS_DIM * UI_ATLAS_DIM);
    if (t->atlas_rgba) {
        memset(t->atlas_rgba, 0, (size_t)UI_ATLAS_DIM * UI_ATLAS_DIM * 4u);
        t->ct_dirty_y0 = 0u;
        t->ct_dirty_y1 = UI_ATLAS_DIM;
    } else {
        t->ct_dirty_y0 = UI_ATLAS_DIM;
        t->ct_dirty_y1 = 0u;
    }
    t->shelf_x = 1u;
    t->shelf_y = 1u;
    t->shelf_h = 0u;
    t->dirty_y0 = 0u;
    t->dirty_y1 = UI_ATLAS_DIM;
    t->atlas_full = false;
    clear_face_cache(t);
    for (uint32_t i = 0u; i < UI_FACE_SLOTS; i++) {
        if (t->slots[i].set && t->slots[i].face) {
            t->slots[i].face_id = intern_face(t, t->slots[i].face, &t->slots[i].metrics);
        }
    }
}

static void drop_slot(FaceSlot *fs) {
    for (uint32_t b = 0u; b < UI_OPSZ_COUNT; b++) {
        DW_RELEASE(fs->opsz_face[b]);
    }
    DW_RELEASE(fs->face);
    DW_RELEASE(fs->collection);
    memset(fs, 0, sizeof(*fs));
}

static void extract_family_name(IDWriteFontFamily *ff, WCHAR *out_family, uint32_t cap) {
    if (!ff || !out_family || cap == 0u) return;
    out_family[0] = 0;
    IDWriteLocalizedStrings *names = NULL;
    if (FAILED(ff->lpVtbl->GetFamilyNames(ff, &names)) || !names) return;
    UINT32 count = names->lpVtbl->GetCount(names);
    if (count > 0u) {
        UINT32 idx = 0u;
        BOOL exists = FALSE;
        if (FAILED(names->lpVtbl->FindLocaleName(names, L"en-us", &idx, &exists)) || !exists) {
            idx = 0u;
        }
        UINT32 slen = 0u;
        if (SUCCEEDED(names->lpVtbl->GetStringLength(names, idx, &slen)) && slen > 0u) {
            if (slen < cap) {
                if (FAILED(names->lpVtbl->GetString(names, idx, out_family, cap))) {
                    out_family[0] = 0;
                } else {
                    out_family[cap - 1u] = 0;
                }
            } else {
                WCHAR *tmp = calloc((size_t)slen + 1u, sizeof(WCHAR));
                if (tmp) {
                    if (SUCCEEDED(names->lpVtbl->GetString(names, idx, tmp, slen + 1u))) {
                        memcpy(out_family, tmp, (size_t)(cap - 1u) * sizeof(WCHAR));
                        out_family[cap - 1u] = 0;
                    }
                    free(tmp);
                }
            }
        }
    }
    DW_RELEASE(names);
}

// Instantiates a new IDWriteFontFace with a single variable axis clamped to its
// reported [minValue, maxValue] via IDWriteFontFace5 (Windows 10 1803+), keeping
// all other axes intact. Returns NULL (leaving `face` untouched) when the axis is
// absent, non-variable, or already within `min_delta` of the clamped target.
static IDWriteFontFace *create_variable_axis_face(
    IDWriteFontFace *face, DWRITE_FONT_AXIS_TAG axis_tag, FLOAT target, FLOAT min_delta
) {
    if (!face) return NULL;

    IDWriteFontFace5 *f5 = NULL;
    if (FAILED(face->lpVtbl->QueryInterface(face, &UI_IID_IDWriteFontFace5, (void **)&f5)) || !f5) {
        return NULL;
    }
    if (!f5->lpVtbl->HasVariations(f5)) {
        DW_RELEASE(f5);
        return NULL;
    }

    enum { MAX_AXES = 32 };
    UINT32 count = f5->lpVtbl->GetFontAxisValueCount(f5);
    DWRITE_FONT_AXIS_VALUE vals[MAX_AXES];
    if (count == 0u || count > (UINT32)MAX_AXES
        || FAILED(f5->lpVtbl->GetFontAxisValues(f5, vals, count))) {
        DW_RELEASE(f5);
        return NULL;
    }

    UINT32 a_ix = count;
    for (UINT32 i = 0u; i < count; i++) {
        if (vals[i].axisTag == axis_tag) { a_ix = i; break; }
    }
    if (a_ix >= count) {
        DW_RELEASE(f5);
        return NULL;
    }

    IDWriteFontResource *res = NULL;
    if (FAILED(f5->lpVtbl->GetFontResource(f5, &res)) || !res) {
        DW_RELEASE(f5);
        return NULL;
    }

    UINT32 rcount = res->lpVtbl->GetFontAxisCount(res);
    DWRITE_FONT_AXIS_RANGE ranges[MAX_AXES];
    bool a_var = false;
    FLOAT a_min = 0.0f, a_max = 0.0f;
    if (rcount > 0u && rcount <= (UINT32)MAX_AXES
        && SUCCEEDED(res->lpVtbl->GetFontAxisRanges(res, ranges, rcount))) {
        for (UINT32 i = 0u; i < rcount; i++) {
            if (ranges[i].axisTag == axis_tag) {
                DWRITE_FONT_AXIS_ATTRIBUTES attr = res->lpVtbl->GetFontAxisAttributes(res, i);
                if (((UINT32)attr & (UINT32)DWRITE_FONT_AXIS_ATTRIBUTES_VARIABLE) != 0u) {
                    a_var = true;
                    a_min = ranges[i].minValue;
                    a_max = ranges[i].maxValue;
                }
                break;
            }
        }
    }

    IDWriteFontFace5 *var_face = NULL;
    if (a_var && a_max > a_min) {
        FLOAT want = target;
        if (want < a_min) want = a_min;
        if (want > a_max) want = a_max;
        if (fabsf(want - vals[a_ix].value) >= min_delta) {
            vals[a_ix].value = want;
            UINT32 sims = face->lpVtbl->GetSimulations(face);
            if (axis_tag == DWRITE_FONT_AXIS_TAG_WEIGHT && a_max >= target) {
                sims &= ~(UINT32)DWRITE_FONT_SIMULATIONS_BOLD;
            }
            if (FAILED(res->lpVtbl->CreateFontFace(res, (DWRITE_FONT_SIMULATIONS)sims, vals, count, &var_face))) {
                var_face = NULL;
            }
        }
    }

    DW_RELEASE(res);
    DW_RELEASE(f5);
    return (IDWriteFontFace *)var_face;
}

// DirectWrite's IDWriteFontFamily::GetFirstMatchingFont only returns named instances
// (for example, Segoe UI Variable Text maps weight 500 to Semibold 600). Instantiate
// the requested `wght` directly while preserving all other axes (such as `opsz`).
static IDWriteFontFace *apply_variable_weight(
    IDWriteFontFace *face, DWRITE_FONT_WEIGHT target_weight, bool *out_applied
) {
    if (out_applied) *out_applied = false;
    IDWriteFontFace *var_face = create_variable_axis_face(
        face, DWRITE_FONT_AXIS_TAG_WEIGHT, (FLOAT)target_weight, 0.5f
    );
    if (!var_face) return face;
    DW_RELEASE(face);
    if (out_applied) *out_applied = true;
    return var_face;
}

static uint32_t slot_opsz_bucket(const FaceSlot *slot, float size_pt) {
    if (!slot || !slot->has_opsz || !isfinite(size_pt)) return UI_OPSZ_TEXT;
    if (size_pt < 12.0f) return UI_OPSZ_SMALL;
    if (size_pt < 20.0f) return UI_OPSZ_TEXT;
    return UI_OPSZ_DISPLAY;
}

static IDWriteFontFace *slot_face_for_bucket(FaceSlot *slot, uint32_t bucket) {
    if (!slot || !slot->face) return NULL;
    if (!slot->has_opsz || bucket == UI_OPSZ_TEXT || bucket >= UI_OPSZ_COUNT) return slot->face;
    if (!slot->opsz_tried[bucket]) {
        slot->opsz_tried[bucket] = true;
        FLOAT target = (bucket == UI_OPSZ_SMALL) ? 8.0f : 36.0f;
        slot->opsz_face[bucket] = create_variable_axis_face(
            slot->face, DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, target, 0.05f
        );
    }
    return slot->opsz_face[bucket] ? slot->opsz_face[bucket] : slot->face;
}

static bool resolve_family_in_collection(
    UiText *t, IDWriteFontCollection *col, const WCHAR *family, DWRITE_FONT_WEIGHT weight,
    bool intern_it, FaceSlot *out
) {
    if (!col || !family || family[0] == 0) return false;
    UINT32 index = 0u;
    BOOL exists = FALSE;
    HRESULT hr = col->lpVtbl->FindFamilyName(col, family, &index, &exists);
    if (FAILED(hr) || !exists) return false;
    IDWriteFontFamily *ff = NULL;
    hr = col->lpVtbl->GetFontFamily(col, index, &ff);
    if (FAILED(hr) || !ff) return false;
    IDWriteFont *font = NULL;
    hr = ff->lpVtbl->GetFirstMatchingFont(ff, weight, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font);
    DW_RELEASE(ff);
    if (FAILED(hr) || !font) return false;
    DWRITE_FONT_WEIGHT got_weight = font->lpVtbl->GetWeight(font);
    DWRITE_FONT_STYLE fstyle = font->lpVtbl->GetStyle(font);
    IDWriteFontFace *face = NULL;
    hr = font->lpVtbl->CreateFontFace(font, &face);
    DW_RELEASE(font);
    if (FAILED(hr) || !face) return false;

    bool axis_weight = false;
    if (got_weight != weight) {
        face = apply_variable_weight(face, weight, &axis_weight);
    }

    memset(out, 0, sizeof(*out));
    size_t flen = wcslen(family);
    if (flen >= FAMILY_CAP) flen = FAMILY_CAP - 1u;
    memcpy(out->family, family, flen * sizeof(WCHAR));
    out->family[flen] = 0;
    out->weight = weight;
    out->style = fstyle;
    out->face = face;
    face->lpVtbl->GetMetrics(face, &out->metrics);
    out->face_id = intern_it ? intern_face(t, face, NULL) : 0u;
    out->axis_weight = axis_weight;
    out->set = true;
    return true;
}

static bool localized_strings_match_ci(IDWriteLocalizedStrings *strs, const WCHAR *needle, size_t nlen) {
    UINT32 count = strs->lpVtbl->GetCount(strs);
    WCHAR stack_buf[128];
    for (UINT32 i = 0u; i < count; i++) {
        UINT32 slen = 0u;
        if (FAILED(strs->lpVtbl->GetStringLength(strs, i, &slen)) || (size_t)slen != nlen) continue;
        if (nlen < 128u) {
            if (SUCCEEDED(strs->lpVtbl->GetString(strs, i, stack_buf, 128u)) && _wcsicmp(stack_buf, needle) == 0) {
                return true;
            }
        } else {
            WCHAR *heap_buf = calloc(nlen + 1u, sizeof(WCHAR));
            if (!heap_buf) return false;
            bool eq = SUCCEEDED(strs->lpVtbl->GetString(strs, i, heap_buf, (UINT32)(nlen + 1u)))
                   && _wcsicmp(heap_buf, needle) == 0;
            free(heap_buf);
            if (eq) return true;
        }
    }
    return false;
}

static bool font_matches_family(IDWriteFont *font, const WCHAR *family) {
    if (!font || !family || family[0] == 0) return false;
    IDWriteFontFamily *ff = NULL;
    if (FAILED(font->lpVtbl->GetFontFamily(font, &ff)) || !ff) return false;
    IDWriteLocalizedStrings *names = NULL;
    bool eq = false;
    if (SUCCEEDED(ff->lpVtbl->GetFamilyNames(ff, &names)) && names) {
        eq = localized_strings_match_ci(names, family, wcslen(family));
    }
    DW_RELEASE(names);
    DW_RELEASE(ff);
    return eq;
}

static const WCHAR *const k_symbol_icon_families[] = {
    L"Segoe Fluent Icons",
    L"Segoe MDL2 Assets",
    L"Segoe UI Emoji",
    L"Segoe UI Symbol",
    L"Wingdings",
    L"Webdings",
    L"Symbol",
    L"Marlett",
};

static bool family_is_symbol_or_icon(const WCHAR *family) {
    if (!family || family[0] == 0) return false;
    for (size_t i = 0u; i < sizeof(k_symbol_icon_families) / sizeof(k_symbol_icon_families[0]); i++) {
        if (_wcsicmp(family, k_symbol_icon_families[i]) == 0) return true;
    }
    return false;
}

static bool font_is_symbol_or_icon(IDWriteFont *font) {
    if (!font) return false;
    IDWriteFontFamily *ff = NULL;
    if (FAILED(font->lpVtbl->GetFontFamily(font, &ff)) || !ff) return false;
    IDWriteLocalizedStrings *names = NULL;
    bool hit = false;
    if (SUCCEEDED(ff->lpVtbl->GetFamilyNames(ff, &names)) && names) {
        for (size_t i = 0u; i < sizeof(k_symbol_icon_families) / sizeof(k_symbol_icon_families[0]); i++) {
            const WCHAR *fam = k_symbol_icon_families[i];
            if (localized_strings_match_ci(names, fam, wcslen(fam))) {
                hit = true;
                break;
            }
        }
    }
    DW_RELEASE(names);
    DW_RELEASE(ff);
    return hit;
}

// Matches a PostScript name (OpenType name ID 6) across `col`, preferring non-simulated faces
// because DirectWrite exposes synthetic oblique duplicates sharing the upright PostScript name.
static bool resolve_postscript_in_collection(
    UiText *t, IDWriteFontCollection *col, const WCHAR *ps_name, FaceSlot *out
) {
    if (!col || !ps_name || ps_name[0] == 0) return false;
    size_t plen = wcslen(ps_name);
    if (plen == 0u || plen >= PATH_CAP) return false;

    IDWriteFontFamily *best_ff = NULL;
    IDWriteFont *best_font = NULL;
    bool best_exact = false;

    UINT32 fam_count = col->lpVtbl->GetFontFamilyCount(col);
    for (UINT32 fi = 0u; fi < fam_count && !best_exact; fi++) {
        IDWriteFontFamily *ff = NULL;
        if (FAILED(col->lpVtbl->GetFontFamily(col, fi, &ff)) || !ff) continue;
        UINT32 fcount = ff->lpVtbl->GetFontCount(ff);
        for (UINT32 j = 0u; j < fcount; j++) {
            IDWriteFont *font = NULL;
            if (FAILED(ff->lpVtbl->GetFont(ff, j, &font)) || !font) continue;
            IDWriteLocalizedStrings *strs = NULL;
            BOOL exists = FALSE;
            bool matched = false;
            HRESULT hr = font->lpVtbl->GetInformationalStrings(
                font, DWRITE_INFORMATIONAL_STRING_POSTSCRIPT_NAME, &strs, &exists
            );
            if (SUCCEEDED(hr) && exists && strs) {
                matched = localized_strings_match_ci(strs, ps_name, plen);
            }
            DW_RELEASE(strs);
            if (matched) {
                bool is_exact = font->lpVtbl->GetSimulations(font) == 0u;
                if (is_exact || !best_font) {
                    DW_RELEASE(best_font);
                    DW_RELEASE(best_ff);
                    best_font = font;
                    best_ff = ff;
                    best_ff->lpVtbl->AddRef(best_ff);
                    best_exact = is_exact;
                    font = NULL;
                    if (best_exact) break;
                }
            }
            DW_RELEASE(font);
        }
        DW_RELEASE(ff);
    }

    if (!best_font || !best_ff) {
        DW_RELEASE(best_font);
        DW_RELEASE(best_ff);
        return false;
    }

    IDWriteFontFace *face = NULL;
    HRESULT hr = best_font->lpVtbl->CreateFontFace(best_font, &face);
    if (FAILED(hr) || !face) {
        DW_RELEASE(best_font);
        DW_RELEASE(best_ff);
        return false;
    }

    memset(out, 0, sizeof(*out));
    extract_family_name(best_ff, out->family, FAMILY_CAP);
    out->weight = best_font->lpVtbl->GetWeight(best_font);
    out->style = best_font->lpVtbl->GetStyle(best_font);
    out->face = face;
    face->lpVtbl->GetMetrics(face, &out->metrics);
    out->face_id = intern_face(t, face, NULL);
    out->set = true;
    DW_RELEASE(best_font);
    DW_RELEASE(best_ff);
    return true;
}

static bool resolve_font_file(UiText *t, const WCHAR *wpath, DWRITE_FONT_WEIGHT weight, FaceSlot *out) {
    if (!t || !t->factory || !wpath || wpath[0] == 0) return false;
    IDWriteFontFile *ffile = NULL;
    HRESULT hr = t->factory->lpVtbl->CreateFontFileReference(t->factory, wpath, NULL, &ffile);
    if (FAILED(hr) || !ffile) return false;

    IDWriteFontSetBuilder *b0 = NULL;
    hr = t->factory->lpVtbl->CreateFontSetBuilder(t->factory, &b0);
    if (FAILED(hr) || !b0) { DW_RELEASE(ffile); return false; }

    IDWriteFontSetBuilder1 *b1 = NULL;
    hr = b0->lpVtbl->QueryInterface(b0, &UI_IID_IDWriteFontSetBuilder1, (void **)&b1);
    DW_RELEASE(b0);
    if (FAILED(hr) || !b1) { DW_RELEASE(ffile); return false; }

    hr = b1->lpVtbl->AddFontFile(b1, ffile);
    DW_RELEASE(ffile);
    if (FAILED(hr)) { DW_RELEASE(b1); return false; }

    IDWriteFontSet *fset = NULL;
    hr = b1->lpVtbl->CreateFontSet(b1, &fset);
    DW_RELEASE(b1);
    if (FAILED(hr) || !fset) return false;

    IDWriteFontCollection1 *col1 = NULL;
    hr = t->factory->lpVtbl->CreateFontCollectionFromFontSet(t->factory, fset, &col1);
    DW_RELEASE(fset);
    if (FAILED(hr) || !col1) return false;

    IDWriteFontCollection *col = (IDWriteFontCollection *)col1;
    UINT32 fcount = col->lpVtbl->GetFontFamilyCount(col);
    if (fcount == 0u) { DW_RELEASE(col); return false; }

    IDWriteFontFamily *ff = NULL;
    hr = col->lpVtbl->GetFontFamily(col, 0u, &ff);
    if (FAILED(hr) || !ff) { DW_RELEASE(col); return false; }

    WCHAR fam_name[FAMILY_CAP];
    extract_family_name(ff, fam_name, FAMILY_CAP);

    IDWriteFont *font = NULL;
    hr = ff->lpVtbl->GetFirstMatchingFont(ff, weight, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font);
    if (FAILED(hr) || !font) {
        hr = ff->lpVtbl->GetFont(ff, 0u, &font);
    }
    DW_RELEASE(ff);
    if (FAILED(hr) || !font) { DW_RELEASE(col); return false; }

    DWRITE_FONT_WEIGHT fweight = font->lpVtbl->GetWeight(font);
    DWRITE_FONT_STYLE fstyle = font->lpVtbl->GetStyle(font);
    IDWriteFontFace *face = NULL;
    hr = font->lpVtbl->CreateFontFace(font, &face);
    DW_RELEASE(font);
    if (FAILED(hr) || !face) { DW_RELEASE(col); return false; }

    memset(out, 0, sizeof(*out));
    memcpy(out->family, fam_name, sizeof(fam_name));
    out->weight = fweight;
    out->style = fstyle;
    out->collection = col; // Takes ownership of col1 ref.
    out->face = face;
    face->lpVtbl->GetMetrics(face, &out->metrics);
    out->face_id = intern_face(t, face, NULL);
    out->set = true;
    return true;
}

static bool init_default_slot(UiText *t, uint32_t slot, const WCHAR *primary, const WCHAR *alt, DWRITE_FONT_WEIGHT weight) {
    if (resolve_family_in_collection(t, t->sys_col, primary, weight, true, &t->slots[slot])) return true;
    if (alt && resolve_family_in_collection(t, t->sys_col, alt, weight, true, &t->slots[slot])) return true;
    return false;
}

// Prefer Windows 11's Segoe UI Variable Text (supports continuous wght=300..700 with
// identical vertical metrics to Segoe UI), falling back to Segoe UI then Arial on Windows 10.
static bool init_default_sans_slot(UiText *t, uint32_t slot, DWRITE_FONT_WEIGHT weight) {
    if (resolve_family_in_collection(t, t->sys_col, L"Segoe UI Variable Text", weight, true, &t->slots[slot])) {
        t->slots[slot].has_opsz = true;
        return true;
    }
    return init_default_slot(t, slot, L"Segoe UI", L"Arial", weight);
}

UiText *ui_text_create(float scale) {
    UiText *t = calloc(1, sizeof(UiText));
    if (!t) return NULL;
    t->atlas = calloc((size_t)UI_ATLAS_DIM * UI_ATLAS_DIM, 1u);
    t->scratch = calloc((size_t)GLYPH_MAX_PX * GLYPH_MAX_PX, 1u);
    t->sc_entries = calloc(SHAPE_CACHE_SLOTS, sizeof(ShapeCacheEntry));
    if (!t->atlas || !t->scratch || !t->sc_entries) {
        ui_text_destroy(t);
        return NULL;
    }
    if (!ensure_u16_scratch(t, 512u) || !ensure_shape_scratch(t, 256u, SHAPE_INIT_CAP)
        || !ensure_shaped_cap(t, SHAPE_INIT_CAP)) {
        ui_text_destroy(t);
        return NULL;
    }
    t->scale = (isfinite(scale) && scale >= 0.5f) ? scale : 1.0f;
    t->next_face_id = 1u;

    HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &UI_IID_IDWriteFactory3, (IUnknown **)&t->factory);
    if (FAILED(hr) || !t->factory) {
        fprintf(stderr, "ui text_win: DWriteCreateFactory(IDWriteFactory3) failed (0x%08lx)\n", (unsigned long)hr);
        ui_text_destroy(t);
        return NULL;
    }
    hr = t->factory->lpVtbl->GetSystemFontCollection(t->factory, &t->sys_col, FALSE);
    if (FAILED(hr) || !t->sys_col) {
        ui_text_destroy(t);
        return NULL;
    }
    hr = t->factory->lpVtbl->CreateTextAnalyzer(t->factory, &t->analyzer);
    if (FAILED(hr) || !t->analyzer) {
        ui_text_destroy(t);
        return NULL;
    }
    hr = t->factory->lpVtbl->GetSystemFontFallback(t->factory, &t->fallback);
    if (FAILED(hr) || !t->fallback) {
        ui_text_destroy(t);
        return NULL;
    }

    // Default system faces: Segoe UI Variable Text (fallback Segoe UI) + Cascadia Mono / Consolas.
    static const DWRITE_FONT_WEIGHT sans_w[4] = {
        DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_WEIGHT_MEDIUM,
        DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_WEIGHT_BOLD
    };
    for (uint32_t w = 0u; w < 4u; w++) {
        init_default_sans_slot(t, w, sans_w[w]);
    }
    init_default_slot(t, UI_FACE_MONO, L"Cascadia Mono", L"Consolas", DWRITE_FONT_WEIGHT_REGULAR);
    init_default_sans_slot(t, UI_FACE_LIGHT, DWRITE_FONT_WEIGHT_LIGHT);
    init_default_slot(t, UI_FACE_TABULAR_MONO, L"Cascadia Mono", L"Consolas", DWRITE_FONT_WEIGHT_REGULAR);
    init_default_slot(t, UI_FACE_ICON, L"Segoe Fluent Icons", L"Segoe MDL2 Assets", DWRITE_FONT_WEIGHT_REGULAR);

    if (!t->slots[0].set) {
        // Ultimate fallback: first family in system font collection.
        UINT32 n = t->sys_col->lpVtbl->GetFontFamilyCount(t->sys_col);
        if (n > 0u) {
            IDWriteFontFamily *ff = NULL;
            if (SUCCEEDED(t->sys_col->lpVtbl->GetFontFamily(t->sys_col, 0u, &ff)) && ff) {
                extract_family_name(ff, t->slots[0].family, FAMILY_CAP);
                IDWriteFont *f = NULL;
                if (SUCCEEDED(ff->lpVtbl->GetFirstMatchingFont(ff, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &f)) && f) {
                    IDWriteFontFace *face = NULL;
                    if (SUCCEEDED(f->lpVtbl->CreateFontFace(f, &face)) && face) {
                        t->slots[0].face = face;
                        t->slots[0].weight = DWRITE_FONT_WEIGHT_REGULAR;
                        face->lpVtbl->GetMetrics(face, &t->slots[0].metrics);
                        t->slots[0].face_id = intern_face(t, face, NULL);
                        t->slots[0].set = true;
                    }
                    DW_RELEASE(f);
                }
                DW_RELEASE(ff);
            }
        }
    }
    if (!t->slots[0].set) {
        fprintf(stderr, "ui text_win: no system font face found\n");
        ui_text_destroy(t);
        return NULL;
    }
    forget_glyphs(t);
    return t;
}

void ui_text_destroy(UiText *t) {
    if (!t) return;
    for (uint32_t i = 0u; i < UI_FACE_SLOTS; i++) {
        if (t->slots[i].set) drop_slot(&t->slots[i]);
    }
    clear_face_cache(t);
    DW_RELEASE(t->fallback);
    DW_RELEASE(t->analyzer);
    DW_RELEASE(t->sys_col);
    DW_RELEASE(t->factory);
    free(t->sc_text);
    free(t->sc_glyphs);
    free(t->sc_entries);
    free(t->sh_glyph_cl);
    free(t->sh_offs);
    free(t->sh_advs);
    free(t->sh_gprops);
    free(t->sh_gids);
    free(t->sh_tprops);
    free(t->sh_cmap);
    free(t->u16_buf);
    free(t->shaped);
    free(t->scratch_rgb);
    free(t->scratch);
    free(t->atlas_rgba);
    free(t->atlas);
    free(t);
}

void ui_text_set_scale(UiText *t, float scale) {
    if (!t || !isfinite(scale) || scale < 0.5f || scale == t->scale) return;
    t->scale = scale;
    t->atlas_full = true;
}

void ui_text_begin_frame(UiText *t) {
    if (t && t->atlas_full) forget_glyphs(t);
}

static bool utf8_to_utf16_buf(const uint8_t *s, uint64_t len, WCHAR *out, uint32_t out_cap, uint32_t *out_len) {
    if (len == 0u) {
        if (out_cap > 0u) out[0] = 0;
        if (out_len) *out_len = 0u;
        return true;
    }
    if (!s || len > 0x7FFFFFFFu || out_cap < 2u) return false;
    int need = MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)len, out, (int)(out_cap - 1u));
    if (need <= 0) return false;
    out[need] = 0;
    if (out_len) *out_len = (uint32_t)need;
    return true;
}

static bool spec_is_file_path(const uint8_t *spec, uint64_t len) {
    if (memchr(spec, '/', (size_t)len) != NULL || memchr(spec, '\\', (size_t)len) != NULL) return true;
    if (len >= 2u && spec[1] == ':') return true;
    if (len >= 4u) {
        const uint8_t *ext = spec + len - 4u;
        if ((ext[0] == '.') &&
            ((ext[1] == 't' || ext[1] == 'T') && (ext[2] == 't' || ext[2] == 'T') && (ext[3] == 'f' || ext[3] == 'F' || ext[3] == 'c' || ext[3] == 'C'))) {
            return true;
        }
        if ((ext[0] == '.') &&
            ((ext[1] == 'o' || ext[1] == 'O') && (ext[2] == 't' || ext[2] == 'T') && (ext[3] == 'f' || ext[3] == 'F'))) {
            return true;
        }
    }
    return false;
}

bool ui_text_has_icon_face(const UiText *t) {
    return t != NULL && t->slots[UI_FACE_ICON].set;
}

bool ui_text_has_icon_glyph(const UiText *t, uint32_t codepoint) {
    if (!t || !t->slots[UI_FACE_ICON].set || !t->slots[UI_FACE_ICON].face) return false;
    UINT32 cp = (UINT32)codepoint;
    UINT16 gid = 0u;
    IDWriteFontFace *face = t->slots[UI_FACE_ICON].face;
    return SUCCEEDED(face->lpVtbl->GetGlyphIndices(face, &cp, 1u, &gid)) && gid != 0u;
}

uint32_t ui_text_face_style(const UiText *t, uint32_t face) {
    if (!t || face >= UI_FACE_SLOTS || !t->slots[face].set) return UINT32_MAX;
    return (uint32_t)t->slots[face].style;
}

bool ui_text_register_face(UiText *t, uint32_t face, const uint8_t *spec, uint64_t spec_len, uint32_t weight) {
    if (!t || face < UI_FACE_USER || face >= UI_FACE_SLOTS || !spec || spec_len == 0u || spec_len >= PATH_CAP) return false;
    if (memchr(spec, 0, (size_t)spec_len) != NULL) return false;
    WCHAR wspec[PATH_CAP];
    uint32_t wlen = 0u;
    if (!utf8_to_utf16_buf(spec, spec_len, wspec, PATH_CAP, &wlen) || wlen == 0u) return false;

    DWRITE_FONT_WEIGHT dw_w = (weight == UI_FACE_LIGHT)
        ? DWRITE_FONT_WEIGHT_LIGHT
        : map_weight(weight > 3u ? 3u : weight);
    FaceSlot found;
    memset(&found, 0, sizeof(found));
    bool ok = false;
    if (spec_is_file_path(spec, spec_len)) {
        ok = resolve_font_file(t, wspec, dw_w, &found);
    } else {
        ok = resolve_family_in_collection(t, t->sys_col, wspec, dw_w, true, &found);
        if (!ok) {
            ok = resolve_postscript_in_collection(t, t->sys_col, wspec, &found);
        }
    }
    if (t->slots[face].set) drop_slot(&t->slots[face]);
    t->slot_rev[face]++;
    t->atlas_full = true;
    if (ok) t->slots[face] = found;
    return ok;
}

// -----------------------------------------------------------------------------
// DirectWrite Grayscale 1x1 R8 glyph rasterization (4 horizontal subbins)
// -----------------------------------------------------------------------------
static bool ensure_ct_atlas(UiText *t) {
    if (!t) return false;
    if (t->atlas_rgba && t->scratch_rgb) return true;
    size_t atlas_bytes = (size_t)UI_ATLAS_DIM * UI_ATLAS_DIM * 4u;
    size_t scratch_bytes = (size_t)GLYPH_MAX_PX * GLYPH_MAX_PX * 3u;
    uint8_t *rgba = t->atlas_rgba ? t->atlas_rgba : calloc(atlas_bytes, 1u);
    uint8_t *scr = t->scratch_rgb ? t->scratch_rgb : malloc(scratch_bytes);
    if (!rgba || !scr) {
        if (!t->atlas_rgba) free(rgba);
        if (!t->scratch_rgb) free(scr);
        return false;
    }
    bool fresh = (t->atlas_rgba == NULL);
    t->atlas_rgba = rgba;
    t->scratch_rgb = scr;
    if (fresh) {
        // Backfill any already-cached grayscale-only (icon/PUA) rows as neutral R == G == B.
        if (t->shelf_x > 1u || t->shelf_y > 1u || t->shelf_h > 0u) {
            uint32_t used_y = t->shelf_y + t->shelf_h;
            if (used_y > UI_ATLAS_DIM) used_y = UI_ATLAS_DIM;
            size_t npx = (size_t)used_y * UI_ATLAS_DIM;
            for (size_t i = 0u; i < npx; i++) {
                uint8_t v = t->atlas[i];
                if (v != 0u) {
                    rgba[i * 4u + 0u] = v;
                    rgba[i * 4u + 1u] = v;
                    rgba[i * 4u + 2u] = v;
                    rgba[i * 4u + 3u] = 255u;
                }
            }
        }
        t->ct_dirty_y0 = 0u;
        t->ct_dirty_y1 = UI_ATLAS_DIM;
    }
    return true;
}

static const GlyphEntry *raster_glyph(
    UiText *t, IDWriteFontFace *face, uint16_t face_id,
    uint32_t em_q4, uint16_t gid, uint32_t subbin, bool is_icon
) {
    if (!t || !face || face_id == 0u) return NULL;
    // Key layout (64 bits): icon (1, bit 50) | face_id (16) | em_q4 (16) | gid (16) | subbin (2).
    uint64_t key = ((uint64_t)(is_icon ? 1u : 0u) << 50) | ((uint64_t)face_id << 34) |
                   ((uint64_t)(em_q4 & 0xFFFFu) << 18) |
                   ((uint64_t)gid << 2) | (uint64_t)(subbin & 3u);
    uint32_t home = (uint32_t)((key * 0x9E3779B97F4A7C15uLL) >> (64u - GLYPH_BITS));
    uint32_t ix = GLYPH_CAP;
    for (uint32_t probe = 0u; probe < 64u; probe++) {
        uint32_t i = (home + probe) & (GLYPH_CAP - 1u);
        if (!t->glyphs[i].used) { ix = i; break; }
        if (t->glyphs[i].key == key) return &t->glyphs[i];
    }
    if (ix == GLYPH_CAP) {
        t->atlas_full = true;
        return NULL;
    }
    GlyphEntry *e = &t->glyphs[ix];

    float em_px = (float)em_q4 * 0.25f;
    UINT16 indices[1] = { gid };
    FLOAT advances[1] = { 0.0f };
    DWRITE_GLYPH_OFFSET offsets[1] = { { 0.0f, 0.0f } };
    DWRITE_GLYPH_RUN gr = {
        .fontFace = face,
        .fontEmSize = em_px, // 1:1 logical pixel sizing, pixelsPerDip = 1.0f (NEVER * 96/72)
        .glyphCount = 1u,
        .glyphIndices = indices,
        .glyphAdvances = advances,
        .glyphOffsets = offsets,
        .isSideways = FALSE,
        .bidiLevel = 0u,
    };

    IDWriteGlyphRunAnalysis *analysis = NULL;
    HRESULT hr = t->factory->lpVtbl->CreateGlyphRunAnalysis(
        t->factory,
        &gr,
        NULL,
        DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC,
        DWRITE_MEASURING_MODE_NATURAL,
        DWRITE_GRID_FIT_MODE_ENABLED,
        DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE,
        (FLOAT)(subbin & 3u) * 0.25f,
        0.0f,
        &analysis
    );
    if (FAILED(hr) || !analysis) {
        *e = (GlyphEntry){ .key = key, .used = true };
        return e;
    }

    RECT bounds = { 0, 0, 0, 0 };
    hr = analysis->lpVtbl->GetAlphaTextureBounds(analysis, DWRITE_TEXTURE_ALIASED_1x1, &bounds);
    int32_t bw = bounds.right - bounds.left;
    int32_t bh = bounds.bottom - bounds.top;
    if (FAILED(hr) || bw <= 0 || bh <= 0 || (uint32_t)bw > GLYPH_MAX_PX || (uint32_t)bh > GLYPH_MAX_PX) {
        DW_RELEASE(analysis);
        *e = (GlyphEntry){ .key = key, .used = true };
        return e;
    }
    uint32_t gw = (uint32_t)bw;
    uint32_t gh = (uint32_t)bh;
    hr = analysis->lpVtbl->CreateAlphaTexture(analysis, DWRITE_TEXTURE_ALIASED_1x1, &bounds, t->scratch, gw * gh);
    DW_RELEASE(analysis);
    if (FAILED(hr)) {
        *e = (GlyphEntry){ .key = key, .used = true };
        return e;
    }

    // Optional companion ClearType 3x1 RGB bitmap (NATURAL_SYMMETRIC matches GetGlyphPlacements).
    // Icon, PUA, symbol, and emoji glyphs stay strictly grayscale (neutral R == G == B).
    RECT ct_bounds = bounds;
    uint32_t cw = 0u, ch = 0u;
    bool has_ct = false;
    if (t->cleartype && !is_icon) {
        IDWriteGlyphRunAnalysis *ct_analysis = NULL;
        HRESULT hr_ct = t->factory->lpVtbl->CreateGlyphRunAnalysis(
            t->factory,
            &gr,
            NULL,
            DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC,
            DWRITE_MEASURING_MODE_NATURAL,
            DWRITE_GRID_FIT_MODE_ENABLED,
            DWRITE_TEXT_ANTIALIAS_MODE_CLEARTYPE,
            (FLOAT)(subbin & 3u) * 0.25f,
            0.0f,
            &ct_analysis
        );
        if (SUCCEEDED(hr_ct) && ct_analysis) {
            RECT cb = { 0, 0, 0, 0 };
            hr_ct = ct_analysis->lpVtbl->GetAlphaTextureBounds(ct_analysis, DWRITE_TEXTURE_CLEARTYPE_3x1, &cb);
            int32_t cbw = cb.right - cb.left;
            int32_t cbh = cb.bottom - cb.top;
            if (SUCCEEDED(hr_ct) && cbw > 0 && cbh > 0 &&
                (uint32_t)cbw <= GLYPH_MAX_PX && (uint32_t)cbh <= GLYPH_MAX_PX &&
                ensure_ct_atlas(t)) {
                cw = (uint32_t)cbw;
                ch = (uint32_t)cbh;
                hr_ct = ct_analysis->lpVtbl->CreateAlphaTexture(
                    ct_analysis, DWRITE_TEXTURE_CLEARTYPE_3x1, &cb, t->scratch_rgb, cw * ch * 3u
                );
                if (SUCCEEDED(hr_ct)) {
                    ct_bounds = cb;
                    has_ct = true;
                }
            }
        }
        DW_RELEASE(ct_analysis);
    }

    // Union bounding box of grayscale and ClearType bounds so horizontal subpixel filter
    // fringes are never clipped and both atlases share the exact same (x, y, w, h, bx, by).
    int32_t u_left = bounds.left, u_top = bounds.top, u_right = bounds.right, u_bottom = bounds.bottom;
    if (has_ct) {
        int32_t nl = ct_bounds.left < u_left ? ct_bounds.left : u_left;
        int32_t nt = ct_bounds.top < u_top ? ct_bounds.top : u_top;
        int32_t nr = ct_bounds.right > u_right ? ct_bounds.right : u_right;
        int32_t nb = ct_bounds.bottom > u_bottom ? ct_bounds.bottom : u_bottom;
        if (nr - nl > 0 && nb - nt > 0 &&
            (uint32_t)(nr - nl) <= GLYPH_MAX_PX && (uint32_t)(nb - nt) <= GLYPH_MAX_PX) {
            u_left = nl; u_top = nt; u_right = nr; u_bottom = nb;
        } else {
            // Keep the valid grayscale glyph when the expanded union exceeds GLYPH_MAX_PX.
            has_ct = false;
        }
    }
    uint32_t uw = (uint32_t)(u_right - u_left);
    uint32_t uh = (uint32_t)(u_bottom - u_top);

    if (t->shelf_x + uw + 1u >= UI_ATLAS_DIM) {
        t->shelf_x = 1u;
        t->shelf_y += t->shelf_h + 1u;
        t->shelf_h = 0u;
    }
    if (t->shelf_y + uh + 1u >= UI_ATLAS_DIM) {
        t->atlas_full = true;
        return NULL;
    }
    uint32_t ax = t->shelf_x, ay = t->shelf_y;
    uint32_t dx_g = (uint32_t)(bounds.left - u_left);
    uint32_t dy_g = (uint32_t)(bounds.top - u_top);
    for (uint32_t r = 0u; r < uh; r++) {
        uint8_t *dst_g = t->atlas + (size_t)(ay + r) * UI_ATLAS_DIM + ax;
        if (uw != gw || uh != gh) memset(dst_g, 0, uw);
        if (r >= dy_g && r - dy_g < gh) {
            memcpy(dst_g + dx_g, t->scratch + (size_t)(r - dy_g) * gw, gw);
        }
    }
    if (t->atlas_rgba) {
        for (uint32_t r = 0u; r < uh; r++) {
            uint8_t *dst_c = t->atlas_rgba + ((size_t)(ay + r) * UI_ATLAS_DIM + ax) * 4u;
            memset(dst_c, 0, (size_t)uw * 4u);
        }
        if (has_ct) {
            uint32_t dx_c = (uint32_t)(ct_bounds.left - u_left);
            uint32_t dy_c = (uint32_t)(ct_bounds.top - u_top);
            for (uint32_t r = 0u; r < ch; r++) {
                const uint8_t *src_c = t->scratch_rgb + (size_t)r * cw * 3u;
                uint8_t *dst_c = t->atlas_rgba + ((size_t)(ay + dy_c + r) * UI_ATLAS_DIM + (ax + dx_c)) * 4u;
                for (uint32_t c = 0u; c < cw; c++) {
                    dst_c[c * 4u + 0u] = src_c[c * 3u + 0u];
                    dst_c[c * 4u + 1u] = src_c[c * 3u + 1u];
                    dst_c[c * 4u + 2u] = src_c[c * 3u + 2u];
                    dst_c[c * 4u + 3u] = 255u;
                }
            }
        } else {
            for (uint32_t r = 0u; r < gh; r++) {
                const uint8_t *src_g = t->scratch + (size_t)r * gw;
                uint8_t *dst_c = t->atlas_rgba + ((size_t)(ay + dy_g + r) * UI_ATLAS_DIM + (ax + dx_g)) * 4u;
                for (uint32_t c = 0u; c < gw; c++) {
                    uint8_t cov = src_g[c];
                    dst_c[c * 4u + 0u] = cov;
                    dst_c[c * 4u + 1u] = cov;
                    dst_c[c * 4u + 2u] = cov;
                    dst_c[c * 4u + 3u] = 255u;
                }
            }
        }
        if (ay < t->ct_dirty_y0) t->ct_dirty_y0 = ay;
        if (ay + uh > t->ct_dirty_y1) t->ct_dirty_y1 = ay + uh;
    }
    t->shelf_x += uw + 1u;
    if (uh > t->shelf_h) t->shelf_h = uh;
    if (ay < t->dirty_y0) t->dirty_y0 = ay;
    if (ay + uh > t->dirty_y1) t->dirty_y1 = ay + uh;
    *e = (GlyphEntry){
        .key = key,
        .x = (uint16_t)ax,
        .y = (uint16_t)ay,
        .w = (uint16_t)uw,
        .h = (uint16_t)uh,
        .bx = (int16_t)u_left,
        .by = (int16_t)(-u_top), // Y-down bounds.top -> Y-up bitmap_top bearing
        .used = true,
        .has_ct = has_ct,
    };
    return e;
}

// -----------------------------------------------------------------------------
// UTF-16 shaping via IDWriteFontFallback::MapCharacters + IDWriteTextAnalyzer
// -----------------------------------------------------------------------------
// PUA icon-font, misc symbol/dingbat, and emoji code points stay grayscale to avoid color fringes.
static bool cp_is_pua_icon(const WCHAR *wstr, uint32_t i, uint32_t wlen) {
    if (!wstr || i >= wlen) return false;
    uint32_t u = (uint32_t)wstr[i];
    if ((u >= 0xE000u && u <= 0xF8FFu) || (u >= 0x2600u && u <= 0x27BFu)) return true;
    if (u >= 0xD800u && u <= 0xDBFFu && i + 1u < wlen) {
        uint32_t lo = (uint32_t)wstr[i + 1u];
        if (lo >= 0xDC00u && lo <= 0xDFFFu) {
            uint32_t cp = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
            if ((cp >= 0x1F000u && cp <= 0x1FAFFu) || cp >= 0xF0000u) return true;
        }
    }
    return false;
}

static uint32_t quantize_em_q4(float em_px) {
    float q4 = roundf(em_px * 4.0f);
    if (q4 < 24.0f) q4 = 24.0f;
    if (q4 > 65535.0f) q4 = 65535.0f;
    return (uint32_t)q4;
}

static uint32_t pick_shape_chunk_len(const WCHAR *wstr, uint32_t start, uint32_t rem) {
    if (rem <= SHAPE_CHUNK_U16) return rem;
    uint32_t clen = SHAPE_CHUNK_U16;
    // Prefer breaking right after a space so word-internal kerning/ligatures stay intact.
    for (uint32_t back = 0u; back < 128u && clen > back + 1u; back++) {
        if (wstr[start + clen - 1u - back] == L' ') {
            return clen - back;
        }
    }
    // Never split a UTF-16 surrogate pair.
    WCHAR tail = wstr[start + clen - 1u];
    if (tail >= 0xD800u && tail <= 0xDBFFu && clen > 1u) clen--;
    return clen;
}

static uint32_t shape_utf16(
    UiText *t, const FaceSlot *slot, IDWriteFontFace *primary_face,
    const WCHAR *wstr, uint32_t wlen, float base_em_px, bool intern_faces,
    float *out_width_px, bool *out_all_interned, bool *out_complete
) {
    *out_width_px = 0.0f;
    if (out_all_interned) *out_all_interned = true;
    if (out_complete) *out_complete = false;
    if (!t || !slot || !slot->face || !wstr || wlen == 0u) return 0u;
    if (!primary_face) primary_face = slot->face;
    bool keep_primary = slot->axis_weight || (primary_face != slot->face);

    CTextSource src = { .iface = { &g_src_vtbl }, .text = wstr, .len = wlen, .locale = L"" };
    IDWriteFontCollection *base_col = slot->collection ? slot->collection : t->sys_col;
    const WCHAR *base_family = slot->family[0] ? slot->family : NULL;
    bool base_is_symbol = family_is_symbol_or_icon(base_family);

    uint32_t out_n = 0u;
    float total_w = 0.0f;
    bool all_interned = true;
    bool complete = true;
    bool oom = false;

    uint32_t pos = 0u;
    while (pos < wlen && out_n < SHAPE_MAX && !oom) {
        UINT32 mapped_len = 0u;
        IDWriteFont *mapped_font = NULL;
        FLOAT mapped_scale = 1.0f;
        IDWriteFontFace *run_face = NULL;
        bool release_run_face = false;
        bool run_is_symbol = base_is_symbol;

        if (base_family != NULL) {
            HRESULT hr = t->fallback->lpVtbl->MapCharacters(
                t->fallback, &src.iface, pos, wlen - pos,
                base_col, base_family, slot->weight,
                slot->style, DWRITE_FONT_STRETCH_NORMAL,
                &mapped_len, &mapped_font, &mapped_scale
            );
            if (SUCCEEDED(hr) && mapped_len > 0u) {
                if (mapped_font) {
                    if (keep_primary
                        && mapped_font->lpVtbl->GetStyle(mapped_font) == slot->style
                        && font_matches_family(mapped_font, base_family)) {
                        // MapCharacters returns discrete named-instance IDWriteFont entries
                        // (e.g. 500 -> 600, opsz 10.5); keep the variable-axis face for base-family runs.
                        run_face = primary_face;
                        mapped_scale = 1.0f;
                    } else if (SUCCEEDED(mapped_font->lpVtbl->CreateFontFace(mapped_font, &run_face)) && run_face) {
                        release_run_face = true;
                        run_is_symbol = font_is_symbol_or_icon(mapped_font);
                    }
                    DW_RELEASE(mapped_font);
                }
            } else {
                mapped_len = wlen - pos;
                mapped_scale = 1.0f;
            }
        } else {
            mapped_len = wlen - pos;
            mapped_scale = 1.0f;
        }

        if (!run_face) {
            run_face = primary_face;
            run_is_symbol = base_is_symbol;
            mapped_scale = 1.0f;
            if (mapped_len == 0u) mapped_len = wlen - pos;
        }

        uint16_t run_face_id = intern_faces ? intern_face(t, run_face, NULL) : 0u;
        if (intern_faces && run_face_id == 0u) all_interned = false;
        float run_em = base_em_px * (isfinite(mapped_scale) && mapped_scale > 0.1f ? mapped_scale : 1.0f);
        uint32_t run_em_q4 = quantize_em_q4(run_em);
        float run_em_quant = (float)run_em_q4 * 0.25f;

        // Analyze and shape scripts inside [pos, pos + mapped_len), chunking on SCRIPT_CAP overflow.
        if (mapped_len > wlen - pos) mapped_len = wlen - pos;
        uint32_t seg_pos = pos;
        uint32_t seg_end = pos + mapped_len;
        while (seg_pos < seg_end && out_n < SHAPE_MAX && !oom) {
            CTextSink sink;
            memset(&sink, 0, sizeof(sink));
            sink.iface.lpVtbl = &g_sink_vtbl;
            HRESULT hr_sa = t->analyzer->lpVtbl->AnalyzeScript(t->analyzer, &src.iface, seg_pos, seg_end - seg_pos, &sink.iface);
            uint32_t covered = seg_end;
            if (sink.overflow && sink.count > 0u) {
                uint32_t cur = seg_pos;
                bool contiguous = true;
                for (uint32_t ri = 0u; ri < sink.count; ri++) {
                    if (sink.runs[ri].start != cur || sink.runs[ri].len == 0u || sink.runs[ri].len > seg_end - cur) {
                        contiguous = false;
                        break;
                    }
                    cur += sink.runs[ri].len;
                }
                if (contiguous && cur > seg_pos) {
                    covered = cur;
                } else {
                    sink.count = 1u;
                    sink.runs[0] = (ScriptRun){ .start = seg_pos, .len = seg_end - seg_pos, .sa = { 0u, DWRITE_SCRIPT_SHAPES_DEFAULT } };
                }
            } else if (FAILED(hr_sa) || sink.overflow || sink.count == 0u) {
                sink.count = 1u;
                sink.runs[0] = (ScriptRun){ .start = seg_pos, .len = seg_end - seg_pos, .sa = { 0u, DWRITE_SCRIPT_SHAPES_DEFAULT } };
            }

            for (uint32_t si = 0u; si < sink.count; si++) {
                if (out_n >= SHAPE_MAX || oom) { complete = false; break; }
                uint32_t run_start = sink.runs[si].start;
                uint32_t run_len = sink.runs[si].len;
                if (run_len == 0u || run_start >= wlen) continue;
                if (run_len > wlen - run_start) run_len = wlen - run_start;

                uint32_t run_off = 0u;
                while (run_off < run_len) {
                    if (out_n >= SHAPE_MAX || oom) { complete = false; break; }
                    uint32_t rstart = run_start + run_off;
                    uint32_t rlen = pick_shape_chunk_len(wstr, rstart, run_len - run_off);
                    run_off += rlen;

                    uint32_t max_g = (rlen * 3u) / 2u + 16u;
                    if (max_g > SHAPE_CALL_GLYPH_MAX) max_g = SHAPE_CALL_GLYPH_MAX;

                    UINT32 actual = 0u;
                    HRESULT hrg = E_OUTOFMEMORY;
                    for (;;) {
                        if (!ensure_shape_scratch(t, rlen, max_g)) {
                            complete = false;
                            all_interned = false;
                            oom = true;
                            break;
                        }
                        actual = 0u;
                        hrg = t->analyzer->lpVtbl->GetGlyphs(
                            t->analyzer, wstr + rstart, rlen, run_face, FALSE, FALSE,
                            &sink.runs[si].sa, L"", NULL, NULL, NULL, 0u,
                            max_g, t->sh_cmap, t->sh_tprops, t->sh_gids, t->sh_gprops, &actual
                        );
                        if (hrg == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) && max_g < SHAPE_CALL_GLYPH_MAX) {
                            max_g = (max_g > SHAPE_CALL_GLYPH_MAX / 2u) ? SHAPE_CALL_GLYPH_MAX : (max_g * 2u);
                            continue;
                        }
                        break;
                    }
                    if (oom) break;
                    if (FAILED(hrg)) { complete = false; continue; }
                    if (actual == 0u) continue;

                    HRESULT hrp = t->analyzer->lpVtbl->GetGlyphPlacements(
                        t->analyzer, wstr + rstart, t->sh_cmap, t->sh_tprops, rlen,
                        t->sh_gids, t->sh_gprops, actual, run_face, run_em_quant,
                        FALSE, FALSE, &sink.runs[si].sa, L"", NULL, NULL, 0u,
                        t->sh_advs, t->sh_offs
                    );
                    if (FAILED(hrp)) { complete = false; continue; }

                    uint32_t ng = actual;
                    if (ng > SHAPE_MAX - out_n) {
                        ng = SHAPE_MAX - out_n;
                        complete = false;
                    }
                    if (!ensure_shaped_cap(t, out_n + ng)) {
                        ng = t->shaped_cap > out_n ? (t->shaped_cap - out_n) : 0u;
                        complete = false;
                        all_interned = false;
                        oom = true;
                    }
                    if (ng == 0u) break;

                    uint32_t *glyph_cl = t->sh_glyph_cl;
                    memset(glyph_cl, 0xFF, (size_t)ng * sizeof(glyph_cl[0]));
                    for (uint32_t ci = 0u; ci < rlen; ci++) {
                        uint32_t gi = t->sh_cmap[ci];
                        if (gi < ng && glyph_cl[gi] == UINT32_MAX) {
                            glyph_cl[gi] = rstart + ci;
                        }
                    }
                    // Carry forward the cluster start for trailing glyphs in multi-glyph
                    // clusters (for example, decomposed base + combining mark).
                    uint32_t prev_cl = rstart;
                    for (uint32_t gi = 0u; gi < ng; gi++) {
                        uint32_t cl = glyph_cl[gi] != UINT32_MAX ? glyph_cl[gi] : prev_cl;
                        prev_cl = cl;
                        uint32_t cl_tagged = (cl & ~UI_CLUSTER_FLAGS)
                            | (wstr[cl] == L' ' ? UI_CLUSTER_SPACE : 0u)
                            | ((run_is_symbol || cp_is_pua_icon(wstr, cl, wlen)) ? UI_CLUSTER_ICON : 0u);
                        t->shaped[out_n++] = (ShapedGlyph){
                            .face = run_face,
                            .face_id = run_face_id,
                            .gid = t->sh_gids[gi],
                            .em_q4 = run_em_q4,
                            .u16_cluster = cl_tagged,
                            .adv = t->sh_advs[gi],
                            .dx = t->sh_offs[gi].advanceOffset,
                            .dy = t->sh_offs[gi].ascenderOffset,
                        };
                        total_w += t->sh_advs[gi];
                    }
                }
            }
            seg_pos = covered;
        }
        if (seg_pos < seg_end) complete = false;

        if (release_run_face) {
            // face_cache holds an AddRef when interned, so release our temporary local ref.
            DW_RELEASE(run_face);
        }
        pos += mapped_len;
    }
    if (pos < wlen) complete = false;

    *out_width_px = total_w;
    if (out_all_interned) *out_all_interned = all_interned;
    if (out_complete) *out_complete = complete;
    return out_n;
}

static uint32_t shape_cache_home(
    uint32_t face_slot, uint32_t slot_rev, uint32_t em_q4, uint32_t opsz_bucket, uint64_t utf8_hash
) {
    uint64_t k = utf8_hash;
    k ^= ((uint64_t)(opsz_bucket & 3u) << 56) ^ ((uint64_t)face_slot << 48)
       ^ ((uint64_t)slot_rev << 24) ^ (uint64_t)em_q4;
    k *= 0x9E3779B97F4A7C15uLL;
    return (uint32_t)(k >> (64u - SHAPE_CACHE_BITS));
}

static uint32_t shape_cached_opsz(
    UiText *t, uint32_t face_slot, const uint8_t *utf8, uint32_t utf8_len,
    float em_px, uint32_t opsz_bucket, const ShapedGlyph **out_glyphs, float *out_width_px
) {
    *out_glyphs = t ? t->shaped : NULL;
    *out_width_px = 0.0f;
    if (t) t->last_shape_complete = false;
    if (!t || !utf8 || utf8_len == 0u || face_slot >= UI_FACE_SLOTS || !t->slots[face_slot].set) {
        return 0u;
    }
    uint8_t bucket = (uint8_t)(opsz_bucket < UI_OPSZ_COUNT ? opsz_bucket : UI_OPSZ_TEXT);
    uint32_t rev = t->slot_rev[face_slot];
    uint32_t em_q4 = quantize_em_q4(em_px);
    uint64_t h = hash_utf8_bytes(utf8, utf8_len);
    uint32_t home = shape_cache_home(face_slot, rev, em_q4, bucket, h);

    uint32_t empty_ix = SHAPE_CACHE_SLOTS;
    for (uint32_t probe = 0u; probe < SHAPE_CACHE_PROBES; probe++) {
        uint32_t ix = (home + probe) & (SHAPE_CACHE_SLOTS - 1u);
        const ShapeCacheEntry *e = &t->sc_entries[ix];
        if (!e->used) {
            empty_ix = ix;
            break;
        }
        if (e->hash == h && e->face_slot == face_slot && e->slot_rev == rev
            && e->em_q4 == em_q4 && e->opsz_bucket == bucket && e->text_len == utf8_len
            && t->sc_text && memcmp(t->sc_text + e->text_off, utf8, utf8_len) == 0) {
            t->shape_cache_hits++;
            t->last_shape_complete = true;
            *out_glyphs = (e->glyph_count > 0u && t->sc_glyphs) ? (t->sc_glyphs + e->glyph_off) : NULL;
            *out_width_px = e->width_px;
            return e->glyph_count;
        }
    }

    // Cache miss: convert UTF-8 -> UTF-16 into reusable scratch and shape via DirectWrite.
    t->shape_cache_misses++;
    if (utf8_len == UINT32_MAX || !ensure_u16_scratch(t, utf8_len + 1u)) return 0u;
    uint32_t wlen = 0u;
    if (!utf8_to_utf16_buf(utf8, utf8_len, t->u16_buf, t->u16_cap, &wlen) || wlen == 0u) return 0u;

    IDWriteFontFace *primary_face = slot_face_for_bucket(&t->slots[face_slot], bucket);
    float tw = 0.0f;
    bool all_interned = false;
    bool complete = false;
    uint32_t n = shape_utf16(
        t, &t->slots[face_slot], primary_face, t->u16_buf, wlen, em_px, true,
        &tw, &all_interned, &complete
    );
    t->last_shape_complete = complete;
    *out_width_px = tw;
    *out_glyphs = t->shaped;

    if (all_interned && complete && n <= SHAPE_CACHE_GLYPH_CAP && utf8_len <= SHAPE_CACHE_TEXT_CAP) {
        if (empty_ix == SHAPE_CACHE_SLOTS
            || n > SHAPE_CACHE_GLYPH_CAP - t->sc_glyph_used
            || utf8_len > SHAPE_CACHE_TEXT_CAP - t->sc_text_used) {
            clear_shape_cache(t);
            empty_ix = home & (SHAPE_CACHE_SLOTS - 1u);
        }
        if (ensure_shape_cache_cap(t, t->sc_glyph_used + n, t->sc_text_used + utf8_len)) {
            uint32_t t_off = t->sc_text_used;
            uint32_t g_off = t->sc_glyph_used;
            memcpy(t->sc_text + t_off, utf8, utf8_len);
            if (n > 0u) memcpy(t->sc_glyphs + g_off, t->shaped, (size_t)n * sizeof(ShapedGlyph));
            t->sc_text_used += utf8_len;
            t->sc_glyph_used += n;
            t->sc_entries[empty_ix] = (ShapeCacheEntry){
                .hash = h,
                .face_slot = face_slot,
                .slot_rev = rev,
                .em_q4 = em_q4,
                .text_off = t_off,
                .text_len = utf8_len,
                .glyph_off = g_off,
                .glyph_count = n,
                .width_px = tw,
                .opsz_bucket = bucket,
                .used = true,
            };
            *out_glyphs = n > 0u ? (t->sc_glyphs + g_off) : NULL;
        }
    }
    return n;
}

// Entry point kept for emit_wrapped, where em_px = (size_milli / 64.0f) * t->scale;
// rounding back to 1/64 pt recovers the exact TextRun point size at fractional scales.
static uint32_t shape_cached(
    UiText *t, uint32_t face_slot, const uint8_t *utf8, uint32_t utf8_len,
    float em_px, const ShapedGlyph **out_glyphs, float *out_width_px
) {
    uint32_t bucket = UI_OPSZ_TEXT;
    if (t && face_slot < UI_FACE_SLOTS && t->slots[face_slot].set && t->scale > 0.0f) {
        float pt = roundf((em_px / t->scale) * 64.0f) / 64.0f;
        bucket = slot_opsz_bucket(&t->slots[face_slot], pt);
    }
    return shape_cached_opsz(t, face_slot, utf8, utf8_len, em_px, bucket, out_glyphs, out_width_px);
}

typedef struct EmitCtx {
    blood_f16x4 color;
    uint32_t    clip_ix;
    GlyphInst  *out;
    uint32_t    n;
    uint32_t    cap;
    float       shift_x, shift_y, loose, zoom, zoom_y;
    bool        is_icon;
} EmitCtx;

static void emit_glyph(
    UiText *t, EmitCtx *em, IDWriteFontFace *face, uint16_t face_id,
    uint32_t em_q4, uint16_t gid, float gx, float base_px, float dy, bool is_icon
) {
    if (em->n >= em->cap || !isfinite(gx) || !isfinite(base_px) || !isfinite(dy)) return;
    float fl = floorf(gx);
    uint32_t subbin = (uint32_t)floorf((gx - fl) * 4.0f) & 3u;
    const GlyphEntry *e = raster_glyph(t, face, face_id, em_q4, gid, subbin, is_icon);
    if (!e || e->w == 0u || e->h == 0u) return;
    float inv = 1.0f / (float)UI_ATLAS_DIM;
    uint32_t out_ix = em->n++;
    GlyphInst *g = &em->out[out_ix];
    float snap_y = roundf(base_px - dy);
    g->pos = (blood_f32x2){ fl + (float)e->bx, snap_y - (float)e->by };
    if (em->shift_x != 0.0f || em->shift_y != 0.0f || em->loose != 0.0f) {
        g->pos = (blood_f32x2){
            g->pos[0] + em->shift_x + em->loose * (gx - fl - 0.25f * (float)subbin),
            g->pos[1] + em->shift_y + em->loose * (base_px - dy - snap_y),
        };
    }
    if (em->zoom != 1.0f || em->zoom_y != 1.0f) {
        g->pos = (blood_f32x2){ g->pos[0] * em->zoom, g->pos[1] * em->zoom_y };
    }
    g->color = em->color;
    g->size = ui_f16x2(e->w * em->zoom, e->h * em->zoom_y);
    g->uv_pos = ui_f16x2((float)e->x * inv, (float)e->y * inv);
    g->uv_size = ui_f16x2((float)e->w * inv, (float)e->h * inv);
    g->clip_ix = em->clip_ix;
    if (t->ct_mask && out_ix < t->ct_mask_cap) {
        uint32_t word = out_ix >> 5u;
        uint32_t bit = 1u << (out_ix & 31u);
        bool ct_ok = t->cleartype && !is_icon && e->has_ct && em->zoom == 1.0f && em->zoom_y == 1.0f;
        if (ct_ok) t->ct_mask[word] |= bit;
        else t->ct_mask[word] &= ~bit;
    }
}

static void emit_range(UiText *t, EmitCtx *em, const ShapedGlyph *glyphs, uint32_t i0, uint32_t i1, float x_px, float base_px) {
    float pen = x_px;
    for (uint32_t i = i0; i < i1; i++) {
        const ShapedGlyph *g = &glyphs[i];
        bool is_icon = em->is_icon || ((g->u16_cluster & UI_CLUSTER_ICON) != 0u);
        emit_glyph(t, em, g->face, g->face_id, g->em_q4, g->gid, pen + g->dx, base_px, g->dy, is_icon);
        pen += g->adv;
    }
}

static void face_metrics_px(const DWRITE_FONT_METRICS *fm, float em_px, float *ascent_px, float *descent_px, float *line_px) {
    float du = fm->designUnitsPerEm > 0u ? (float)fm->designUnitsPerEm : 2048.0f;
    float k = em_px / du;
    *ascent_px = (float)fm->ascent * k;
    *descent_px = (float)fm->descent * k;
    float gap = (float)fm->lineGap * k;
    *line_px = fmaxf(*ascent_px + *descent_px + (gap > 0.0f ? gap : 0.0f), *ascent_px + *descent_px);
}

static float face_cap_px(const DWRITE_FONT_METRICS *fm, float em_px) {
    float du = fm->designUnitsPerEm > 0u ? (float)fm->designUnitsPerEm : 2048.0f;
    return (float)fm->capHeight * (em_px / du);
}

static void emit_line(UiText *t, EmitCtx *em, uint32_t fslot, const uint8_t *utf8, uint32_t utf8_len, float em_px, const TextRun *tr) {
    FaceSlot *slot = &t->slots[fslot];
    float sc = t->scale;
    float size_pt = (float)tr->size_milli / 64.0f;
    if (size_pt < 6.0f) size_pt = 6.0f;
    uint32_t bucket = slot_opsz_bucket(slot, size_pt);
    float box_x = tr->rect[0] * sc, box_w = tr->rect[2] * sc;
    float tw = 0.0f;
    const ShapedGlyph *glyphs = NULL;
    uint32_t n = shape_cached_opsz(t, fslot, utf8, utf8_len, em_px, bucket, &glyphs, &tw);
    uint32_t keep = n;
    UINT16 ell_gid = 0u;
    float ell_adv = 0.0f;
    IDWriteFontFace *ell_face = slot->face;
    if (tw > (tr->rect[2] + 1.0f) * sc && tr->rect[2] > 20.0f) {
        ell_face = slot_face_for_bucket(slot, bucket);
        UINT32 cp = 0x2026u;
        if (SUCCEEDED(ell_face->lpVtbl->GetGlyphIndices(ell_face, &cp, 1u, &ell_gid)) && ell_gid != 0u) {
            DWRITE_GLYPH_METRICS gm;
            memset(&gm, 0, sizeof(gm));
            if (SUCCEEDED(ell_face->lpVtbl->GetDesignGlyphMetrics(ell_face, &ell_gid, 1u, &gm, FALSE))) {
                float du = slot->metrics.designUnitsPerEm > 0u ? (float)slot->metrics.designUnitsPerEm : 2048.0f;
                ell_adv = (float)gm.advanceWidth * em_px / du;
            }
        }
        float w = 0.0f;
        keep = 0u;
        while (keep < n && w + glyphs[keep].adv <= box_w - ell_adv) w += glyphs[keep++].adv;
        tw = w + ell_adv;
    }
    float ox = box_x + ui_align_offset(tr->align, box_w, tw);
    float asc = 0.0f, desc = 0.0f, line = 0.0f;
    face_metrics_px(&slot->metrics, em_px, &asc, &desc, &line);
    float cap_px = (tr->align & UI_RUN_TRIM_CAP) != 0u ? face_cap_px(&slot->metrics, em_px) : 0.0f;
    float base = ui_single_line_baseline(tr, sc, asc, desc, line, cap_px);
    emit_range(t, em, glyphs, 0u, keep, ox, base);
    if (keep < n && ell_gid != 0u) {
        float pen = ox;
        for (uint32_t i = 0u; i < keep; i++) pen += glyphs[i].adv;
        uint16_t ell_fid = (ell_face == slot->face) ? slot->face_id : intern_face(t, ell_face, NULL);
        emit_glyph(t, em, ell_face, ell_fid, quantize_em_q4(em_px), ell_gid, pen, base, 0.0f, em->is_icon);
    }
}

// A run taller than 2.2 lines: each paragraph wrapped greedily at its spaces.
// Returns the number of lines visited; when em is NULL, counts lines without rasterizing.
static uint32_t emit_wrapped(
    UiText *t, EmitCtx *em, uint32_t fslot, const uint8_t *utf8, uint32_t utf8_len,
    float em_px, const TextRun *tr
) {
    const FaceSlot *slot = &t->slots[fslot];
    float sc = t->scale;
    float box_x = tr->rect[0] * sc, box_w = tr->rect[2] * sc;
    float top = tr->rect[1] * sc;
    float bottom = (tr->rect[1] + tr->rect[3]) * sc;
    double rel_bottom = (double)tr->rect[3] * (double)sc + 0.5;
    float asc = 0.0f, desc = 0.0f, line = 0.0f;
    face_metrics_px(&slot->metrics, em_px, &asc, &desc, &line);
    bool untrimmed = false;
    float pitch_pt = ui_run_line_pitch(tr, &untrimmed);
    bool explicit_pitch = pitch_pt > 0.0f;
    float pitch = explicit_pitch ? pitch_pt * sc : line;
    float nat_px = 0.0f, nat_base = 0.0f;
    ui_norm_line_metrics(asc, desc, line, &nat_px, &nat_base);
    float inset = untrimmed ? ui_line_inset(pitch, nat_px, nat_base) : 0.0f;
    float base0 = explicit_pitch
        ? (top + inset + nat_base)
        : (top + pitch - desc);
    float base = base0;
    uint32_t line_idx = 0u;
    uint32_t p0 = 0u;
    while (p0 <= utf8_len) {
        if (line_idx == UINT32_MAX || (em && em->n >= em->cap)) return line_idx;
        uint32_t p1 = p0;
        while (p1 < utf8_len && utf8[p1] != '\n') p1++;
        float pw = 0.0f;
        const ShapedGlyph *glyphs = NULL;
        uint32_t n = p1 > p0 ? shape_cached(t, fslot, utf8 + p0, p1 - p0, em_px, &glyphs, &pw) : 0u;
        uint32_t start = 0u;
        do {
            if (line_idx == UINT32_MAX || (em && em->n >= em->cap)) return line_idx;
            if (explicit_pitch) {
                double rel_end = untrimmed
                    ? ((double)line_idx + 1.0) * (double)pitch
                    : (double)line_idx * (double)pitch + (double)nat_px;
                if (!(rel_end <= rel_bottom)) return line_idx;
                base = base0 + (float)line_idx * pitch;
            } else if (base + desc > bottom + 0.5f) {
                return line_idx;
            }
            float w = 0.0f;
            uint32_t i = start, brk = UINT32_MAX;
            while (i < n) {
                float a = glyphs[i].adv;
                bool space = (glyphs[i].u16_cluster & UI_CLUSTER_SPACE) != 0u;
                if (w + a > box_w && i > start) {
                    // HostText.wrap consumes the first space if none in this run fit.
                    if (space && brk != i - 1u) brk = i;
                    break;
                }
                if (space) brk = i;
                w += a;
                i++;
            }
            uint32_t end = i, next = i;
            if (i < n && brk != UINT32_MAX && brk > start) { end = brk; next = brk + 1u; }
            if (em) {
                float ox = box_x;
                uint8_t al = tr->align & 0x03u;
                if (al == 1u || al == 2u) {
                    uint32_t trim_end = end;
                    while (trim_end > start &&
                           (glyphs[trim_end - 1u].u16_cluster & UI_CLUSTER_SPACE) != 0u) {
                        trim_end--;
                    }
                    float lw = 0.0f;
                    for (uint32_t k = start; k < trim_end; k++) lw += glyphs[k].adv;
                    ox += ui_align_offset(al, box_w, lw);
                }
                emit_range(t, em, glyphs, start, end, ox, base);
            }
            if (!explicit_pitch) base += pitch;
            line_idx++;
            start = next;
        } while (start < n);
        if (p1 >= utf8_len) break;
        p0 = p1 + 1u;
    }
    return line_idx;
}

static uint32_t text_shape_impl(
    UiText *t,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    bool overlay, bool filter_band, uint32_t want_band,
    GlyphInst *out, uint32_t start, uint32_t cap,
    ClipRect *clips, uint32_t *clip_count, uint32_t clip_cap, uint32_t frame_clips
);

uint32_t ui_text_shape(
    UiText *t,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    bool overlay,
    GlyphInst *out, uint32_t start, uint32_t cap,
    ClipRect *clips, uint32_t *clip_count, uint32_t clip_cap, uint32_t frame_clips
) {
    return text_shape_impl(
        t, runs, run_count, text_bytes, text_len, overlay, false, 0u,
        out, start, cap, clips, clip_count, clip_cap, frame_clips
    );
}

uint32_t ui_text_shape_band(
    UiText *t,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    bool overlay, uint32_t want_band,
    GlyphInst *out, uint32_t start, uint32_t cap,
    ClipRect *clips, uint32_t *clip_count, uint32_t clip_cap, uint32_t frame_clips
) {
    return text_shape_impl(
        t, runs, run_count, text_bytes, text_len, overlay, true, want_band,
        out, start, cap, clips, clip_count, clip_cap, frame_clips
    );
}

static uint32_t text_shape_impl(
    UiText *t,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    bool overlay, bool filter_band, uint32_t want_band,
    GlyphInst *out, uint32_t start, uint32_t cap,
    ClipRect *clips, uint32_t *clip_count, uint32_t clip_cap, uint32_t frame_clips
) {
    if (!t || !runs || !text_bytes || !out || start >= cap) return 0u;
    EmitCtx em = { .out = out, .n = start, .cap = cap };
    for (uint32_t i = 0u; i < run_count; i++) {
        const TextRun *tr = &runs[i];
        if (((tr->align & UI_RUN_OVERLAY) != 0u) != overlay) continue;
        if (filter_band && ui_run_band(tr) != want_band) continue;
        // size_milli == 0 encodes a non-positive/NaN/Inf point size: draw zero pixels.
        if (tr->size_milli == 0u) continue;
        if (tr->byte_len == 0u || (uint64_t)tr->byte_off + (uint64_t)tr->byte_len > text_len) continue;
        if (!isfinite(tr->rect[0]) || !isfinite(tr->rect[1]) || !isfinite(tr->rect[2]) || !isfinite(tr->rect[3])) continue;
        if (!(tr->rect[2] > 1.0f) || !(tr->rect[3] > 1.0f) || tr->rgba[3] == 0u) continue;

        float shift_x = isfinite(tr->shift[0]) ? tr->shift[0] : 0.0f;
        float shift_y = isfinite(tr->shift[1]) ? tr->shift[1] : 0.0f;
        em.shift_x = shift_x * t->scale;
        em.shift_y = shift_y * t->scale;
        em.loose = isfinite(tr->loose) ? fminf(fmaxf(tr->loose, 0.0f), 1.0f) : 0.0f;

        bool clip_indexed = (tr->align & UI_RUN_CLIP_INDEX) != 0u;
        bool banded = clip_indexed && (tr->align & UI_RUN_BANDED) != 0u;
        ClipRect ref_clip = { { 0.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, 0.0f } };
        bool has_ref = false;
        bool has_clip = false;
        float parent_y = 0.0f, parent_h = 0.0f;
        bool trim_cap = (tr->align & UI_RUN_TRIM_CAP) != 0u;
        bool untrimmed = false;
        float pitch_pt = ui_run_line_pitch(tr, &untrimmed);
        // Untrimmed pitched runs can shift outside tr->rect (including zero-capHeight fonts with
        // UI_RUN_TRIM_CAP), so defer vertical culling until font metrics are read.
        bool defer_vclip = untrimmed && pitch_pt > 0.0f;
        float box_y = tr->rect[1] + shift_y, box_h = tr->rect[3];
        float cx = tr->rect[0] + shift_x, cy = box_y, cw = tr->rect[2], ch = box_h;
        if (clip_indexed) {
            uint32_t ref_ix = 0u;
            memcpy(&ref_ix, &tr->clip, sizeof(ref_ix));
            if (!(banded && ref_ix == UI_NO_CLIP)) {
                if (!clips || ref_ix >= frame_clips || ref_ix >= clip_cap) continue;
                ref_clip = clips[ref_ix];
                if (!isfinite(ref_clip.rect[0]) || !isfinite(ref_clip.rect[1]) ||
                    !isfinite(ref_clip.rect[2]) || !isfinite(ref_clip.rect[3])) continue;
                if (ref_clip.rect[0] != 0.0f || ref_clip.rect[1] != 0.0f || ref_clip.rect[2] != 0.0f || ref_clip.rect[3] != 0.0f) {
                    float x0 = fmaxf(cx, ref_clip.rect[0]), y0 = fmaxf(cy, ref_clip.rect[1]);
                    float x1 = fminf(cx + cw, ref_clip.rect[0] + ref_clip.rect[2]), y1 = fminf(cy + ch, ref_clip.rect[1] + ref_clip.rect[3]);
                    cx = x0; cy = y0; cw = fmaxf(0.0f, x1 - x0); ch = fmaxf(0.0f, y1 - y0);
                    has_ref = true;
                    has_clip = true;
                    parent_y = ref_clip.rect[1];
                    parent_h = ref_clip.rect[3];
                }
            }
        } else if (tr->clip[0] != 0.0f || tr->clip[1] != 0.0f || tr->clip[2] != 0.0f || tr->clip[3] != 0.0f) {
            if (!isfinite(tr->clip[0]) || !isfinite(tr->clip[1]) ||
                !isfinite(tr->clip[2]) || !isfinite(tr->clip[3])) continue;
            float x0 = fmaxf(cx, tr->clip[0]), y0 = fmaxf(cy, tr->clip[1]);
            float x1 = fminf(cx + cw, tr->clip[0] + tr->clip[2]), y1 = fminf(cy + ch, tr->clip[1] + tr->clip[3]);
            cx = x0; cy = y0; cw = fmaxf(0.0f, x1 - x0); ch = fmaxf(0.0f, y1 - y0);
            has_clip = true;
            parent_y = tr->clip[1];
            parent_h = tr->clip[3];
        }
        if (!isfinite(cx) || !isfinite(cy) || !isfinite(box_y) || !(cw > 0.5f) ||
            (!defer_vclip && !(ch > 0.5f)) || (has_clip && !(parent_h > 0.5f))) continue;
        // Every text run requires a clip slot; fail closed (drop) when the clip table is full.
        if (!clips || !clip_count || *clip_count >= clip_cap) continue;
        if (defer_vclip && em.n >= em.cap) continue;

        uint32_t fslot = tr->face;
        if (fslot >= UI_FACE_SLOTS || !t->slots[fslot].set) fslot = 0u;
        if (!t->slots[fslot].set || !t->slots[fslot].face) continue;
        em.is_icon = (tr->face == UI_FACE_ICON);

        em.zoom = ui_run_scale(tr);
        em.zoom_y = ui_run_scale_y(tr, em.zoom);
        TextRun natural;
        if (em.zoom != 1.0f || em.zoom_y != 1.0f) {
            natural = ui_natural_run_xy(tr, em.zoom, em.zoom_y);
            tr = &natural;
            em.loose = 1.0f;
            em.shift_x /= em.zoom;
            em.shift_y /= em.zoom_y;
        }
        float size_pt = (float)tr->size_milli / 64.0f;
        if (!(size_pt > 0.0f) || !isfinite(size_pt)) continue;
        if (size_pt < 6.0f) size_pt = 6.0f;
        // 1:1 logical pixel sizing (pixelsPerDip = 1.0f, never * 96/72).
        float em_px = size_pt * t->scale;

        const uint8_t *utf8 = text_bytes + tr->byte_off;
        bool wrapped = !trim_cap && tr->rect[3] > size_pt * 2.2f;
        bool has_fade_y = ui_run_has_fade_y(tr, clip_indexed, has_ref, ref_clip);
        UiVclipPlan vp = {
            .defer = defer_vclip, .has_ref = has_ref, .has_clip = has_clip,
            .has_fade_y = has_fade_y, .sc = t->scale, .box_y = box_y, .box_h = box_h,
            .cx = cx, .cy = cy, .cw = cw, .ch = ch, .zoom_y = em.zoom_y, .shift_y = shift_y,
            .parent_y = parent_y, .parent_h = parent_h, .ref_clip = ref_clip,
        };
        if (defer_vclip) {
            const DWRITE_FONT_METRICS *fm = &t->slots[fslot].metrics;
            float asc = 0.0f, desc = 0.0f, line = 0.0f;
            face_metrics_px(fm, em_px, &asc, &desc, &line);
            float cap_px = (!wrapped && trim_cap) ? face_cap_px(fm, em_px) : 0.0f;
            UiVclipStatus st = ui_vclip_plan(
                &vp, tr, wrapped, trim_cap, pitch_pt, asc, desc, line, cap_px);
            if (st == UI_VCLIP_DROP) continue;
            if (st == UI_VCLIP_COUNT && !ui_vclip_apply_count(
                    &vp, emit_wrapped(t, NULL, fslot, utf8, tr->byte_len, em_px, tr))) continue;
        }
        ClipRect want_clip;
        if (!ui_vclip_make_clip(&vp, &want_clip)) continue;

        uint32_t slot = *clip_count;
        uint32_t clip_ix = slot;
        if (has_fade_y) {
            uint32_t feather = (uint32_t)lrintf(fminf(255.0f, tr->fade_y) * 64.0f) & 0x3FFFu;
            clip_ix |= feather << 16;
        }
        uint32_t pol = (tr->align & UI_RUN_ON_LIGHT) ? 1u
            : ((tr->align & UI_RUN_ON_DARK) ? 2u : 0u);
        em.clip_ix = clip_ix | (pol << 30);
        float a = (float)tr->rgba[3] / 255.0f;
        em.color = ui_f16x4(
            ui_win_srgb_to_lin(tr->rgba[0]) * a,
            ui_win_srgb_to_lin(tr->rgba[1]) * a,
            ui_win_srgb_to_lin(tr->rgba[2]) * a,
            a
        );

        uint32_t g_start = em.n;
        uint32_t drawn = 0u;
        if (wrapped) drawn = emit_wrapped(t, &em, fslot, utf8, tr->byte_len, em_px, tr);
        else emit_line(t, &em, fslot, utf8, tr->byte_len, em_px, tr);
        if (!ui_vclip_finish(&vp, em.n != g_start, drawn, &want_clip)) {
            em.n = g_start;
            continue;
        }
        clips[slot] = want_clip;
        (*clip_count)++;
    }
    return em.n - start;
}

bool ui_text_take_dirty(UiText *t, uint32_t *y0, uint32_t *y1) {
    if (!t || t->dirty_y1 <= t->dirty_y0) return false;
    *y0 = t->dirty_y0;
    *y1 = t->dirty_y1 > UI_ATLAS_DIM ? UI_ATLAS_DIM : t->dirty_y1;
    t->dirty_y0 = UI_ATLAS_DIM;
    t->dirty_y1 = 0u;
    return true;
}

const uint8_t *ui_text_atlas(const UiText *t) {
    return t ? t->atlas : NULL;
}

void ui_text_mark_all_dirty(UiText *t) {
    if (!t) return;
    t->dirty_y0 = 0u;
    t->dirty_y1 = UI_ATLAS_DIM;
    if (t->atlas_rgba) {
        t->ct_dirty_y0 = 0u;
        t->ct_dirty_y1 = UI_ATLAS_DIM;
    }
}

void ui_text_mark_dirty_range(UiText *t, uint32_t y0, uint32_t y1) {
    if (!t || y1 <= y0) return;
    if (y1 > UI_ATLAS_DIM) y1 = UI_ATLAS_DIM;
    if (y0 < t->dirty_y0) t->dirty_y0 = y0;
    if (y1 > t->dirty_y1) t->dirty_y1 = y1;
}

void ui_text_set_cleartype(UiText *t, bool enabled) {
    if (!t || t->cleartype == enabled) return;
    t->cleartype = enabled;
    if (!enabled) {
        free(t->atlas_rgba);
        t->atlas_rgba = NULL;
        free(t->scratch_rgb);
        t->scratch_rgb = NULL;
        t->ct_dirty_y0 = UI_ATLAS_DIM;
        t->ct_dirty_y1 = 0u;
    }
    // Re-rasterize cached glyphs when the atlas is non-empty so no entry keeps an empty
    // companion slot (false -> true) or stale union bounds (true -> false).
    if (t->shelf_x > 1u || t->shelf_y > 1u || t->shelf_h > 0u) {
        forget_glyphs(t);
    }
}

const uint8_t *ui_text_atlas_rgba(const UiText *t) {
    return t ? t->atlas_rgba : NULL;
}

bool ui_text_take_dirty_rgba(UiText *t, uint32_t *y0, uint32_t *y1) {
    if (!t || !t->atlas_rgba || t->ct_dirty_y1 <= t->ct_dirty_y0) return false;
    *y0 = t->ct_dirty_y0;
    *y1 = t->ct_dirty_y1 > UI_ATLAS_DIM ? UI_ATLAS_DIM : t->ct_dirty_y1;
    t->ct_dirty_y0 = UI_ATLAS_DIM;
    t->ct_dirty_y1 = 0u;
    return true;
}

void ui_text_mark_dirty_rgba_range(UiText *t, uint32_t y0, uint32_t y1) {
    if (!t || !t->atlas_rgba || y1 <= y0) return;
    if (y1 > UI_ATLAS_DIM) y1 = UI_ATLAS_DIM;
    if (y0 < t->ct_dirty_y0) t->ct_dirty_y0 = y0;
    if (y1 > t->ct_dirty_y1) t->ct_dirty_y1 = y1;
}

bool ui_text_query_cleartype_params(const UiText *t, void *hmonitor, UiClearTypeParams *out) {
    if (!out) return false;
    *out = (UiClearTypeParams){
        .gamma = 1.8f,
        .enhanced_contrast = 0.5f,
        .grayscale_enhanced_contrast = 1.0f,
        .cleartype_level = 1.0f,
        .bgr = false,
        .flat = false,
    };
    if (!t || !t->factory) return false;

    IDWriteRenderingParams *rp = NULL;
    HRESULT hr = E_FAIL;
    if (hmonitor) {
        hr = t->factory->lpVtbl->CreateMonitorRenderingParams(t->factory, (HMONITOR)hmonitor, &rp);
    }
    if (FAILED(hr) || !rp) {
        rp = NULL;
        hr = t->factory->lpVtbl->CreateRenderingParams(t->factory, &rp);
    }
    if (FAILED(hr) || !rp) return false;

    FLOAT gamma = rp->lpVtbl->GetGamma(rp);
    FLOAT ec = rp->lpVtbl->GetEnhancedContrast(rp);
    FLOAT gray_ec = 1.0f;
    FLOAT ctl = rp->lpVtbl->GetClearTypeLevel(rp);
    DWRITE_PIXEL_GEOMETRY geom = rp->lpVtbl->GetPixelGeometry(rp);

    if (t->slots[0].set && t->slots[0].face) {
        UINT16 gid = 0u;
        FLOAT adv = 0.0f;
        DWRITE_GLYPH_OFFSET off = { 0.0f, 0.0f };
        DWRITE_GLYPH_RUN gr = {
            .fontFace = t->slots[0].face,
            .fontEmSize = 13.0f,
            .glyphCount = 1u,
            .glyphIndices = &gid,
            .glyphAdvances = &adv,
            .glyphOffsets = &off,
            .isSideways = FALSE,
            .bidiLevel = 0u,
        };
        IDWriteGlyphRunAnalysis *ga = NULL;
        if (SUCCEEDED(t->factory->lpVtbl->CreateGlyphRunAnalysis(
                t->factory, &gr, NULL,
                DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC,
                DWRITE_MEASURING_MODE_NATURAL,
                DWRITE_GRID_FIT_MODE_ENABLED,
                DWRITE_TEXT_ANTIALIAS_MODE_CLEARTYPE,
                0.0f, 0.0f, &ga)) && ga) {
            FLOAT bg = gamma, bec = ec, bctl = ctl;
            if (SUCCEEDED(ga->lpVtbl->GetAlphaBlendParams(ga, rp, &bg, &bec, &bctl))) {
                gamma = bg;
                ec = bec;
                ctl = bctl;
            }
            DW_RELEASE(ga);
        }
        IDWriteGlyphRunAnalysis *ga_gray = NULL;
        if (SUCCEEDED(t->factory->lpVtbl->CreateGlyphRunAnalysis(
                t->factory, &gr, NULL,
                DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC,
                DWRITE_MEASURING_MODE_NATURAL,
                DWRITE_GRID_FIT_MODE_ENABLED,
                DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE,
                0.0f, 0.0f, &ga_gray)) && ga_gray) {
            FLOAT gbg = gamma, gbec = gray_ec, gbctl = 0.0f;
            if (SUCCEEDED(ga_gray->lpVtbl->GetAlphaBlendParams(ga_gray, rp, &gbg, &gbec, &gbctl))) {
                gray_ec = gbec;
            }
            DW_RELEASE(ga_gray);
        }
    }
    DW_RELEASE(rp);

    out->gamma = (isfinite(gamma) && gamma > 0.0f) ? gamma : 1.8f;
    out->enhanced_contrast = (isfinite(ec) && ec >= 0.0f) ? ec : 0.0f;
    out->grayscale_enhanced_contrast = (isfinite(gray_ec) && gray_ec >= 0.0f) ? gray_ec : 1.0f;
    out->cleartype_level = isfinite(ctl) ? fminf(fmaxf(ctl, 0.0f), 1.0f) : 1.0f;
    out->bgr = (geom == DWRITE_PIXEL_GEOMETRY_BGR);
    out->flat = (geom == DWRITE_PIXEL_GEOMETRY_FLAT);
    return true;
}

void ui_text_set_ct_mask(UiText *t, uint32_t *bits, uint32_t bit_cap) {
    if (!t) return;
    t->ct_mask = bits;
    t->ct_mask_cap = bits ? bit_cap : 0u;
}

void ui_text_shape_stats(const UiText *t, uint64_t *hits, uint64_t *misses) {
    if (hits) *hits = t ? t->shape_cache_hits : 0uLL;
    if (misses) *misses = t ? t->shape_cache_misses : 0uLL;
}

float ui_text_measure(
    UiText *t, float scale,
    const uint8_t *text, uint64_t text_len,
    float size_pt, uint32_t weight,
    const uint8_t *family, uint64_t family_len
) {
    if (!t || !text || text_len == 0u || text_len > 0x100000u || !isfinite(size_pt) || size_pt <= 0.0f) return 0.0f;
    float sc = (isfinite(scale) && scale >= 0.5f) ? scale : t->scale;
    float pt = size_pt < 6.0f ? 6.0f : size_pt;
    float em_px = pt * sc;

    FaceSlot temp_slot;
    memset(&temp_slot, 0, sizeof(temp_slot));
    weight = ui_win_sanitize_caller_face(weight);
    const FaceSlot *use_slot = (weight < UI_FACE_SLOTS && t->slots[weight].set) ? &t->slots[weight] : &t->slots[0];
    uint32_t fslot = (weight < UI_FACE_SLOTS && t->slots[weight].set) ? weight : 0u;
    bool release_temp = false;

    if (family && family_len > 0u && family_len < FAMILY_CAP && memchr(family, 0, (size_t)family_len) == NULL) {
        WCHAR wfam[FAMILY_CAP];
        uint32_t wflen = 0u;
        if (utf8_to_utf16_buf(family, family_len, wfam, FAMILY_CAP, &wflen) && wflen > 0u) {
            DWRITE_FONT_WEIGHT fw = (weight == UI_FACE_LIGHT)
                ? DWRITE_FONT_WEIGHT_LIGHT
                : map_weight(weight <= 3u ? weight : 0u);
            if (resolve_family_in_collection(t, t->sys_col, wfam, fw, false, &temp_slot)) {
                use_slot = &temp_slot;
                release_temp = true;
            }
        }
    }

    float width_px = 0.0f;
    if (!release_temp) {
        const ShapedGlyph *glyphs = NULL;
        uint32_t bucket = slot_opsz_bucket(&t->slots[fslot], pt);
        (void)shape_cached_opsz(t, fslot, text, (uint32_t)text_len, em_px, bucket, &glyphs, &width_px);
    } else {
        if (ensure_u16_scratch(t, (uint32_t)text_len + 1u)) {
            uint32_t wlen = 0u;
            if (utf8_to_utf16_buf(text, text_len, t->u16_buf, t->u16_cap, &wlen) && wlen > 0u) {
                (void)shape_utf16(t, use_slot, use_slot->face, t->u16_buf, wlen, em_px, false, &width_px, NULL, NULL);
            }
        }
        drop_slot(&temp_slot);
    }
    return width_px / sc;
}

// Conservative superset of UAX #9 R, AL, AN, and explicit bidi format scalars
// (matching pkg/ui/tokens/bidi.blood). shape_utf16 shapes LTR only, so lines
// containing any of these return 0 from ui_text_field_offsets to defer to
// pkg/ui/field/offsets.blood's UAX #9 bidi_offsets layout.
static bool cp_needs_bidi_fallback(uint32_t cp) {
    if (cp < 0x0590u) return false;
    if (cp <= 0x08FFu) return true;
    if (cp == 0x200Fu) return true;
    if (cp >= 0x202Au && cp <= 0x202Eu) return true;
    if (cp >= 0x2066u && cp <= 0x2069u) return true;
    if (cp >= 0xFB1Du && cp <= 0xFDFFu) return true;
    if (cp >= 0xFE70u && cp <= 0xFEFEu) return true;
    if (cp >= 0x10800u && cp <= 0x10FFFu) return true;
    if (cp >= 0x1E800u && cp <= 0x1EFFFu) return true;
    return false;
}

// Strictly validates UTF-8, rejects RTL/bidi scalars, and counts UTF-16 code units.
static bool utf8_scan_ltr_u16_len(const uint8_t *s, uint64_t len, uint32_t *out_u16_len) {
    uint64_t i = 0u;
    uint32_t units = 0u;
    while (i < len) {
        uint8_t b0 = s[i];
        if (b0 < 0x80u) {
            i++;
            units++;
            continue;
        }
        uint32_t cp = 0u;
        uint32_t add = 1u;
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            if (len - i < 2u || (s[i + 1u] & 0xC0u) != 0x80u) return false;
            cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(s[i + 1u] & 0x3Fu);
            i += 2u;
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            if (len - i < 3u) return false;
            uint8_t b1 = s[i + 1u], b2 = s[i + 2u];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
            cp = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6) | (uint32_t)(b2 & 0x3Fu);
            if (cp < 0x0800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            i += 3u;
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            if (len - i < 4u) return false;
            uint8_t b1 = s[i + 1u], b2 = s[i + 2u], b3 = s[i + 3u];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            cp = ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(b1 & 0x3Fu) << 12)
               | ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return false;
            i += 4u;
            add = 2u;
        } else {
            return false;
        }
        if (cp_needs_bidi_fallback(cp)) return false;
        units += add;
    }
    *out_u16_len = units;
    return true;
}

uint64_t ui_text_field_offsets(
    UiText *t, float scale,
    const uint8_t *text, uint64_t text_len,
    float size_pt, uint32_t face,
    const uint64_t *bytes, uint64_t count,
    float *out, uint64_t out_cap
) {
    if (!t || !text || text_len == 0u || text_len > 0x100000u
        || !bytes || !out || count == 0u || count > out_cap
        || !isfinite(size_pt) || !(size_pt > 0.0f)) {
        return 0uLL;
    }
    uint64_t prev_b = 0u;
    for (uint64_t i = 0u; i < count; i++) {
        if (bytes[i] < prev_b || bytes[i] > text_len) return 0uLL;
        prev_b = bytes[i];
    }
    uint32_t u16_len = 0u;
    if (!utf8_scan_ltr_u16_len(text, text_len, &u16_len) || u16_len == 0u || u16_len > SHAPE_MAX) {
        return 0uLL;
    }

    float sc = (isfinite(scale) && scale >= 0.5f) ? scale : t->scale;
    float pt = size_pt < 6.0f ? 6.0f : size_pt;
    float em_px = pt * sc;
    face = ui_win_sanitize_caller_face(face);
    uint32_t fslot = (face < UI_FACE_SLOTS && t->slots[face].set) ? face : 0u;
    if (!t->slots[fslot].set || !t->slots[fslot].face) return 0uLL;

    uint32_t bucket = slot_opsz_bucket(&t->slots[fslot], pt);
    const ShapedGlyph *glyphs = NULL;
    float width_px = 0.0f;
    uint32_t n = shape_cached_opsz(t, fslot, text, (uint32_t)text_len, em_px, bucket, &glyphs, &width_px);
    if (n == 0u || !glyphs || !t->last_shape_complete || !isfinite(width_px) || width_px < 0.0f) {
        return 0uLL;
    }

    float total_pt = width_px / sc;
    uint64_t pos = 0u;
    uint32_t units = 0u;
    uint64_t cb_pos = 0u;
    uint32_t cb_u16 = 0u;
    uint32_t g_cur = 0u;
    float pen = 0.0f;
    uint32_t c_start = 0u;
    uint32_t c_end = 0u;
    float c_x0 = 0.0f;
    float c_x1 = 0.0f;
    bool have_cluster = false;
    bool c_lig_checked = false;
    bool c_ascii_lig = false;

    for (uint64_t i = 0u; i < count; i++) {
        while (pos < bytes[i]) {
            uint8_t b = text[pos++];
            if ((b & 0xC0u) != 0x80u) units += (b >= 0xF0u) ? 2u : 1u;
        }
        if (units == 0u) {
            out[i] = 0.0f;
            continue;
        }
        if (units >= u16_len) {
            out[i] = total_pt;
            continue;
        }
        while ((!have_cluster || units >= c_end) && g_cur < n) {
            c_start = glyphs[g_cur].u16_cluster & ~UI_CLUSTER_FLAGS;
            c_x0 = c_x1;
            do {
                pen += glyphs[g_cur].adv;
                g_cur++;
            } while (g_cur < n && (glyphs[g_cur].u16_cluster & ~UI_CLUSTER_FLAGS) <= c_start);
            c_end = (g_cur < n) ? (glyphs[g_cur].u16_cluster & ~UI_CLUSTER_FLAGS) : u16_len;
            if (c_end > u16_len) c_end = u16_len;
            float next_x = pen;
            if (next_x < c_x0) next_x = c_x0;
            if (next_x > width_px) next_x = width_px;
            c_x1 = next_x;
            have_cluster = true;
            c_lig_checked = false;
            c_ascii_lig = false;
        }
        float x_px = c_x1;
        if (units <= c_start) {
            x_px = c_x0;
        } else if (units < c_end) {
            // Split pure visible-ASCII ligature clusters (such as "fi" or "->")
            // proportionally; keep combining marks and ZWJ sequences aligned to
            // the cluster's trailing edge (matching CoreText's next-leading rule).
            uint32_t span = c_end - c_start;
            if (!c_lig_checked) {
                while (cb_u16 < c_start && cb_pos < text_len) {
                    uint8_t b = text[cb_pos];
                    if (b < 0x80u) { cb_pos += 1u; cb_u16 += 1u; }
                    else if (b < 0xE0u) { cb_pos += 2u; cb_u16 += 1u; }
                    else if (b < 0xF0u) { cb_pos += 3u; cb_u16 += 1u; }
                    else { cb_pos += 4u; cb_u16 += 2u; }
                }
                bool ok = (cb_u16 == c_start) && (span <= text_len - cb_pos);
                for (uint32_t k = 0u; ok && k < span; k++) {
                    uint8_t b = text[cb_pos + k];
                    if (b < 0x21u || b > 0x7Eu) ok = false;
                }
                c_ascii_lig = ok;
                c_lig_checked = true;
            }
            if (c_ascii_lig) {
                x_px = c_x0 + (c_x1 - c_x0) * ((float)(units - c_start) / (float)span);
            }
        }
        float x_pt = x_px / sc;
        if (x_pt > total_pt) x_pt = total_pt;
        out[i] = x_pt;
    }
    return count;
}

bool ui_text_font_metrics(UiText *t, float size_pt, uint32_t face, float out[4]) {
    if (!t || !out || !(size_pt > 0.0f) || !isfinite(size_pt)) return false;
    uint16_t sm = 65535u;
    if (size_pt < 1023.984375f) {
        long long rounded = llround((double)size_pt * 64.0);
        sm = (uint16_t)(rounded < 1 ? 1 : rounded);
    }
    float pt = (float)sm / 64.0f;
    if (pt < 6.0f) pt = 6.0f;
    face = ui_win_sanitize_caller_face(face);
    uint32_t fslot = (face < UI_FACE_SLOTS && t->slots[face].set) ? face : 0u;
    if (!t->slots[fslot].set || !t->slots[fslot].face) return false;
    const DWRITE_FONT_METRICS *fm = &t->slots[fslot].metrics;
    float asc = 0.0f, desc = 0.0f, line = 0.0f;
    face_metrics_px(fm, pt, &asc, &desc, &line);
    float lead = fmaxf(line - asc - desc, 0.0f);
    float cap = face_cap_px(fm, pt);
    if (!isfinite(asc) || !(asc > 0.0f) || !isfinite(desc) || !isfinite(lead) || !isfinite(cap)) {
        return false;
    }
    out[0] = asc;
    out[1] = desc;
    out[2] = lead;
    out[3] = cap;
    return true;
}
