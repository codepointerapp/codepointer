// X11/XCB fallback backend for the Linux ui host (pkg/ui/linux/x11_linux.c):
// window creation, EWMH atoms & state messages, event pumping, and RandR display metrics.
#include "shell_linux.h"

#if UI_LINUX_HAS_SHELL
#ifndef UI_LINUX_SHELL_UNITY
UI_LINUX_DEP_LIB("xcb");
#if UI_LINUX_HAS_XRANDR
UI_LINUX_DEP_LIB("xcb-randr");
#endif
#endif

// Pure X11 key repeat classification (no xcb types) so the host and the unit test share one rule:
// X11 reports repeats as a release immediately followed by a press with the same keycode and time.
static inline bool x11_repeat_consume_press(
    bool *has_rel, uint8_t last_detail, uint32_t last_time,
    bool synthetic, uint8_t detail, uint32_t ev_time, uint32_t current_time
) {
    bool is_rep = !synthetic && ev_time != current_time
        && *has_rel && last_detail == detail && last_time == ev_time;
    *has_rel = false;
    return is_rep;
}

static inline void x11_repeat_record_release(
    bool *has_rel, uint8_t *last_detail, uint32_t *last_time,
    bool no_key, bool synthetic, uint8_t detail, uint32_t ev_time, uint32_t current_time
) {
    if (!no_key && !synthetic && ev_time != current_time) {
        *last_detail = detail;
        *last_time = ev_time;
        *has_rel = true;
    } else {
        *has_rel = false;
    }
}

UI_LINUX_INTERNAL void configure_x11_window_size(LinuxShell *s) {
    if (!s || s->kind != UI_SURFACE_XCB || !s->xcb || !s->xwin) return;
    float es = effective_scale(s);
    long lpw = lroundf((float)s->w_pt * es);
    long lph = lroundf((float)s->h_pt * es);
    uint32_t pw = lpw < 16L ? 16u : (lpw > 65535L ? 65535u : (uint32_t)lpw);
    uint32_t ph = lph < 16L ? 16u : (lph > 65535L ? 65535u : (uint32_t)lph);
    uint32_t vals[2] = { pw, ph };
    xcb_configure_window(s->xcb, s->xwin, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, vals);
    xcb_flush(s->xcb);
}

static inline bool x11_configure_size_pt(uint16_t width_px, uint16_t height_px, float eff_scale, uint32_t *w_out, uint32_t *h_out) {
    if (width_px == 0u || height_px == 0u) return false;
    float es = (isfinite(eff_scale) && eff_scale > 0.0f) ? eff_scale : 1.0f;
    float w_pt = (float)width_px / es;
    float h_pt = (float)height_px / es;
    uint32_t nw = (!isfinite(w_pt) || w_pt >= 16384.0f) ? 16384u : (uint32_t)(lroundf(w_pt) < 1L ? 0L : lroundf(w_pt));
    uint32_t nh = (!isfinite(h_pt) || h_pt >= 16384.0f) ? 16384u : (uint32_t)(lroundf(h_pt) < 1L ? 0L : lroundf(h_pt));
    if (nw < 1u || nh < 1u) return false;
    if (w_out) *w_out = nw;
    if (h_out) *h_out = nh;
    return true;
}

static inline void x11_pack_size_hints(float min_w_pt, float min_h_pt, float eff_scale, uint32_t hints[18]) {
    // ICCCM WM_SIZE_HINTS (18 32-bit fields): flags[0] = PMinSize (1<<4), min_width[5], min_height[6].
    memset(hints, 0, 18u * sizeof(hints[0]));
    bool has_w = isfinite(min_w_pt) && min_w_pt > 0.0f;
    bool has_h = isfinite(min_h_pt) && min_h_pt > 0.0f;
    if (!has_w && !has_h) return;
    float es = (isfinite(eff_scale) && eff_scale > 0.0f) ? eff_scale : 1.0f;
    uint32_t mw = 1u;
    if (has_w) {
        float w_px = ceilf(min_w_pt) * es;
        if (!isfinite(w_px) || w_px >= 65535.0f) mw = 65535u;
        else { long r = lroundf(w_px); mw = r < 1L ? 1u : (uint32_t)r; }
    }
    uint32_t mh = 1u;
    if (has_h) {
        float h_px = ceilf(min_h_pt) * es;
        if (!isfinite(h_px) || h_px >= 65535.0f) mh = 65535u;
        else { long r = lroundf(h_px); mh = r < 1L ? 1u : (uint32_t)r; }
    }
    hints[0] = 1u << 4;
    hints[5] = mw;
    hints[6] = mh;
}

static inline size_t x11_format_wm_class(const char *inst, char buf[512]) {
    size_t pos = 0u;
    bool has_nonspace = false;
    for (size_t i = 0u; inst && inst[i] != '\0' && pos < 254u; i++) {
        unsigned char c = (unsigned char)inst[i];
        if (c >= 0x20u && c <= 0x7Eu) {
            buf[pos++] = (char)c;
            if (c != ' ') has_nonspace = true;
        }
    }
    if (!has_nonspace) { memcpy(buf, "blood", 5u); pos = 5u; }
    size_t ilen = pos;
    buf[pos++] = '\0';
    memcpy(buf + pos, buf, ilen);
    if (buf[pos] >= 'a' && buf[pos] <= 'z') buf[pos] = (char)(buf[pos] - 'a' + 'A');
    pos += ilen;
    buf[pos++] = '\0';
    return pos;
}

static void x11_apply_min_size(LinuxShell *s) {
    uint32_t hints[18];
    x11_pack_size_hints(s->min_w_pt, s->min_h_pt, effective_scale(s), hints);
    if (s->x11_positioned) {
        // Preserve explicit placement across minimum-size changes. Static gravity
        // keeps the client origin fixed when a window manager adds a frame.
        hints[0] |= (1u << 0) | (1u << 9); // USPosition | PWinGravity
        hints[17] = XCB_GRAVITY_STATIC;
    }
    xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin,
                        XCB_ATOM_WM_NORMAL_HINTS, XCB_ATOM_WM_SIZE_HINTS, 32u, 18u, hints);
    xcb_flush(s->xcb);
}

UI_LINUX_INTERNAL void sync_x11_min_size(LinuxShell *s) {
    if (!s || s->kind != UI_SURFACE_XCB || !s->xcb || !s->xwin) return;
    x11_apply_min_size(s);
}

UI_LINUX_INTERNAL bool x11_panel_origin(LinuxShell *s, float *xy) {
    // A window manager can reparent the client; geometry alone is parent-relative.
    xcb_translate_coordinates_reply_t *tr = xcb_translate_coordinates_reply(
        s->xcb, xcb_translate_coordinates(s->xcb, s->xwin, s->xroot, 0, 0), NULL);
    if (!tr || !tr->same_screen) { free(tr); return false; }
    xy[0] = tr->dst_x / s->scale;
    xy[1] = tr->dst_y / s->scale;
    free(tr);
    return true;
}

UI_LINUX_INTERNAL bool x11_set_panel_origin(LinuxShell *s, float x, float y) {
    // Match display metrics: UI zoom changes content size, not screen coordinates.
    float px = roundf(x * s->scale), py = roundf(y * s->scale);
    if (!(px >= INT16_MIN && px <= INT16_MAX && py >= INT16_MIN && py <= INT16_MAX)) return false;
    if (px >= s->xscr_w || py >= s->xscr_h ||
        px + s->w_pt * effective_scale(s) <= 0 || py + s->h_pt * effective_scale(s) <= 0) return false;
    if (!s->x11_positioned) {
        s->x11_positioned = true;
        x11_apply_min_size(s);
    }
    uint32_t values[] = { (uint32_t)(int32_t)px, (uint32_t)(int32_t)py };
    xcb_void_cookie_t move = xcb_configure_window_checked(s->xcb, s->xwin,
        XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, values);
    xcb_generic_error_t *err = xcb_request_check(s->xcb, move);
    if (err) { free(err); return false; }
    return !xcb_connection_has_error(s->xcb);
}

#define X11_CLIP_MAX             (4u * 1024u * 1024u)
#define X11_CLIP_TIMEOUT_NS      100000000uLL
#define X11_CLIP_HARD_TIMEOUT_NS 500000000uLL
#define X11_CLIP_PEND_TTL_NS     1000000000uLL

typedef struct X11ClipState {
    const LinuxShell *owner;
    xcb_atom_t        atom_clipboard;
    xcb_atom_t        atom_targets;
    xcb_atom_t        atom_utf8;
    xcb_atom_t        atom_text_plain_utf8;
    xcb_atom_t        atom_text_plain;
    xcb_atom_t        atom_prop;
    xcb_atom_t        atom_incr;
    uint8_t          *buf;
    size_t            len;
    bool              owns_sel;
    bool              has_local;
    uint8_t          *pend;
    size_t            pend_len;
    uint64_t          pend_ns;
    bool              reading;
    bool              read_done;
    bool              read_ok;
    bool              read_incr;
    xcb_atom_t        read_target;
    uint8_t          *read_buf;
    size_t            read_len;
    size_t            read_cap;
} X11ClipState;

static pthread_mutex_t g_x11_clip_mu = PTHREAD_MUTEX_INITIALIZER;
static X11ClipState    g_x11_clip[UI_MAX_WINDOWS];

UI_LINUX_INTERNAL uint64_t x11_clipboard_read(LinuxShell *s, uint8_t *out, uint64_t cap);
UI_LINUX_INTERNAL uint64_t x11_clipboard_write(LinuxShell *s, const uint8_t *text, size_t len);

static X11ClipState *x11_clip_find(const LinuxShell *s) {
    if (!s) return NULL;
    pthread_mutex_lock(&g_x11_clip_mu);
    X11ClipState *found = NULL;
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (g_x11_clip[i].owner == s) { found = &g_x11_clip[i]; break; }
    }
    pthread_mutex_unlock(&g_x11_clip_mu);
    return found;
}

static X11ClipState *x11_clip_acquire(const LinuxShell *s) {
    if (!s) return NULL;
    pthread_mutex_lock(&g_x11_clip_mu);
    X11ClipState *slot = NULL;
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (g_x11_clip[i].owner == s) { slot = &g_x11_clip[i]; break; }
        if (!slot && g_x11_clip[i].owner == NULL) slot = &g_x11_clip[i];
    }
    if (slot) {
        free(slot->buf);
        free(slot->pend);
        free(slot->read_buf);
        memset(slot, 0, sizeof(*slot));
        slot->owner = s;
    }
    pthread_mutex_unlock(&g_x11_clip_mu);
    return slot;
}

static void x11_clip_release(const LinuxShell *s) {
    if (!s) return;
    pthread_mutex_lock(&g_x11_clip_mu);
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (g_x11_clip[i].owner == s) {
            free(g_x11_clip[i].buf);
            free(g_x11_clip[i].pend);
            free(g_x11_clip[i].read_buf);
            memset(&g_x11_clip[i], 0, sizeof(g_x11_clip[i]));
            break;
        }
    }
    pthread_mutex_unlock(&g_x11_clip_mu);
}

static void x11_clip_clear_pend(X11ClipState *cs) {
    free(cs->pend);
    cs->pend = NULL;
    cs->pend_len = 0u;
    cs->pend_ns = 0uLL;
}

static uint64_t x11_clip_copy_out(const uint8_t *src, size_t slen, uint8_t *out, uint64_t cap) {
    if (!src || slen == 0u) return 0uLL;
    if (!out || cap == 0uLL) return (uint64_t)slen;
    if ((uint64_t)slen > cap) return 0uLL;
    memcpy(out, src, slen);
    if ((uint64_t)slen < cap) out[slen] = 0u;
    return (uint64_t)slen;
}

// Copies CLIPBOARD directly from another window in this process that owns owner_win, avoiding a
// self-deadlock while polling for SelectionNotify on the thread that would serve SelectionRequest.
static bool x11_clip_copy_peer(
    const LinuxShell *s, xcb_window_t owner_win, xcb_atom_t atom_clipboard,
    uint8_t *out, uint64_t cap, uint64_t *copied_out
) {
    if (owner_win == XCB_WINDOW_NONE) return false;
    bool hit = false;
    uint64_t copied = 0uLL;
    pthread_mutex_lock(&g_x11_clip_mu);
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        const X11ClipState *pcs = &g_x11_clip[i];
        const LinuxShell *peer = pcs->owner;
        if (peer && peer != s && !atomic_load_explicit(&peer->dead, memory_order_acquire) &&
            peer->xwin == owner_win && pcs->atom_clipboard == atom_clipboard && pcs->owns_sel) {
            copied = x11_clip_copy_out(pcs->buf, pcs->len, out, cap);
            hit = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_x11_clip_mu);
    if (hit && copied_out) *copied_out = copied;
    return hit;
}

static bool x11_clip_append(X11ClipState *cs, const uint8_t *src, size_t n) {
    if (n == 0u) return true;
    if (n > X11_CLIP_MAX - cs->read_len) return false;
    size_t need = cs->read_len + n;
    if (need > cs->read_cap) {
        size_t ncap = cs->read_cap > 0u ? cs->read_cap : 4096u;
        while (ncap < need) {
            if (ncap >= X11_CLIP_MAX / 2u) { ncap = X11_CLIP_MAX; break; }
            ncap *= 2u;
        }
        uint8_t *nbuf = realloc(cs->read_buf, ncap);
        if (!nbuf) return false;
        cs->read_buf = nbuf;
        cs->read_cap = ncap;
    }
    memcpy(cs->read_buf + cs->read_len, src, n);
    cs->read_len = need;
    return true;
}

static void x11_clip_read_prop(LinuxShell *s, X11ClipState *cs, xcb_atom_t prop) {
    xcb_get_property_reply_t *r = xcb_get_property_reply(
        s->xcb,
        xcb_get_property(s->xcb, 1, s->xwin, prop, XCB_GET_PROPERTY_TYPE_ANY, 0u, (X11_CLIP_MAX + 3u) / 4u),
        NULL
    );
    if (!r) {
        cs->read_done = true;
        cs->read_ok = false;
        return;
    }
    if (!cs->read_incr && cs->atom_incr != XCB_ATOM_NONE && r->type == cs->atom_incr) {
        cs->read_incr = true;
        free(r);
        xcb_flush(s->xcb);
        return;
    }
    int vlen = xcb_get_property_value_length(r);
    if (r->format != 8u || vlen < 0) {
        free(r);
        cs->read_done = true;
        cs->read_ok = false;
        return;
    }
    if (cs->read_incr && vlen == 0) {
        free(r);
        cs->read_done = true;
        cs->read_ok = true;
        return;
    }
    bool ok = (r->bytes_after == 0u) && x11_clip_append(cs, (const uint8_t *)xcb_get_property_value(r), (size_t)vlen);
    free(r);
    if (!ok) {
        cs->read_done = true;
        cs->read_ok = false;
        return;
    }
    if (!cs->read_incr) {
        cs->read_done = true;
        cs->read_ok = true;
    } else {
        xcb_flush(s->xcb);
    }
}

static bool x11_clip_is_text_target(const X11ClipState *cs, xcb_atom_t tgt) {
    if (tgt == XCB_ATOM_NONE) return false;
    return tgt == cs->atom_utf8
        || tgt == cs->atom_text_plain_utf8
        || tgt == cs->atom_text_plain
        || tgt == XCB_ATOM_STRING;
}

static void x11_clip_handle_request(LinuxShell *s, X11ClipState *cs, const xcb_selection_request_event_t *sr) {
    if (!sr || sr->requestor == XCB_WINDOW_NONE) return;
    xcb_selection_notify_event_t notify;
    memset(&notify, 0, sizeof(notify));
    notify.response_type = XCB_SELECTION_NOTIFY;
    notify.time = sr->time;
    notify.requestor = sr->requestor;
    notify.selection = sr->selection;
    notify.target = sr->target;
    notify.property = XCB_ATOM_NONE;
    if (cs && cs->owns_sel && cs->atom_clipboard != XCB_ATOM_NONE && sr->selection == cs->atom_clipboard) {
        xcb_atom_t prop = sr->property != XCB_ATOM_NONE ? sr->property : sr->target;
        if (sr->target == cs->atom_targets && cs->atom_targets != XCB_ATOM_NONE) {
            xcb_atom_t cand[5] = {
                cs->atom_targets, cs->atom_utf8, cs->atom_text_plain_utf8, cs->atom_text_plain, XCB_ATOM_STRING,
            };
            xcb_atom_t atoms[5];
            uint32_t na = 0u;
            for (uint32_t i = 0u; i < 5u; i++) {
                if (cand[i] != XCB_ATOM_NONE) atoms[na++] = cand[i];
            }
            xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, sr->requestor, prop, XCB_ATOM_ATOM, 32u, na, atoms);
            notify.property = prop;
        } else if (x11_clip_is_text_target(cs, sr->target) && cs->buf && cs->len > 0u) {
            uint64_t max_bytes = (uint64_t)xcb_get_maximum_request_length(s->xcb) * 4uLL;
            if (max_bytes > 1024uLL && (uint64_t)cs->len <= max_bytes - 1024uLL) {
                xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, sr->requestor, prop, sr->target, 8u, (uint32_t)cs->len, cs->buf);
                notify.property = prop;
            }
        }
    }
    xcb_send_event(s->xcb, 0, sr->requestor, XCB_EVENT_MASK_NO_EVENT, (const char *)&notify);
    xcb_flush(s->xcb);
}

static xcb_atom_t intern(xcb_connection_t *c, const char *name) {
    xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, (uint16_t)strlen(name), name), NULL);
    xcb_atom_t a = r ? r->atom : XCB_ATOM_NONE;
    free(r);
    return a;
}

static void x11_set_identity(LinuxShell *s) {
    // EWMH §5.13 requires WM_CLIENT_MACHINE (no trailing NUL) whenever _NET_WM_PID is published.
    char host[256];
    if (gethostname(host, sizeof(host) - 1u) == 0) {
        host[sizeof(host) - 1u] = '\0';
        size_t hlen = strlen(host);
        if (hlen > 0u) {
            xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin,
                                XCB_ATOM_WM_CLIENT_MACHINE, XCB_ATOM_STRING, 8u, (uint32_t)hlen, host);
            xcb_atom_t net_wm_pid = intern(s->xcb, "_NET_WM_PID");
            if (net_wm_pid != XCB_ATOM_NONE) {
                uint32_t pid = (uint32_t)getpid();
                xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin,
                                    net_wm_pid, XCB_ATOM_CARDINAL, 32u, 1u, &pid);
            }
        }
    }
    char exe_path[PATH_MAX];
    const char *inst = "blood";
    ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1u);
    if (n > 0) {
        exe_path[n] = '\0';
        const char *slash = strrchr(exe_path, '/');
        const char *base = slash ? slash + 1 : exe_path;
        if (base[0] != '\0') inst = base;
    }
    // ICCCM WM_CLASS: two consecutive NUL-terminated STRINGs (instance\0Class\0) derived from the
    // executable name so multiple windows of the same app share a stable class.
    char buf[512];
    size_t pos = x11_format_wm_class(inst, buf);
    xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8u, (uint32_t)pos, buf);
}

// Pure X11 core keyboard-mapping lookup (X11 protocol section 5 + negotiated XKB group bits in
// state[14:13]) and `_XKB_RULES_NAMES` parsing. Kept free of xcb types so linux_shell_tests runs
// them everywhere. Sets `*override_out = true` when the live row overrides XKB (including 0 for
// an explicitly cleared key or unshifted `[NoSymbol, sym]`), and `false` to keep `xkb_sym`.
enum { X11_LOCK_NONE = 0u, X11_LOCK_CAPS = 1u, X11_LOCK_SHIFT = 2u };

static inline uint8_t x11_effective_lock_mode(
    bool mods_valid, uint8_t lock_mode, bool has_xkb, bool lock_map_empty, bool shifted_caps_only
) {
    if (!mods_valid) return X11_LOCK_CAPS;
    if (lock_mode == X11_LOCK_NONE && has_xkb && lock_map_empty && shifted_caps_only) {
        return X11_LOCK_CAPS;
    }
    return lock_mode;
}

static inline bool x11_is_keypad_keysym(uint32_t sym) {
    return sym >= 0xFF80u && sym <= 0xFFBDu;
}

static inline uint32_t x11_effective_group(uint16_t state, bool has_xkb, uint8_t mode_switch_mask) {
    if (has_xkb) return (uint32_t)((state >> 13u) & 3u);
    return (mode_switch_mask != 0u && (state & (uint16_t)mode_switch_mask) != 0u) ? 1u : 0u;
}

// When `target` is outside `preserve_mask`, prefer `live & ~preserve_mask` if non-zero so a
// preserved Alt/Super bit alone never triggers a selector sharing that modifier bit.
static inline uint8_t x11_prefer_unpreserved(uint8_t live, uint8_t target, uint8_t preserve_mask) {
    uint8_t unpres = (uint8_t)(live & (uint8_t)(~preserve_mask));
    return ((target & preserve_mask) == 0u && unpres != 0u) ? unpres : live;
}

// Remap live Num_Lock, ISO_Level3_Shift, and ISO_Level5_Shift bits onto XKB's compiled modifier
// bits before updating `xkb_state`, using the live `preserve_mask` (Shift|Lock|Control plus
// Mod1..Mod5 bits still carrying Alt/Meta/Super/Hyper in Group 0).
static inline uint8_t x11_translate_xkb_mods(
    uint8_t state_mods, const uint8_t live[3], const uint8_t xkb[3], uint8_t preserve_mask, uint8_t lock_mode
) {
    uint8_t clear = 0u;
    uint8_t set = 0u;
    for (uint32_t i = 0u; i < 3u; i++) {
        if (xkb[i] == 0u) continue;
        uint8_t src = x11_prefer_unpreserved(live[i], xkb[i], preserve_mask);
        if (src != xkb[i]) clear |= (uint8_t)(src | xkb[i]);
        if ((state_mods & src) != 0u) set |= xkb[i];
    }
    uint8_t out = clear == 0u
        ? state_mods
        : (uint8_t)((state_mods & (uint8_t)(~(clear & (uint8_t)(~preserve_mask)))) | set);
    if ((out & 2u) != 0u) {
        if (lock_mode == X11_LOCK_SHIFT) out = (uint8_t)((out & (uint8_t)(~2u)) | 1u);
        else if (lock_mode == X11_LOCK_NONE) out = (uint8_t)(out & (uint8_t)(~2u));
    }
    return out;
}

static inline bool x11_rows_match(
    uint32_t s0, uint32_t s1, uint32_t xkb_l0, uint32_t xkb_l1, bool allow_dup_l1,
    uint32_t (*to_lower)(uint32_t), uint32_t (*to_upper)(uint32_t)
) {
    return (s0 == xkb_l0 && s1 == xkb_l1)
        || (xkb_l1 == 0u && s0 == xkb_l0 && (s1 == 0u || (allow_dup_l1 && s1 == xkb_l0)))
        || (s1 == 0u && s0 != 0u && to_lower(s0) == xkb_l0 && to_upper(s0) == xkb_l1);
}

static inline bool x11_no_high_cols(const uint32_t *syms, uint8_t per) {
    for (uint8_t col = 4u; col < per; col++) {
        if (syms[col] != 0u) return false;
    }
    return true;
}

// Whether `syms` is an unambiguous single 2-level remap (non-empty pair 0, pair 1 empty or equal
// to pair 0, columns 4+ all zero) whose pair 0 differs from compiled group 0 `(g0_l0, g0_l1)`.
// `has_g0` distinguishes a known empty compiled group-0 base (`[NoSymbol, NoSymbol, ...]`) from
// an unavailable or multi-keysym layout 0.
static inline bool x11_is_unambiguous_g0_remap(
    const uint32_t *syms, uint8_t per, bool has_g0, uint32_t g0_l0, uint32_t g0_l1, bool g0_one_level,
    uint32_t (*to_lower)(uint32_t), uint32_t (*to_upper)(uint32_t)
) {
    if (!syms || per == 0u || !has_g0 || !x11_no_high_cols(syms, per)) return false;
    uint32_t p0 = syms[0];
    uint32_t p1 = per > 1u ? syms[1] : 0u;
    if (p0 == 0u && p1 == 0u) return false;
    uint32_t p2 = per > 2u ? syms[2] : 0u;
    uint32_t p3 = per > 3u ? syms[3] : 0u;
    if (!((p2 == 0u && p3 == 0u) || (p2 == p0 && p3 == p1))) return false;
    return !x11_rows_match(p0, p1, g0_l0, g0_l1, g0_one_level, to_lower, to_upper);
}

static inline bool x11_clamp_keycode_range(
    uint8_t min_kc, uint8_t max_kc, uint8_t req_first, uint8_t req_count,
    uint8_t *first_out, uint8_t *count_out, uint8_t *total_out
) {
    if (min_kc < 8u || max_kc < min_kc || req_count == 0u || !first_out || !count_out || !total_out) return false;
    uint32_t min_u = (uint32_t)min_kc;
    uint32_t end_u = (uint32_t)max_kc + 1u;
    uint32_t lo_u = (uint32_t)req_first < min_u ? min_u : (uint32_t)req_first;
    uint32_t hi_u = (uint32_t)req_first + (uint32_t)req_count;
    if (hi_u > end_u) hi_u = end_u;
    if (hi_u <= lo_u) return false;
    *first_out = (uint8_t)lo_u;
    *count_out = (uint8_t)(hi_u - lo_u);
    *total_out = (uint8_t)(end_u - min_u);
    return true;
}

static inline bool x11_prop_reply_valid(
    uint32_t type, uint32_t want_type, uint8_t format, uint32_t bytes_after,
    int rlen, bool has_val, uint32_t reply_len_words
) {
    return type == want_type && format == 8u && bytes_after == 0u
        && has_val && rlen > 0 && rlen <= 1023
        && (uint64_t)rlen <= (uint64_t)reply_len_words * 4uLL;
}

static inline bool x11_keymap_reply_valid(
    uint8_t count, uint8_t per, int slen, bool has_syms, uint32_t reply_len_words
) {
    if (count == 0u || per == 0u || !has_syms || slen < 0) return false;
    uint64_t need = (uint64_t)count * (uint64_t)per;
    return (uint64_t)slen >= need && need * sizeof(uint32_t) <= (uint64_t)reply_len_words * 4uLL;
}

static inline bool x11_modmap_reply_valid(uint8_t kpm, int klen, bool has_kcs, uint32_t reply_len_words) {
    if (kpm == 0u) return true;
    return has_kcs && klen >= 8 * (int)kpm && (uint64_t)kpm * 8uLL <= (uint64_t)reply_len_words * 4uLL;
}

static inline uint32_t x11_core_keysym_pick(
    const uint32_t *syms, uint8_t per, uint16_t state,
    uint8_t num_lock_mask, uint8_t mode_switch_mask, uint8_t lock_mode,
    bool has_xkb, uint32_t xkb_sym,
    bool has_xkb_lay, bool has_xkb_base, uint32_t xkb_l0, uint32_t xkb_l1, bool xkb_one_level,
    bool has_g0, uint32_t g0_l0, uint32_t g0_l1, bool g0_one_level, uint8_t level3_mask,
    uint32_t (*to_lower)(uint32_t), uint32_t (*to_upper)(uint32_t),
    bool *override_out
) {
    if (override_out) *override_out = false;
    if (!syms || per == 0u || !to_lower || !to_upper) return 0u;
    // Check for an entirely zero row across all columns before the level-3/group-2 early returns so
    // an unbound key (e.g. `xmodmap`) suppresses stale XKB output even under AltGr or group 2/3,
    // while rows that still hold symbols in later columns keep their XKB resolution.
    bool all_zero = true;
    for (uint8_t col = 0u; col < per; col++) {
        if (syms[col] != 0u) { all_zero = false; break; }
    }
    if (all_zero) {
        if (override_out) *override_out = true;
        return 0u;
    }
    uint32_t raw_group = x11_effective_group(state, has_xkb, mode_switch_mask);
    bool xkb_lay_known = has_xkb_lay || has_xkb_base;
    bool keep_empty_pair = (has_xkb_lay && !has_xkb_base) || (has_xkb_base && xkb_l0 == 0u && xkb_l1 == 0u);
    bool g0_remap = (raw_group >= 1u)
        && x11_is_unambiguous_g0_remap(syms, per, has_g0, g0_l0, g0_l1, g0_one_level, to_lower, to_upper);
    // Level-3/5 shifts (e.g. AltGr) live in variable core columns under XKB; the caller sets
    // `level3_mask` only when XKB resolved level >= 2 for this key. Still override when the live
    // row is an unambiguous two-level remap differing from compiled group 0 (groups 1..3), or in
    // group 0/1 when columns 4+ are all zero and the active pair changed away from XKB (e.g.
    // remapping a 4-level key to `[é, É]` when Num_Lock shares Mod5). Otherwise, without
    // `libxkbcommon-x11` / `XkbGetMap`, single-key live AltGr remaps leaving `_XKB_RULES_NAMES`
    // unchanged stay on XKB until a rules-names reload.
    if (has_xkb && level3_mask != 0u && (state & (uint16_t)level3_mask) != 0u && xkb_sym != 0u) {
        bool changed_two_level = g0_remap;
        if (!changed_two_level && raw_group < 2u && x11_no_high_cols(syms, per)) {
            uint32_t b0 = raw_group * 2u;
            uint32_t c0 = (b0 < (uint32_t)per) ? syms[b0] : 0u;
            uint32_t c1 = (b0 + 1u < (uint32_t)per) ? syms[b0 + 1u] : 0u;
            if (c0 == 0u && c1 == 0u && b0 != 0u && !keep_empty_pair) {
                c0 = syms[0];
                c1 = per > 1u ? syms[1] : 0u;
            }
            if (has_xkb_base && !x11_rows_match(c0, c1, xkb_l0, xkb_l1, xkb_one_level, to_lower, to_upper)) {
                changed_two_level = true;
            }
        }
        if (!changed_two_level) return 0u;
    }
    uint32_t group = raw_group;
    // Under XKB core-compat, columns 0..3 hold groups 0 and 1 (unshifted/shifted), while columns 4+
    // can carry levels 3..4 of an earlier four-level layout (e.g. `de,us,ru`). Keep XKB for groups
    // 2+ whenever XKB resolved a symbol or defines the active layout (including an empty base),
    // unless the live row is an unambiguous single 2-level remap differing from compiled group 0.
    if (group >= 2u) {
        if ((xkb_sym != 0u || xkb_lay_known) && !g0_remap) return 0u;
        group = 0u;
    }
    uint32_t base = group * 2u;
    uint32_t s0 = (base < (uint32_t)per) ? syms[base] : 0u;
    uint32_t s1 = (base + 1u < (uint32_t)per) ? syms[base + 1u] : 0u;
    if (s0 == 0u && s1 == 0u) {
        if (!g0_remap && keep_empty_pair) return 0u;
        if (base != 0u) {
            s0 = syms[0];
            s1 = per > 1u ? syms[1] : 0u;
        }
    }
    if (s0 == 0u && s1 == 0u) {
        if (override_out) *override_out = true;
        return 0u;
    }
    // When the live core row matches compiled XKB levels 0..1 (and was not already confirmed as
    // an unambiguous group 1..3 remap against compiled group 0), keep XKB's resolved symbol (even
    // when `xkb_sym == 0`, e.g. Shift on an unchanged `[a, NoSymbol]`). Gate `s1 == xkb_l0` on
    // `xkb_one_level` so `[a, a]` matches `[a, NoSymbol]` only for genuine 1-level compiled keys.
    if (!g0_remap && has_xkb_base && x11_rows_match(s0, s1, xkb_l0, xkb_l1, xkb_one_level, to_lower, to_upper)) return 0u;
    if (s1 == 0u) {
        uint32_t lo = to_lower(s0);
        uint32_t hi = to_upper(s0);
        if (lo != hi) { s0 = lo; s1 = hi; } else { s1 = s0; }
    }
    if (override_out) *override_out = true;
    bool lock = (state & 2u) != 0u;
    bool shift_lock = lock && lock_mode == X11_LOCK_SHIFT;
    bool caps_lock = lock && lock_mode == X11_LOCK_CAPS;
    bool shift = ((state & 1u) != 0u) || shift_lock;
    bool num = num_lock_mask != 0u && (state & (uint16_t)num_lock_mask) != 0u;
    if (num && (x11_is_keypad_keysym(s0) || x11_is_keypad_keysym(s1))) {
        return shift ? s0 : s1;
    }
    if (shift) return caps_lock ? to_lower(s1) : s1;
    return caps_lock ? to_upper(s0) : s0;
}

static inline bool x11_parse_xkb_rules_names(
    const char *raw, size_t len, char *buf, size_t cap, const char *out[5]
) {
    if (!buf || cap == 0u || !out) return false;
    for (size_t i = 0u; i < 5u; i++) out[i] = NULL;
    if (!raw || len == 0u || len >= cap) { buf[0] = '\0'; return false; }
    memcpy(buf, raw, len);
    buf[len] = '\0';
    size_t pos = 0u;
    bool any = false;
    for (size_t idx = 0u; idx < 5u && pos < len; idx++) {
        size_t flen = strlen(buf + pos);
        if (flen > 0u) { out[idx] = buf + pos; any = true; }
        else if (idx == 4u) { out[idx] = buf + pos; }
        pos += flen + 1u;
    }
    if (!any) out[4] = NULL;
    return any;
}

// --- X11 keyboard mapping (xcb) ---
_Static_assert(sizeof(xcb_keysym_t) == sizeof(uint32_t) && sizeof(xkb_keysym_t) == sizeof(uint32_t), "keysym must be 32-bit");

// XKB 1.0 wire events (NewKeyboardNotify=0, MapNotify=1), using only core libxcb (no xcb-xkb dep).
typedef struct {
    uint8_t  response_type, xkb_type;
    uint16_t sequence;
    uint32_t time;
    uint8_t  device_id, old_device_id, min_key_code, max_key_code, old_min_key, old_max_key, req_major, req_minor;
    uint16_t changed;
} XkbNewKbdNotifyWire;

typedef struct {
    uint8_t  response_type, xkb_type;
    uint16_t sequence;
    uint32_t time;
    uint8_t  device_id, ptr_btn_acts;
    uint16_t changed;
    uint8_t  min_key_code, max_key_code, first_type, n_types, first_key_sym, n_key_syms;
} XkbMapNotifyWire;

typedef struct {
    uint8_t  response_type, xkb_type;
    uint16_t sequence;
    uint32_t time;
    uint8_t  device_id, mods, base_mods, latched_mods, locked_mods, group;
    int16_t  base_group, latched_group;
    uint8_t  locked_group, compat_state, grab_mods, compat_grab_mods, lookup_mods, compat_lookup_mods;
    uint16_t ptr_btn_state, changed;
    uint8_t  keycode, event_type, req_major, req_minor;
} XkbStateNotifyWire;

_Static_assert(sizeof(XkbNewKbdNotifyWire) <= 32u && sizeof(XkbMapNotifyWire) <= 32u, "xkb event fits 32B");
_Static_assert(sizeof(XkbStateNotifyWire) == 32u, "XkbStateNotify size");
enum {
    X11_XKB_KEY_SYMS_MASK = 0x0002u,
    X11_XKB_MOD_MAP_MASK = 0x0004u,
    X11_XKB_NKN_KEYCODES_MASK = 0x0001u,
    X11_XKB_NKN_DEVICE_ID_MASK = 0x0004u,
    X11_XKB_STATE_MOD_MASK = 0x0001u,
};

// Negotiate XKB 1.0 on this connection so KeyPress.state carries real group bits [14:13] instead
// of core compatibility modifiers, then select NewKeyboardNotify, MapNotify (KeySyms | ModMap),
// and StateNotify (ModifierState) before reading initial state with XkbGetState.
static void x11_init_xkb_ext(LinuxShell *s) {
    static xcb_extension_t xkb_ext = { "XKEYBOARD", 0 };
    if (!s || !s->xcb) return;
    const xcb_query_extension_reply_t *qr = xcb_get_extension_data(s->xcb, &xkb_ext);
    if (!qr || !qr->present) return;
    struct { uint8_t major, minor; uint16_t len, want_maj, want_min; } use_req = { qr->major_opcode, 0u, 2u, 1u, 0u };
    _Static_assert(sizeof(use_req) == 8u, "XkbUseExtension size");
    const xcb_protocol_request_t umeta = { .count = 1u, .ext = &xkb_ext, .opcode = 0u, .isvoid = 0u };
    struct iovec up[3] = { { 0 }, { 0 }, { &use_req, sizeof(use_req) } };
    unsigned int useq = xcb_send_request(s->xcb, XCB_REQUEST_CHECKED, &up[2], &umeta);
    xcb_generic_error_t *uerr = NULL;
    uint8_t *urep = (uint8_t *)xcb_wait_for_reply(s->xcb, useq, &uerr);
    bool ok = (!uerr && urep && urep[0] == 1u && urep[1] != 0u);
    free(urep);
    free(uerr);
    if (!ok) return;
    s->x11_has_xkb = true;
    if (s->no_key) return;
    // affectWhich: NewKeyboard(1<<0) | MapNotify(1<<1) | StateNotify(1<<2);
    // selectAll: NewKeyboard; affectMap/map: KeySyms | ModifierMap; affectState/stateDetails: ModifierState.
    // Subscribe before XkbGetState so transitions around startup buffer in order instead of being missed.
    uint16_t map_mask = (uint16_t)(X11_XKB_KEY_SYMS_MASK | X11_XKB_MOD_MAP_MASK);
    struct {
        uint8_t major, minor;
        uint16_t len, dev, affect_which, clear, select_all, affect_map, map, affect_state, state_details;
    } sel_req = {
        qr->major_opcode, 1u, 5u, 0x0100u, 7u, 0u, 1u, map_mask, map_mask,
        X11_XKB_STATE_MOD_MASK, X11_XKB_STATE_MOD_MASK
    };
    _Static_assert(sizeof(sel_req) == 20u, "XkbSelectEvents size");
    const xcb_protocol_request_t smeta = { .count = 1u, .ext = &xkb_ext, .opcode = 1u, .isvoid = 1u };
    struct iovec sp[3] = { { 0 }, { 0 }, { &sel_req, sizeof(sel_req) } };
    xcb_void_cookie_t sc = { xcb_send_request(s->xcb, XCB_REQUEST_CHECKED, &sp[2], &smeta) };
    xcb_generic_error_t *serr = xcb_request_check(s->xcb, sc);
    if (!serr && !xcb_connection_has_error(s->xcb) && qr->first_event >= 64u && qr->first_event < 128u) s->x11_xkb_ev = qr->first_event;
    free(serr);
    if (s->x11_xkb_ev == 0u) return;
    struct { uint8_t major, minor; uint16_t len, dev, pad; } st_req = { qr->major_opcode, 4u, 2u, 0x0100u, 0u };
    _Static_assert(sizeof(st_req) == 8u, "XkbGetState size");
    const xcb_protocol_request_t stmeta = { .count = 1u, .ext = &xkb_ext, .opcode = 4u, .isvoid = 0u };
    struct iovec stp[3] = { { 0 }, { 0 }, { &st_req, sizeof(st_req) } };
    xcb_generic_error_t *sterr = NULL;
    uint8_t *strep = (uint8_t *)xcb_wait_for_reply(s->xcb, xcb_send_request(s->xcb, XCB_REQUEST_CHECKED, &stp[2], &stmeta), &sterr);
    if (!sterr && strep && strep[0] == 1u) {
        s->x11_xkb_core_dev = strep[1];
        s->x11_xkb_raw_mods = strep[8];
    }
    free(strep);
    free(sterr);
}

static uint8_t x11_xkb_mod_bit(struct xkb_keymap *map, const char *name) {
    if (!map) return 0u;
    xkb_mod_index_t idx = xkb_keymap_mod_get_index(map, name);
    return (idx != XKB_MOD_INVALID && idx < 8u) ? (uint8_t)(1u << idx) : 0u;
}

static void x11_install_xkb_map(LinuxShell *s, struct xkb_keymap *map, struct xkb_state *nst) {
    compose_reset(s);
    if (s->xkb_st) xkb_state_unref(s->xkb_st);
    if (s->xkb_map) xkb_keymap_unref(s->xkb_map);
    s->xkb_map = map;
    s->xkb_st = nst;
    uint8_t m_num = x11_xkb_mod_bit(map, XKB_MOD_NAME_NUM);
    uint8_t m_l3 = 0u, m_l5 = 0u;
    bool has_base_caps = false, has_shifted_caps = false, has_num_lock = false;
    struct xkb_state *probe = xkb_state_new(map);
    xkb_keycode_t lo = xkb_keymap_min_keycode(map);
    xkb_keycode_t hi = xkb_keymap_max_keycode(map);
    if (hi > 255u) hi = 255u;
    if (lo <= hi) {
        for (xkb_keycode_t kc = lo; kc <= hi; kc++) {
            xkb_layout_index_t nl = xkb_keymap_num_layouts_for_key(map, kc);
            for (xkb_layout_index_t lay = 0u; lay < nl; lay++) {
                xkb_level_index_t nv = xkb_keymap_num_levels_for_key(map, kc, lay);
                for (xkb_level_index_t lvl = 0u; lvl < nv; lvl++) {
                    const xkb_keysym_t *ls = NULL;
                    if (xkb_keymap_key_get_syms_by_level(map, kc, lay, lvl, &ls) != 1 || !ls) continue;
                    xkb_keysym_t sym = ls[0];
                    if (lay == 0u && sym == XKB_KEY_Num_Lock) has_num_lock = true;
                    else if (sym == XKB_KEY_Caps_Lock) {
                        if (lay == 0u && lvl == 0u) has_base_caps = true;
                        else if (lvl >= 1u) has_shifted_caps = true;
                    } else if (lvl == 0u && probe && (sym == XKB_KEY_ISO_Level3_Shift || sym == XKB_KEY_ISO_Level5_Shift)) {
                        xkb_state_update_mask(probe, 0u, 0u, 0u, 0u, 0u, lay);
                        (void)xkb_state_update_key(probe, kc, XKB_KEY_DOWN);
                        uint8_t bits = (uint8_t)(xkb_state_serialize_mods(probe, XKB_STATE_MODS_EFFECTIVE) & 0xF8u);
                        (void)xkb_state_update_key(probe, kc, XKB_KEY_UP);
                        if (sym == XKB_KEY_ISO_Level3_Shift) m_l3 |= bits;
                        else m_l5 |= bits;
                    }
                }
            }
        }
    }
    if (probe) xkb_state_unref(probe);
    s->x11_xkb_mod_num = has_num_lock ? m_num : 0u;
    s->x11_xkb_mod_level3 = m_l3;
    s->x11_xkb_mod_level5 = m_l5;
    s->x11_xkb_shifted_caps_only = has_shifted_caps && !has_base_caps;
}

static void x11_load_xkb_keymap(LinuxShell *s, bool initial) {
    if (!s || !s->xkb_ctx) return;
    if (s->xcb && s->xroot != XCB_WINDOW_NONE && s->xkb_rules_names != XCB_ATOM_NONE) {
        xcb_get_property_reply_t *r = xcb_get_property_reply(
            s->xcb, xcb_get_property(s->xcb, 0, s->xroot, s->xkb_rules_names, XCB_ATOM_STRING, 0u, 256u), NULL);
        if (r) {
            int rlen = xcb_get_property_value_length(r);
            const char *val = (const char *)xcb_get_property_value(r);
            if (x11_prop_reply_valid(r->type, XCB_ATOM_STRING, r->format, r->bytes_after, rlen, val != NULL, r->length)) {
                size_t ulen = (size_t)rlen;
                bool same = !initial && s->x11_xkb_names && (size_t)s->x11_xkb_names_len == ulen
                    && memcmp(s->x11_xkb_names, val, ulen) == 0;
                if (!same) {
                    char scratch[1024];
                    const char *parts[5];
                    if (x11_parse_xkb_rules_names(val, ulen, scratch, sizeof(scratch), parts)) {
                        struct xkb_rule_names rn = {
                            .rules = parts[0], .model = parts[1], .layout = parts[2],
                            .variant = parts[3], .options = parts[4],
                        };
                        struct xkb_keymap *map = xkb_keymap_new_from_names(s->xkb_ctx, &rn, XKB_KEYMAP_COMPILE_NO_FLAGS);
                        struct xkb_state *nst = map ? xkb_state_new(map) : NULL;
                        if (map && nst) {
                            x11_install_xkb_map(s, map, nst);
                            char *copy = (char *)malloc(ulen);
                            free(s->x11_xkb_names);
                            if (copy) {
                                memcpy(copy, val, ulen);
                                s->x11_xkb_names = copy;
                                s->x11_xkb_names_len = (uint16_t)ulen;
                            } else {
                                s->x11_xkb_names = NULL;
                                s->x11_xkb_names_len = 0u;
                            }
                        } else if (map) {
                            xkb_keymap_unref(map);
                        }
                    }
                }
            }
            free(r);
        }
    }
    if (initial && !s->xkb_st) {
        struct xkb_keymap *map = xkb_keymap_new_from_names(s->xkb_ctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (map) {
            struct xkb_state *nst = xkb_state_new(map);
            if (nst) {
                x11_install_xkb_map(s, map, nst);
            } else {
                xkb_keymap_unref(map);
            }
        }
    }
}

static void x11_keymap_refresh(LinuxShell *s, uint8_t req_first, uint8_t req_count, bool allow_full_retry) {
    uint8_t first = 0u, count = 0u, total = 0u;
    if (!s || !s->xcb || !x11_clamp_keycode_range(s->x11_min_kc, s->x11_max_kc, req_first, req_count, &first, &count, &total)) return;
    xcb_get_keyboard_mapping_reply_t *r = xcb_get_keyboard_mapping_reply(
        s->xcb, xcb_get_keyboard_mapping(s->xcb, first, count), NULL);
    if (!r) return;
    uint8_t per = r->keysyms_per_keycode;
    int slen = xcb_get_keyboard_mapping_keysyms_length(r);
    const xcb_keysym_t *syms = xcb_get_keyboard_mapping_keysyms(r);
    if (!x11_keymap_reply_valid(count, per, slen, syms != NULL, r->length)) {
        free(r);
        return;
    }
    if (!s->x11_syms || s->x11_syms_per_kc != per) {
        if (first != s->x11_min_kc || count != total) {
            free(r);
            if (allow_full_retry) x11_keymap_refresh(s, s->x11_min_kc, total, false);
            return;
        }
        xcb_keysym_t *next = (xcb_keysym_t *)calloc((size_t)total * (size_t)per, sizeof(xcb_keysym_t));
        if (!next) { free(r); return; }
        free(s->x11_syms);
        s->x11_syms = next;
        s->x11_syms_per_kc = per;
    }
    memcpy(s->x11_syms + (size_t)(first - s->x11_min_kc) * (size_t)per,
           syms, (size_t)count * (size_t)per * sizeof(xcb_keysym_t));
    free(r);
}

static xkb_keysym_t x11_row_base_sym(const xcb_keysym_t *row, uint8_t per) {
    if (row[0] != 0u) return row[0];
    return per > 1u ? row[1] : 0u;
}

static void x11_keymap_refresh_mods(LinuxShell *s) {
    if (!s) return;
    if (!s->xcb || !s->x11_syms || s->x11_syms_per_kc == 0u) {
        s->x11_mods_valid = false;
        s->x11_mods_dirty = false;
        s->x11_mod_num_lock = 0u;
        s->x11_mod_mode_switch = 0u;
        s->x11_mod_level3 = 0u;
        s->x11_mod_level5 = 0u;
        s->x11_mod_preserve = (uint8_t)(XCB_MOD_MASK_SHIFT | XCB_MOD_MASK_LOCK | XCB_MOD_MASK_CONTROL);
        s->x11_lock_mode = X11_LOCK_CAPS;
        s->x11_lock_map_empty = false;
        memset(s->x11_mod_kc_bits, 0, sizeof(s->x11_mod_kc_bits));
        return;
    }
    xcb_get_modifier_mapping_reply_t *mr = xcb_get_modifier_mapping_reply(
        s->xcb, xcb_get_modifier_mapping(s->xcb), NULL);
    if (!mr) { s->x11_mods_dirty = true; return; }
    uint8_t kpm = mr->keycodes_per_modifier;
    const xcb_keycode_t *kcs = xcb_get_modifier_mapping_keycodes(mr);
    int klen = xcb_get_modifier_mapping_keycodes_length(mr);
    if (!x11_modmap_reply_valid(kpm, klen, kcs != NULL, mr->length)) {
        s->x11_mods_dirty = true;
        free(mr);
        return;
    }
    uint8_t num_mask = 0u, mode_mask = 0u, lvl3_mask = 0u, lvl5_mask = 0u;
    uint8_t preserve = (uint8_t)(XCB_MOD_MASK_SHIFT | XCB_MOD_MASK_LOCK | XCB_MOD_MASK_CONTROL);
    uint8_t lock_mode = X11_LOCK_NONE;
    bool lock_has_kc = false;
    uint64_t mod_bits[4] = { 0uLL, 0uLL, 0uLL, 0uLL };
    if (kpm > 0u) {
        // Inspect Lock (mod=1) and Mod1..Mod5 (mod=3..7) using only Group 0's base symbol so
        // later-group symbols (e.g. `<RALT>` holding `ISO_Level3_Shift` in Group 2 of `us,de`)
        // cannot claim a keycode's global core modifier bit.
        for (uint32_t mod = 1u; mod < 8u; mod++) {
            if (mod == 2u) continue;
            uint8_t bit = (uint8_t)(1u << mod);
            for (uint32_t slot = 0u; slot < (uint32_t)kpm; slot++) {
                xcb_keycode_t kc = kcs[mod * (uint32_t)kpm + slot];
                if (kc < s->x11_min_kc || kc > s->x11_max_kc) continue;
                mod_bits[(uint32_t)kc >> 6u] |= 1uLL << ((uint32_t)kc & 63u);
                const xcb_keysym_t *row = s->x11_syms + (size_t)(kc - s->x11_min_kc) * (size_t)s->x11_syms_per_kc;
                if (mod == 1u) {
                    lock_has_kc = true;
                    uint32_t g0_cols = s->x11_syms_per_kc > 1u ? 2u : 1u;
                    for (uint32_t gcol = 0u; gcol < g0_cols; gcol++) {
                        xkb_keysym_t lsym = row[gcol];
                        if (lsym == XKB_KEY_Caps_Lock) lock_mode = X11_LOCK_CAPS;
                        else if (lsym == XKB_KEY_Shift_Lock && lock_mode == X11_LOCK_NONE) lock_mode = X11_LOCK_SHIFT;
                    }
                } else {
                    xkb_keysym_t sym = x11_row_base_sym(row, s->x11_syms_per_kc);
                    if (sym == XKB_KEY_Num_Lock) num_mask |= bit;
                    else if (sym == XKB_KEY_Mode_switch) mode_mask |= bit;
                    else if (sym == XKB_KEY_ISO_Level3_Shift) lvl3_mask |= bit;
                    else if (sym == XKB_KEY_ISO_Level5_Shift) lvl5_mask |= bit;
                    else if (sym == XKB_KEY_Alt_L || sym == XKB_KEY_Alt_R
                             || sym == XKB_KEY_Meta_L || sym == XKB_KEY_Meta_R
                             || sym == XKB_KEY_Super_L || sym == XKB_KEY_Super_R
                             || sym == XKB_KEY_Hyper_L || sym == XKB_KEY_Hyper_R) {
                        preserve |= bit;
                    }
                }
            }
        }
    }
    free(mr);
    s->x11_mods_valid = true;
    s->x11_mods_dirty = false;
    s->x11_mod_num_lock = num_mask;
    s->x11_mod_mode_switch = mode_mask;
    s->x11_mod_level3 = lvl3_mask;
    s->x11_mod_level5 = lvl5_mask;
    s->x11_mod_preserve = preserve;
    s->x11_lock_mode = lock_mode;
    s->x11_lock_map_empty = !lock_has_kc;
    memcpy(s->x11_mod_kc_bits, mod_bits, sizeof(s->x11_mod_kc_bits));
}

static bool x11_handle_keysym_change(LinuxShell *s, uint8_t first, uint8_t count) {
    if (!s || s->no_key || count == 0u) return false;
    bool was_empty = (s->x11_syms == NULL);
    x11_keymap_refresh(s, first, count, true);
    bool touches_mod = was_empty || !s->x11_mods_valid || s->x11_mods_dirty || count > 1u
        || (s->x11_mod_kc_bits[(uint32_t)first >> 6u] & (1uLL << ((uint32_t)first & 63u))) != 0uLL;
    if (touches_mod) x11_keymap_refresh_mods(s);
    if (count > 1u && s->xkb_ctx) x11_load_xkb_keymap(s, false);
    return touches_mod;
}

static bool x11_xkb_layout_base(
    struct xkb_keymap *map, xkb_keycode_t kc, xkb_layout_index_t lay,
    xkb_keysym_t *l0_out, xkb_keysym_t *l1_out, bool *one_level_out
) {
    *one_level_out = xkb_keymap_num_levels_for_key(map, kc, lay) <= 1u;
    const xkb_keysym_t *ls = NULL;
    int n0 = xkb_keymap_key_get_syms_by_level(map, kc, lay, 0u, &ls);
    if (n0 == 1 && ls) *l0_out = ls[0];
    ls = NULL;
    int n1 = xkb_keymap_key_get_syms_by_level(map, kc, lay, 1u, &ls);
    if (n1 == 1 && ls) *l1_out = ls[0];
    return (n0 == 0 || n0 == 1) && (n1 == 0 || n1 == 1);
}

static xkb_keysym_t x11_lookup_core_keysym(const LinuxShell *s, xcb_keycode_t detail, uint16_t state, xkb_keysym_t xkb_sym, bool *override_out) {
    if (override_out) *override_out = false;
    if (!s || !s->x11_syms || s->x11_syms_per_kc == 0u || detail < s->x11_min_kc || detail > s->x11_max_kc) {
        return XKB_KEY_NoSymbol;
    }
    xkb_keysym_t xkb_l0 = XKB_KEY_NoSymbol, xkb_l1 = XKB_KEY_NoSymbol;
    xkb_keysym_t g0_l0 = XKB_KEY_NoSymbol, g0_l1 = XKB_KEY_NoSymbol;
    bool has_xkb_lay = false, has_xkb_base = false, xkb_one_level = false;
    bool has_g0 = false, g0_one_level = false;
    uint8_t lvl3_mask = 0u;
    if (s->xkb_map && s->xkb_st) {
        xkb_layout_index_t lay = xkb_state_key_get_layout(s->xkb_st, detail);
        has_xkb_lay = (lay != XKB_LAYOUT_INVALID);
        if (has_xkb_lay) {
            has_xkb_base = x11_xkb_layout_base(s->xkb_map, detail, lay, &xkb_l0, &xkb_l1, &xkb_one_level);
            xkb_level_index_t lvl = xkb_state_key_get_level(s->xkb_st, detail, lay);
            if (lvl != XKB_LEVEL_INVALID && lvl >= 2u) {
                lvl3_mask = (uint8_t)(s->x11_mod_level3 | s->x11_mod_level5);
            }
        }
        if (lay == 0u) {
            has_g0 = has_xkb_base;
            g0_one_level = xkb_one_level;
            g0_l0 = xkb_l0;
            g0_l1 = xkb_l1;
        } else if (xkb_keymap_num_layouts_for_key(s->xkb_map, detail) > 0u) {
            has_g0 = x11_xkb_layout_base(s->xkb_map, detail, 0u, &g0_l0, &g0_l1, &g0_one_level);
        }
    }
    uint8_t eff_num = s->x11_mods_valid
        ? x11_prefer_unpreserved(s->x11_mod_num_lock, s->x11_xkb_mod_num, s->x11_mod_preserve)
        : s->x11_mod_num_lock;
    uint8_t lock_mode = x11_effective_lock_mode(s->x11_mods_valid, s->x11_lock_mode, s->x11_has_xkb, s->x11_lock_map_empty, s->x11_xkb_shifted_caps_only);
    const xcb_keysym_t *row = s->x11_syms + (size_t)(detail - s->x11_min_kc) * (size_t)s->x11_syms_per_kc;
    return x11_core_keysym_pick(row, s->x11_syms_per_kc, state,
                                eff_num, s->x11_mod_mode_switch, lock_mode,
                                s->x11_has_xkb, xkb_sym,
                                has_xkb_lay, has_xkb_base, xkb_l0, xkb_l1, xkb_one_level,
                                has_g0, g0_l0, g0_l1, g0_one_level, lvl3_mask,
                                xkb_keysym_to_lower, xkb_keysym_to_upper, override_out);
}

#define X11_RESOURCE_MANAGER_MAX (256u * 1024u)

static inline uint16_t x11_window_dim_px(uint32_t pt, float eff_scale, uint16_t min_px) {
    float es = (isfinite(eff_scale) && eff_scale > 0.0f) ? eff_scale : 1.0f;
    float px = roundf((float)pt * es);
    if (!isfinite(px) || px >= 65535.0f) return 65535u;
    if (px <= (float)min_px) return min_px;
    return (uint16_t)px;
}

// Locale-independent positive decimal parser (no NUL termination required).
static inline bool x11_parse_dpi_value(const char *s, size_t len, double *out) {
    size_t i = 0u;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    double val = 0.0;
    size_t int_digits = 0u;
    while (i < len && s[i] >= '0' && s[i] <= '9') {
        if (val < 1e6) val = val * 10.0 + (double)(s[i] - '0');
        int_digits++;
        i++;
    }
    size_t frac_digits = 0u;
    if (i < len && s[i] == '.') {
        i++;
        double place = 0.1;
        while (i < len && s[i] >= '0' && s[i] <= '9') {
            if (place > 1e-9) {
                val += (double)(s[i] - '0') * place;
                place *= 0.1;
            }
            frac_digits++;
            i++;
        }
    }
    if (int_digits == 0u && frac_digits == 0u) return false;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i != len || !isfinite(val) || val <= 0.0) return false;
    *out = val;
    return true;
}

// Reads `Xft.dpi` from an X11 RESOURCE_MANAGER STRING property and maps it to [1.0, 4.0],
// matching Wayland's display scale bounds. The last `Xft.dpi` entry wins; invalid entries
// fall back to 1.0.
static inline float x11_parse_xft_dpi_scale(const char *data, size_t len) {
    if (!data || len == 0u) return 1.0f;
    while (len > 0u && data[len - 1u] == '\0') len--;
    if (len == 0u || memchr(data, '\0', len) != NULL) return 1.0f;
    static const char key[] = "Xft.dpi";
    const size_t key_len = sizeof(key) - 1u;
    float scale = 1.0f;
    bool continued = false;
    size_t pos = 0u;
    while (pos < len) {
        size_t line_start = pos;
        while (pos < len && data[pos] != '\n') pos++;
        size_t line_end = pos;
        if (pos < len && data[pos] == '\n') pos++;
        size_t trim = line_end;
        if (trim > line_start && data[trim - 1u] == '\r') trim--;
        size_t bs = 0u;
        while (bs < trim - line_start && data[trim - 1u - bs] == '\\') bs++;
        bool next_continued = (bs & 1u) != 0u;
        if (!continued) {
            size_t i = line_start;
            while (i < trim && (data[i] == ' ' || data[i] == '\t')) i++;
            if (i < trim && data[i] == '!') {
                // Xrm comment lines do not continue across trailing backslashes.
                next_continued = false;
            } else if (trim - i > key_len && memcmp(data + i, key, key_len) == 0) {
                i += key_len;
                while (i < trim && (data[i] == ' ' || data[i] == '\t')) i++;
                if (i < trim && data[i] == ':') {
                    double dpi = 0.0;
                    const char *val = data + i + 1u;
                    size_t vlen = trim - (i + 1u);
                    if (!next_continued && x11_parse_dpi_value(val, vlen, &dpi)) {
                        float sc = (float)(dpi / 96.0);
                        scale = (!isfinite(sc) || sc < 1.0f) ? 1.0f : (sc > 4.0f ? 4.0f : sc);
                    } else {
                        scale = 1.0f;
                    }
                }
            }
        }
        continued = next_continued;
    }
    return scale;
}

static float x11_read_display_scale(xcb_connection_t *xcb, xcb_window_t root) {
    if (!xcb || root == XCB_WINDOW_NONE) return 1.0f;
    xcb_get_property_reply_t *r = xcb_get_property_reply(
        xcb, xcb_get_property(xcb, 0, root, XCB_ATOM_RESOURCE_MANAGER, XCB_ATOM_STRING,
                              0u, X11_RESOURCE_MANAGER_MAX / 4u),
        NULL);
    if (!r) return 1.0f;
    float scale = 1.0f;
    if (r->type == XCB_ATOM_STRING && r->format == 8u && r->bytes_after == 0u) {
        int rlen = xcb_get_property_value_length(r);
        const char *val = (const char *)xcb_get_property_value(r);
        if (val && rlen > 0 && (uint64_t)rlen <= (uint64_t)r->length * 4uLL) {
            scale = x11_parse_xft_dpi_scale(val, (size_t)rlen);
        }
    }
    free(r);
    return scale;
}

static xcb_visualid_t x11_argb_visual(xcb_screen_t *screen) {
    for (xcb_depth_iterator_t d = xcb_screen_allowed_depths_iterator(screen); d.rem; xcb_depth_next(&d)) {
        if (d.data->depth != 32) continue;
        for (xcb_visualtype_iterator_t v = xcb_depth_visuals_iterator(d.data); v.rem; xcb_visualtype_next(&v)) {
            if (v.data->_class == XCB_VISUAL_CLASS_TRUE_COLOR && v.data->red_mask == 0xff0000 &&
                v.data->green_mask == 0xff00 && v.data->blue_mask == 0xff) return v.data->visual_id;
        }
    }
    return XCB_NONE;
}

static bool x11_create_window(LinuxShell *s, xcb_screen_t *scr, uint32_t events, bool override_redirect, xcb_visualid_t argb) {
    uint32_t mask = XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK;
    xcb_create_window_value_list_t attrs = {
        .background_pixel = argb ? 0 : scr->black_pixel,
        .border_pixel = 0,
        .override_redirect = override_redirect,
        .event_mask = events,
    };
    if (override_redirect) mask |= XCB_CW_OVERRIDE_REDIRECT;
    if (argb) {
        // A different depth can't inherit the root's border pixmap or colormap.
        mask |= XCB_CW_BORDER_PIXEL | XCB_CW_COLORMAP;
        attrs.colormap = xcb_generate_id(s->xcb);
        xcb_generic_error_t *err = xcb_request_check(s->xcb, xcb_create_colormap_checked(
            s->xcb, XCB_COLORMAP_ALLOC_NONE, attrs.colormap, scr->root, argb));
        if (err) { free(err); return false; }
    }
    float es = effective_scale(s);
    uint16_t pw = x11_window_dim_px(s->w_pt, es, 1u);
    uint16_t ph = x11_window_dim_px(s->h_pt, es, 1u);
    xcb_window_t win = xcb_generate_id(s->xcb);
    xcb_generic_error_t *err = xcb_request_check(s->xcb, xcb_create_window_aux_checked(
        s->xcb, argb ? 32 : XCB_COPY_FROM_PARENT, win, scr->root, 0, 0, pw, ph,
        0, XCB_WINDOW_CLASS_INPUT_OUTPUT, argb ? argb : scr->root_visual, mask, &attrs));
    if (err || xcb_connection_has_error(s->xcb)) {
        free(err);
        if (attrs.colormap) xcb_free_colormap(s->xcb, attrs.colormap);
        return false;
    }
    s->xwin = win;
    s->x11_argb_colormap = attrs.colormap;
    return true;
}

enum { X11_ABOVE_DEFAULT = 0u, X11_ABOVE_OFF = 1u, X11_ABOVE_ON = 2u };
enum { X11_WITHDRAW_IDLE = 0u, X11_WITHDRAW_PENDING = 1u, X11_WITHDRAW_SHOW_PENDING = 2u };
#define X11_WITHDRAW_TIMEOUT_NS 250000000uLL
#define X11_NET_WM_STATE_MAX_ATOMS 256u

static bool x11_seq_at_least(uint32_t seq, uint32_t since) {
    return ((uint32_t)(seq - since) & 0x80000000u) == 0u;
}

static void x11_send_net_wm_state(LinuxShell *s, uint32_t action, xcb_atom_t atom) {
    if (s->xroot == XCB_WINDOW_NONE) return;
    xcb_client_message_event_t cm;
    memset(&cm, 0, sizeof(cm));
    cm.response_type = XCB_CLIENT_MESSAGE;
    cm.format = 32u;
    cm.window = s->xwin;
    cm.type = s->net_state;
    cm.data.data32[0] = action;
    cm.data.data32[1] = atom;
    cm.data.data32[3] = 1u;
    xcb_send_event(s->xcb, 0, s->xroot,
                   XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                   (const char *)&cm);
}

static bool x11_want_above(const LinuxShell *s) {
    if (s->x11_above_mode == X11_ABOVE_ON) return true;
    if (s->x11_above_mode == X11_ABOVE_OFF) return false;
    return s->no_key || s->is_overlay || s->is_panel;
}

static uint32_t x11_write_wm_state_prop(LinuxShell *s, xcb_atom_t states[3]) {
    if (s->net_state == XCB_ATOM_NONE) return 0u;
    uint32_t sn = 0u;
    if (x11_want_above(s) && s->net_above != XCB_ATOM_NONE) states[sn++] = s->net_above;
    if ((s->no_key || s->is_overlay || s->is_panel) && s->net_sticky != XCB_ATOM_NONE) {
        states[sn++] = s->net_sticky;
    }
    if (s->fullscreen && s->net_full != XCB_ATOM_NONE) states[sn++] = s->net_full;
    if (sn > 0u) {
        xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin,
                            s->net_state, XCB_ATOM_ATOM, 32u, sn, states);
    } else {
        xcb_delete_property(s->xcb, s->xwin, s->net_state);
    }
    return sn;
}

static void x11_map_with_state(LinuxShell *s) {
    xcb_atom_t states[3];
    uint32_t sn = x11_write_wm_state_prop(s, states);
    xcb_void_cookie_t mc = xcb_map_window(s->xcb, s->xwin);
    s->x11_map_seq = (uint32_t)mc.sequence;
    // Follow the map with one idempotent _NET_WM_STATE_ADD (1) message per atom for managed
    // windows (covers timeout fallback or WMs applying EWMH state via client messages).
    if (!(s->no_key || s->is_overlay)) {
        for (uint32_t i = 0u; i < sn; i++) x11_send_net_wm_state(s, 1u, states[i]);
    }
    xcb_flush(s->xcb);
}

static bool x11_can_sync_wm_state(const LinuxShell *s) {
    return !s->dead && ui_shell_core_is_visible(&s->core)
        && s->x11_withdraw_state == X11_WITHDRAW_IDLE;
}

static void x11_observe_fullscreen(LinuxShell *s, bool full) {
    // Only a change is news: a notification sent before a fullscreen request repeats the old
    // state, matching Wayland's acked_full.
    if (s->x11_acked_full != full) {
        s->x11_acked_full = full;
        s->fullscreen = full;
    }
}

static void x11_sync_net_wm_state(LinuxShell *s) {
    if (!s->xcb || !s->xwin || s->net_state == XCB_ATOM_NONE || s->net_full == XCB_ATOM_NONE) {
        return;
    }
    xcb_get_property_reply_t *r = xcb_get_property_reply(
        s->xcb, xcb_get_property(s->xcb, 0, s->xwin, s->net_state,
                                 XCB_ATOM_ATOM, 0u, X11_NET_WM_STATE_MAX_ATOMS), NULL);
    if (!r) {
        if (xcb_connection_has_error(s->xcb)) shell_die(s);
        return;
    }
    if (r->type == XCB_ATOM_NONE) {
        free(r);
        x11_observe_fullscreen(s, false);
        return;
    }
    if (r->type == XCB_ATOM_ATOM && r->format == 32u
        && r->value_len <= r->length && r->value_len <= X11_NET_WM_STATE_MAX_ATOMS) {
        const uint8_t *raw = (const uint8_t *)xcb_get_property_value(r);
        if (r->value_len == 0u || raw) {
            bool found = false;
            for (uint32_t i = 0u; i < r->value_len; i++) {
                xcb_atom_t atom = XCB_ATOM_NONE;
                memcpy(&atom, raw + (size_t)i * sizeof(atom), sizeof(atom));
                if (atom == s->net_full) {
                    found = true;
                    break;
                }
            }
            if (found || r->bytes_after == 0u) x11_observe_fullscreen(s, found);
        }
    }
    free(r);
}

static bool x11_wm_state_withdrawn(LinuxShell *s) {
    xcb_get_property_reply_t *r = xcb_get_property_reply(
        s->xcb, xcb_get_property(s->xcb, 0, s->xwin, s->wm_state,
                                 XCB_GET_PROPERTY_TYPE_ANY, 0u, 2u), NULL);
    if (!r) {
        if (xcb_connection_has_error(s->xcb)) {
            s->x11_withdraw_state = X11_WITHDRAW_IDLE;
            s->x11_withdraw_deadline_ns = 0uLL;
            shell_die(s);
        }
        return false;
    }
    bool done = (r->type == XCB_ATOM_NONE);
    if (!done && r->type == s->wm_state && r->format == 32u
        && r->length >= 1u && r->value_len >= 1u) {
        const void *val = xcb_get_property_value(r);
        if (val) {
            uint32_t st = 0u;
            memcpy(&st, val, sizeof(st));
            done = (st == 0u); // ICCCM 4.1.3.1 WithdrawnState
        }
    }
    free(r);
    return done;
}

static void x11_finish_withdraw(LinuxShell *s) {
    bool want_show = (s->x11_withdraw_state == X11_WITHDRAW_SHOW_PENDING);
    s->x11_withdraw_state = X11_WITHDRAW_IDLE;
    s->x11_withdraw_deadline_ns = 0uLL;
    if (want_show && !s->dead && s->xcb && s->xwin && ui_shell_core_is_visible(&s->core)) {
        x11_map_with_state(s);
    }
}

UI_LINUX_INTERNAL bool open_x11(LinuxShell *s) {
    int screen_num = 0;
    s->xcb = xcb_connect(NULL, &screen_num);
    if (!s->xcb || xcb_connection_has_error(s->xcb)) return false;
    s->scale = 1.0f;
    const xcb_setup_t *setup = xcb_get_setup(s->xcb);
    if (!setup) return false;
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(setup);
    xcb_window_t root0 = (it.rem && it.data) ? it.data->root : XCB_WINDOW_NONE;
    for (int i = 0; i < screen_num && it.rem; i++) xcb_screen_next(&it);
    xcb_screen_t *scr = it.data;
    if (!scr) return false;
    s->xroot = scr->root;
    s->scale = x11_read_display_scale(s->xcb, root0);
    s->xscr_w = scr->width_in_pixels;
    s->xscr_h = scr->height_in_pixels;
    s->x11_min_kc = setup->min_keycode;
    s->x11_max_kc = setup->max_keycode;
    x11_init_xkb_ext(s);
    s->xkb_rules_names = intern(s->xcb, "_XKB_RULES_NAMES");
    if (!s->no_key && s->xkb_rules_names != XCB_ATOM_NONE) {
        // Per-client mask: `setxkbmap` writes `_XKB_RULES_NAMES` after map notification fires.
        uint32_t root_mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
        xcb_change_window_attributes(s->xcb, s->xroot, XCB_CW_EVENT_MASK, &root_mask);
    }
    if (s->xkb_ctx) x11_load_xkb_keymap(s, true);
    if (!s->no_key && s->x11_min_kc >= 8u && s->x11_max_kc >= s->x11_min_kc) {
        x11_keymap_refresh(s, s->x11_min_kc, (uint8_t)(s->x11_max_kc - s->x11_min_kc + 1u), false);
        x11_keymap_refresh_mods(s);
    }
    uint32_t ev_mask = XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE;
    if (!s->no_key) ev_mask |= XCB_EVENT_MASK_KEY_PRESS | XCB_EVENT_MASK_KEY_RELEASE | XCB_EVENT_MASK_FOCUS_CHANGE;
    if (!s->ignores_mouse) {
        ev_mask |= XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE
                 | XCB_EVENT_MASK_POINTER_MOTION | XCB_EVENT_MASK_LEAVE_WINDOW;
    }
    bool override_redirect = s->no_key || s->is_overlay;
    xcb_visualid_t argb = s->is_panel ? x11_argb_visual(scr) : XCB_NONE;
    bool created = argb && x11_create_window(s, scr, ev_mask, override_redirect, argb);
    if (!created && !x11_create_window(s, scr, ev_mask, override_redirect, XCB_NONE)) return false;
    uint32_t tlen = (uint32_t)strlen(s->title);
    xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, tlen, s->title);
    xcb_atom_t net_wm_name = intern(s->xcb, "_NET_WM_NAME");
    xcb_atom_t utf8_str = intern(s->xcb, "UTF8_STRING");
    if (net_wm_name != XCB_ATOM_NONE && utf8_str != XCB_ATOM_NONE) {
        xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin, net_wm_name, utf8_str, 8, tlen, s->title);
    }
    s->wm_protocols = intern(s->xcb, "WM_PROTOCOLS");
    s->wm_delete = intern(s->xcb, "WM_DELETE_WINDOW");
    s->net_state = intern(s->xcb, "_NET_WM_STATE");
    s->net_full = intern(s->xcb, "_NET_WM_STATE_FULLSCREEN");
    s->net_above = intern(s->xcb, "_NET_WM_STATE_ABOVE");
    s->net_workarea = intern(s->xcb, "_NET_WORKAREA");
    s->wm_state = intern(s->xcb, "WM_STATE");
    X11ClipState *cs = x11_clip_acquire(s);
    if (cs) {
        xcb_atom_t clip_atom = intern(s->xcb, "CLIPBOARD");
        pthread_mutex_lock(&g_x11_clip_mu);
        cs->atom_clipboard = clip_atom;
        pthread_mutex_unlock(&g_x11_clip_mu);
        cs->atom_targets = intern(s->xcb, "TARGETS");
        cs->atom_utf8 = utf8_str;
        cs->atom_text_plain_utf8 = intern(s->xcb, "text/plain;charset=utf-8");
        cs->atom_text_plain = intern(s->xcb, "text/plain");
        cs->atom_prop = intern(s->xcb, "BLOOD_UI_CLIPBOARD");
        cs->atom_incr = intern(s->xcb, "INCR");
    }
    if (s->wm_protocols != XCB_ATOM_NONE && s->wm_delete != XCB_ATOM_NONE) {
        xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin, s->wm_protocols, XCB_ATOM_ATOM, 32, 1, &s->wm_delete);
    }
    if (override_redirect || s->is_panel) {
        const char *type_name = override_redirect ? "_NET_WM_WINDOW_TYPE_NOTIFICATION"
                              : (!s->activating ? "_NET_WM_WINDOW_TYPE_UTILITY" : NULL);
        if (type_name) {
            xcb_atom_t wm_type = intern(s->xcb, "_NET_WM_WINDOW_TYPE");
            xcb_atom_t kind_atom = intern(s->xcb, type_name);
            if (wm_type != XCB_ATOM_NONE && kind_atom != XCB_ATOM_NONE) {
                xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin, wm_type, XCB_ATOM_ATOM, 32, 1, &kind_atom);
            }
        }
        s->net_sticky = intern(s->xcb, "_NET_WM_STATE_STICKY");
        xcb_atom_t states[3];
        (void)x11_write_wm_state_prop(s, states);
    }
    x11_set_identity(s);
    if (ui_shell_core_is_visible(&s->core)) {
        xcb_void_cookie_t mc = xcb_map_window(s->xcb, s->xwin);
        s->x11_map_seq = (uint32_t)mc.sequence;
    }
    xcb_flush(s->xcb);
    UiSurface sd = { .kind = UI_SURFACE_XCB, .display = s->xcb, .xcb_window = s->xwin };
    s->gpu = ui_gpu_create(&sd, s->w_pt, s->h_pt, s->scale);
    s->kind = UI_SURFACE_XCB;
    return s->gpu != NULL;
}

// Keys and pointers carry the same core state. Only the low byte holds modifiers.
static uint8_t x11_state_mods(const LinuxShell *s, uint16_t state) {
    uint8_t mods = (uint8_t)(state & 0xFFu);
    if (!s->x11_mods_valid || !s->xkb_map) return mods;
    const uint8_t live[3] = { s->x11_mod_num_lock, s->x11_mod_level3, s->x11_mod_level5 };
    const uint8_t xkb[3] = { s->x11_xkb_mod_num, s->x11_xkb_mod_level3, s->x11_xkb_mod_level5 };
    uint8_t lock = x11_effective_lock_mode(s->x11_mods_valid, s->x11_lock_mode, s->x11_has_xkb,
                                           s->x11_lock_map_empty, s->x11_xkb_shifted_caps_only);
    return x11_translate_xkb_mods(mods, live, xkb, s->x11_mod_preserve, lock);
}

// Use the event's snapshot without changing the keyboard state on every motion.
static uint32_t x11_pointer_mods(const LinuxShell *s, uint16_t state) {
    uint8_t mods = x11_state_mods(s, state);
    return ((mods & XCB_MOD_MASK_CONTROL) ? MOD_PRIMARY : 0u)
         | ((mods & XCB_MOD_MASK_SHIFT) ? MOD_SHIFT : 0u)
         | ((mods & XCB_MOD_MASK_1) ? MOD_ALT : 0u)
         | ((mods & XCB_MOD_MASK_4) ? MOD_SUPER : 0u);
}

static void x11_emit_mods(LinuxShell *s, uint32_t mods) {
    if (mods == s->x11_last_mods) return;
    s->x11_last_mods = mods;
    ui_linux_push(s, (HostEvent){ .kind = EV_MODS, .mods = mods, .t_ns = mono_ns() });
}

static inline bool x11_button_code(uint8_t detail, uint32_t *out) {
    switch (detail) {
        case 1u: *out = UI_BUTTON_LEFT; return true;
        case 3u: *out = UI_BUTTON_RIGHT; return true;
        case 2u: *out = UI_BUTTON_MIDDLE; return true;
        default: return false;
    }
}

UI_LINUX_INTERNAL void pump_x11(LinuxShell *s) {
    X11ClipState *cs = x11_clip_find(s);
    xcb_generic_event_t *ev;
    bool exposed = false;
    while ((ev = xcb_poll_for_event(s->xcb)) != NULL) {
        uint8_t type = ev->response_type & 0x7Fu;
        bool synthetic = (ev->response_type & 0x80u) != 0u;
        if (type == XCB_CLIENT_MESSAGE) {
            const xcb_client_message_event_t *cm = (const xcb_client_message_event_t *)ev;
            if (s->wm_protocols != XCB_ATOM_NONE && s->wm_delete != XCB_ATOM_NONE
                && cm->type == s->wm_protocols && cm->data.data32[0] == s->wm_delete) {
                ui_linux_push(s, (HostEvent){ .kind = EV_QUIT, .t_ns = mono_ns() });
            }
        } else if (type == XCB_CONFIGURE_NOTIFY) {
            const xcb_configure_notify_event_t *cn = (const xcb_configure_notify_event_t *)ev;
            uint32_t nw = 0u, nh = 0u;
            // Keep WM_NORMAL_HINTS PMinSize advisory: ConfigureNotify carries the real X11 drawable
            // size, so clamping up would diverge the wgpu swapchain on tiling WMs or small displays.
            if (x11_configure_size_pt(cn->width, cn->height, effective_scale(s), &nw, &nh)) {
                set_size(s, nw, nh);
            }
        } else if (type == XCB_KEY_PRESS) {
            const xcb_key_press_event_t *kp = (const xcb_key_press_event_t *)ev;
            bool is_rep = x11_repeat_consume_press(
                &s->x11_has_rel, s->x11_last_rel_detail, s->x11_last_rel_time,
                synthetic, (uint8_t)kp->detail, (uint32_t)kp->time, (uint32_t)XCB_CURRENT_TIME);
            if (!s->no_key && s->xkb_st) {
                uint32_t eff_group = x11_effective_group(kp->state, s->x11_has_xkb, s->x11_mod_mode_switch);
                xkb_state_update_mask(s->xkb_st, x11_state_mods(s, kp->state), 0, 0, 0, 0, eff_group);
                xkb_keysym_t xkb_sym = xkb_state_key_get_one_sym(s->xkb_st, kp->detail);
                bool core_override = false;
                xkb_keysym_t core_sym = x11_lookup_core_keysym(s, kp->detail, kp->state, xkb_sym, &core_override);
                if (core_override) {
                    if (core_sym != XKB_KEY_NoSymbol) {
                        key_down_sym_repeat(s, core_sym, xkb_keysym_to_utf32(core_sym), is_rep);
                    }
                } else {
                    key_down_repeat(s, kp->detail, is_rep);
                }
            }
        } else if (type == XCB_KEY_RELEASE) {
            const xcb_key_release_event_t *kr = (const xcb_key_release_event_t *)ev;
            x11_repeat_record_release(
                &s->x11_has_rel, &s->x11_last_rel_detail, &s->x11_last_rel_time,
                s->no_key, synthetic, (uint8_t)kr->detail, (uint32_t)kr->time, (uint32_t)XCB_CURRENT_TIME);
        } else if (type == XCB_FOCUS_IN || type == XCB_FOCUS_OUT) {
            s->x11_has_rel = false;
            compose_reset(s);
            // A transient grab/ungrab (menu, WM key grab) or pointer-only focus moves no window
            // focus; WHILE_GRABBED carries a real focus change issued during a WM key grab.
            const xcb_focus_in_event_t *fe = (const xcb_focus_in_event_t *)ev;
            if (!s->no_key
                && (fe->mode == XCB_NOTIFY_MODE_NORMAL || fe->mode == XCB_NOTIFY_MODE_WHILE_GRABBED)
                && fe->detail != XCB_NOTIFY_DETAIL_POINTER) {
                bool was_focused = s->focused;
                if (was_focused && type == XCB_FOCUS_OUT) {
                    x11_emit_mods(s, 0u);
                }
                set_focus(s, type == XCB_FOCUS_IN);
                if (!was_focused && s->focused && s->x11_xkb_ev != 0u) {
                    x11_emit_mods(s, x11_pointer_mods(s, s->x11_xkb_raw_mods));
                }
            }
        } else if (type == XCB_MOTION_NOTIFY) {
            if (!s->ignores_mouse) {
                const xcb_motion_notify_event_t *mn = (const xcb_motion_notify_event_t *)ev;
                push_point(s, EV_MOVE, x11_pointer_mods(s, mn->state),
                           mn->event_x / effective_scale(s), mn->event_y / effective_scale(s));
            }
        } else if (type == XCB_LEAVE_NOTIFY) {
            if (!s->ignores_mouse) {
                const xcb_leave_notify_event_t *ln = (const xcb_leave_notify_event_t *)ev;
                // Keep drags on button 1 intact; X11 sends UNGRAB if release lands outside.
                // Skip GRAB (e.g. click-to-focus replay) and child-window (INFERIOR) crossings.
                if (ln->event == s->xwin
                    && ln->detail != XCB_NOTIFY_DETAIL_INFERIOR
                    && (ln->mode == XCB_NOTIFY_MODE_UNGRAB
                        || (ln->mode == XCB_NOTIFY_MODE_NORMAL
                            && ((uint32_t)ln->state & XCB_BUTTON_MASK_1) == 0u))) {
                    push_point(s, EV_MOVE, x11_pointer_mods(s, ln->state), -1.0, -1.0);
                }
            }
        } else if (type == XCB_BUTTON_PRESS || type == XCB_BUTTON_RELEASE) {
            if (!s->ignores_mouse) {
                const xcb_button_press_event_t *bp = (const xcb_button_press_event_t *)ev;
                uint32_t btn = 0u;
                if (x11_button_code(bp->detail, &btn)) {
                    push_point(s, type == XCB_BUTTON_PRESS ? EV_DOWN : EV_UP, x11_pointer_mods(s, bp->state) | (btn << UI_BUTTON_SHIFT),
                        bp->event_x / effective_scale(s), bp->event_y / effective_scale(s));
                } else if (type == XCB_BUTTON_PRESS && (bp->detail == 4 || bp->detail == 5)) {
                    // EV_SCROLL carries no point; emit EV_MOVE first with the same timestamp so
                    // the wheel hits the event's logical position with no tick in between.
                    uint32_t mods = x11_pointer_mods(s, bp->state);
                    float es = effective_scale(s);
                    uint64_t ts = mono_ns();
                    ui_linux_push(s, (HostEvent){ .kind = EV_MOVE, .mods = mods,
                                                  .a = clamp_fp16(bp->event_x / es),
                                                  .b = clamp_fp16(bp->event_y / es), .t_ns = ts });
                    ui_linux_push(s, (HostEvent){ .kind = EV_SCROLL, .mods = mods | UI_WHEEL_NOTCH,
                                                  .b = (bp->detail == 4 ? 120 : -120) * 16, .t_ns = ts });
                }
            }
        } else if (type == XCB_SELECTION_CLEAR) {
            const xcb_selection_clear_event_t *sc = (const xcb_selection_clear_event_t *)ev;
            if (cs && cs->atom_clipboard != XCB_ATOM_NONE && sc->selection == cs->atom_clipboard) {
                pthread_mutex_lock(&g_x11_clip_mu);
                cs->owns_sel = false;
                cs->has_local = false;
                free(cs->buf);
                cs->buf = NULL;
                cs->len = 0u;
                pthread_mutex_unlock(&g_x11_clip_mu);
                x11_clip_clear_pend(cs);
            }
        } else if (type == XCB_SELECTION_REQUEST) {
            x11_clip_handle_request(s, cs, (const xcb_selection_request_event_t *)ev);
        } else if (type == XCB_SELECTION_NOTIFY) {
            const xcb_selection_notify_event_t *sn = (const xcb_selection_notify_event_t *)ev;
            if (cs && cs->reading && sn->selection == cs->atom_clipboard && sn->requestor == s->xwin && sn->target == cs->read_target) {
                if (sn->property == XCB_ATOM_NONE) {
                    cs->read_done = true;
                    cs->read_ok = false;
                } else {
                    x11_clip_read_prop(s, cs, sn->property);
                }
            }
        } else if (type == XCB_PROPERTY_NOTIFY) {
            const xcb_property_notify_event_t *pn = (const xcb_property_notify_event_t *)ev;
            if (cs && cs->reading && cs->read_incr && pn->window == s->xwin && pn->atom == cs->atom_prop && pn->state == XCB_PROPERTY_NEW_VALUE) {
                x11_clip_read_prop(s, cs, cs->atom_prop);
            } else if (!s->no_key && s->xkb_ctx && s->xkb_rules_names != XCB_ATOM_NONE
                       && pn->window == s->xroot && pn->atom == s->xkb_rules_names
                       && pn->state == XCB_PROPERTY_NEW_VALUE) {
                x11_load_xkb_keymap(s, false);
            } else if (s->x11_withdraw_state != X11_WITHDRAW_IDLE && !synthetic
                       && s->wm_state != XCB_ATOM_NONE
                       && pn->window == s->xwin && pn->atom == s->wm_state
                       && x11_seq_at_least(ev->full_sequence, s->x11_withdraw_seq)) {
                if (pn->state == XCB_PROPERTY_DELETE
                    || (pn->state == XCB_PROPERTY_NEW_VALUE && x11_wm_state_withdrawn(s))) {
                    x11_finish_withdraw(s);
                }
            } else if (!synthetic && s->x11_mapped && x11_can_sync_wm_state(s)
                       && s->net_state != XCB_ATOM_NONE && s->net_full != XCB_ATOM_NONE
                       && pn->window == s->xwin && pn->atom == s->net_state) {
                if (pn->state == XCB_PROPERTY_DELETE) {
                    x11_observe_fullscreen(s, false);
                } else if (pn->state == XCB_PROPERTY_NEW_VALUE) {
                    x11_sync_net_wm_state(s);
                }
            }
        } else if (type == XCB_EXPOSE) {
            const xcb_expose_event_t *ex = (const xcb_expose_event_t *)ev;
            if (ex->window == s->xwin && ex->count == 0u) exposed = true;
        } else if (type == XCB_MAP_NOTIFY) {
            const xcb_map_notify_event_t *mn = (const xcb_map_notify_event_t *)ev;
            if (mn->window == s->xwin) {
                exposed = true;
                if (!synthetic && x11_can_sync_wm_state(s)
                    && (s->x11_mapped || x11_seq_at_least(ev->full_sequence, s->x11_map_seq))) {
                    s->x11_mapped = true;
                    x11_sync_net_wm_state(s);
                }
            }
        } else if (s->x11_xkb_ev != 0u && type == s->x11_xkb_ev && !s->no_key) {
            // XKB MapNotify/NewKeyboardNotify carry only the changed range, not the keysym payload
            // at send time: refresh immediately so persistent remaps, layout switches, and delayed
            // synthetic typing see the update (a remap restored before drain cannot be recovered).
            uint8_t sub = ((const uint8_t *)ev)[1];
            if (sub == 0u) {
                XkbNewKbdNotifyWire nk;
                memcpy(&nk, ev, sizeof(nk));
                if (s->x11_xkb_core_dev == 0u || nk.device_id == s->x11_xkb_core_dev || nk.old_device_id == s->x11_xkb_core_dev) {
                    if ((nk.changed & X11_XKB_NKN_DEVICE_ID_MASK) != 0u && nk.device_id != 0u) s->x11_xkb_core_dev = nk.device_id;
                    if ((nk.changed & (X11_XKB_NKN_KEYCODES_MASK | X11_XKB_NKN_DEVICE_ID_MASK)) != 0u) {
                        if (nk.min_key_code >= 8u && nk.max_key_code >= nk.min_key_code
                            && (nk.min_key_code != s->x11_min_kc || nk.max_key_code != s->x11_max_kc)) {
                            free(s->x11_syms);
                            s->x11_syms = NULL;
                            s->x11_syms_per_kc = 0u;
                            s->x11_min_kc = nk.min_key_code;
                            s->x11_max_kc = nk.max_key_code;
                        }
                        if (s->x11_min_kc >= 8u && s->x11_max_kc >= s->x11_min_kc) {
                            x11_keymap_refresh(s, s->x11_min_kc, (uint8_t)(s->x11_max_kc - s->x11_min_kc + 1u), false);
                            x11_keymap_refresh_mods(s);
                            if (s->xkb_ctx) x11_load_xkb_keymap(s, false);
                        }
                    }
                }
            } else if (sub == 1u) {
                XkbMapNotifyWire xm;
                memcpy(&xm, ev, sizeof(xm));
                if (s->x11_xkb_core_dev == 0u || xm.device_id == s->x11_xkb_core_dev) {
                    bool refreshed_mods = false;
                    if ((xm.changed & X11_XKB_KEY_SYMS_MASK) != 0u && xm.n_key_syms > 0u) {
                        refreshed_mods = x11_handle_keysym_change(s, xm.first_key_sym, xm.n_key_syms);
                    }
                    if (!refreshed_mods && (xm.changed & X11_XKB_MOD_MAP_MASK) != 0u) {
                        x11_keymap_refresh_mods(s);
                    }
                }
            } else if (sub == 2u) {
                XkbStateNotifyWire sn;
                memcpy(&sn, ev, sizeof(sn));
                if ((s->x11_xkb_core_dev == 0u || sn.device_id == s->x11_xkb_core_dev)
                    && (sn.changed & X11_XKB_STATE_MOD_MASK) != 0u) {
                    s->x11_xkb_raw_mods = sn.mods;
                    if (s->focused) x11_emit_mods(s, x11_pointer_mods(s, sn.mods));
                }
            }
        } else if (type == XCB_MAPPING_NOTIFY && !s->no_key) {
            const xcb_mapping_notify_event_t *mp = (const xcb_mapping_notify_event_t *)ev;
            if (mp->request == XCB_MAPPING_KEYBOARD && s->x11_xkb_ev == 0u) {
                (void)x11_handle_keysym_change(s, mp->first_keycode, mp->count);
            } else if (mp->request == XCB_MAPPING_MODIFIER) {
                x11_keymap_refresh_mods(s);
            }
        }
        free(ev);
        if (s->dead) break;
    }
    if (s->x11_withdraw_state == X11_WITHDRAW_SHOW_PENDING && !s->dead
        && mono_ns() >= s->x11_withdraw_deadline_ns) {
        x11_finish_withdraw(s);
    }
    if (exposed) ui_linux_request_repaint(s);
}

UI_LINUX_INTERNAL uint64_t x11_clipboard_write(LinuxShell *s, const uint8_t *text, size_t len) {
    if (!s || !s->xcb || !s->xwin || (len > 0u && !text) || len > X11_CLIP_MAX) return 0uLL;
    if (xcb_connection_has_error(s->xcb)) { shell_die(s); return 0uLL; }
    X11ClipState *cs = x11_clip_find(s);
    if (!cs) return 0uLL;
    if (len == 0u) {
        pthread_mutex_lock(&g_x11_clip_mu);
        ui_linux_scrub(cs->buf, cs->len);
        free(cs->buf);
        cs->buf = NULL;
        cs->len = 0u;
        cs->has_local = false;
        cs->owns_sel = false;
        pthread_mutex_unlock(&g_x11_clip_mu);
        x11_clip_clear_pend(cs);
        if (cs->atom_clipboard == XCB_ATOM_NONE) return 0uLL;
        xcb_set_selection_owner(s->xcb, XCB_WINDOW_NONE, cs->atom_clipboard, XCB_CURRENT_TIME);
        if (xcb_flush(s->xcb) <= 0 || xcb_connection_has_error(s->xcb)) {
            shell_die(s);
            return 0uLL;
        }
        // Sync with the X server so a subsequent read on a sibling connection observes the clear.
        xcb_get_selection_owner_reply_t *clr = xcb_get_selection_owner_reply(
            s->xcb, xcb_get_selection_owner(s->xcb, cs->atom_clipboard), NULL
        );
        if (!clr && xcb_connection_has_error(s->xcb)) {
            shell_die(s);
            return 0uLL;
        }
        free(clr);
        return 1uLL;
    }
    uint8_t *dup = malloc(len);
    if (!dup) return 0uLL;
    memcpy(dup, text, len);
    pthread_mutex_lock(&g_x11_clip_mu);
    free(cs->buf);
    cs->buf = dup;
    cs->len = len;
    cs->has_local = true;
    cs->owns_sel = false;
    pthread_mutex_unlock(&g_x11_clip_mu);
    x11_clip_clear_pend(cs);
    if (cs->atom_clipboard != XCB_ATOM_NONE) {
        xcb_set_selection_owner(s->xcb, s->xwin, cs->atom_clipboard, XCB_CURRENT_TIME);
        xcb_flush(s->xcb);
        xcb_get_selection_owner_reply_t *own = xcb_get_selection_owner_reply(
            s->xcb, xcb_get_selection_owner(s->xcb, cs->atom_clipboard), NULL
        );
        bool owns = (own != NULL && own->owner == s->xwin);
        free(own);
        pthread_mutex_lock(&g_x11_clip_mu);
        cs->owns_sel = owns;
        pthread_mutex_unlock(&g_x11_clip_mu);
    }
    return 1uLL;
}

UI_LINUX_INTERNAL uint64_t x11_clipboard_read(LinuxShell *s, uint8_t *out, uint64_t cap) {
    if (!s || !s->xcb || !s->xwin) return 0uLL;
    if (xcb_connection_has_error(s->xcb)) { shell_die(s); return 0uLL; }
    X11ClipState *cs = x11_clip_find(s);
    if (!cs || cs->reading) return 0uLL;
    pump_x11(s);
    if (s->dead || xcb_connection_has_error(s->xcb)) { shell_die(s); return 0uLL; }
    if (out && cap > 0uLL && cs->pend && cs->pend_len > 0u) {
        bool fresh = (mono_ns() - cs->pend_ns) <= X11_CLIP_PEND_TTL_NS;
        uint64_t ret = fresh ? x11_clip_copy_out(cs->pend, cs->pend_len, out, cap) : 0uLL;
        x11_clip_clear_pend(cs);
        if (fresh) return ret;
    } else if (cs->pend) {
        x11_clip_clear_pend(cs);
    }
    if (cs->atom_clipboard == XCB_ATOM_NONE) {
        return cs->has_local ? x11_clip_copy_out(cs->buf, cs->len, out, cap) : 0uLL;
    }
    xcb_get_selection_owner_reply_t *own = xcb_get_selection_owner_reply(
        s->xcb, xcb_get_selection_owner(s->xcb, cs->atom_clipboard), NULL
    );
    bool have_own = (own != NULL);
    xcb_window_t owner_win = own ? own->owner : XCB_WINDOW_NONE;
    free(own);
    if (have_own && owner_win != s->xwin && cs->owns_sel) {
        pthread_mutex_lock(&g_x11_clip_mu);
        cs->owns_sel = false;
        cs->has_local = false;
        free(cs->buf);
        cs->buf = NULL;
        cs->len = 0u;
        pthread_mutex_unlock(&g_x11_clip_mu);
    }
    if (owner_win == s->xwin) return x11_clip_copy_out(cs->buf, cs->len, out, cap);
    if (owner_win == XCB_WINDOW_NONE) {
        return cs->has_local ? x11_clip_copy_out(cs->buf, cs->len, out, cap) : 0uLL;
    }
    // Another client owns CLIPBOARD; discard any local fallback so stale text is never pasted.
    if (cs->has_local || cs->buf) {
        pthread_mutex_lock(&g_x11_clip_mu);
        cs->has_local = false;
        free(cs->buf);
        cs->buf = NULL;
        cs->len = 0u;
        pthread_mutex_unlock(&g_x11_clip_mu);
    }
    uint64_t peer_copied = 0uLL;
    if (x11_clip_copy_peer(s, owner_win, cs->atom_clipboard, out, cap, &peer_copied)) {
        return peer_copied;
    }
    if (cs->atom_prop == XCB_ATOM_NONE) return 0uLL;
    xcb_atom_t targets[3] = { cs->atom_utf8, cs->atom_text_plain_utf8, XCB_ATOM_STRING };
    int xfd = xcb_get_file_descriptor(s->xcb);
    for (uint32_t ti = 0u; ti < 3u; ti++) {
        xcb_atom_t tgt = targets[ti];
        if (tgt == XCB_ATOM_NONE) continue;
        xcb_delete_property(s->xcb, s->xwin, cs->atom_prop);
        free(cs->read_buf);
        cs->read_buf = NULL;
        cs->read_len = 0u;
        cs->read_cap = 0u;
        cs->reading = true;
        cs->read_done = false;
        cs->read_ok = false;
        cs->read_incr = false;
        cs->read_target = tgt;
        xcb_convert_selection(s->xcb, s->xwin, cs->atom_clipboard, tgt, cs->atom_prop, XCB_CURRENT_TIME);
        xcb_flush(s->xcb);
        uint64_t start_ns = mono_ns();
        uint64_t deadline = start_ns + X11_CLIP_TIMEOUT_NS;
        uint64_t hard_end = start_ns + X11_CLIP_HARD_TIMEOUT_NS;
        size_t last_len = 0u;
        bool last_incr = false;
        for (;;) {
            pump_x11(s);
            if (xcb_connection_has_error(s->xcb)) { shell_die(s); break; }
            if (cs->read_done) break;
            uint64_t now = mono_ns();
            if (cs->read_incr && (!last_incr || cs->read_len > last_len)) {
                last_incr = true;
                last_len = cs->read_len;
                uint64_t ext = now + X11_CLIP_TIMEOUT_NS;
                deadline = ext < hard_end ? ext : hard_end;
            }
            if (now >= deadline) break;
            int rem = (int)((deadline - now + 999999uLL) / 1000000uLL);
            if (rem > 50) rem = 50;
            struct pollfd pfd = { .fd = xfd, .events = POLLIN };
            int pr = poll(&pfd, 1, rem);
            if (pr < 0 && errno == EINTR) continue;
            if (pr < 0 || (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))) {
                if (pr > 0) shell_die(s);
                break;
            }
        }
        cs->reading = false;
        if (cs->read_ok) break;
        if (!cs->read_done) break; // Timed out; avoid compounding waits across targets.
    }
    uint8_t *got = cs->read_buf;
    size_t got_len = cs->read_ok ? cs->read_len : 0u;
    cs->read_buf = NULL;
    cs->read_len = 0u;
    cs->read_cap = 0u;
    if (!got || got_len == 0u) {
        free(got);
        return 0uLL;
    }
    if (!out || cap == 0uLL) {
        cs->pend = got;
        cs->pend_len = got_len;
        cs->pend_ns = mono_ns();
        return (uint64_t)got_len;
    }
    uint64_t ret = x11_clip_copy_out(got, got_len, out, cap);
    free(got);
    return ret;
}

UI_LINUX_INTERNAL void teardown_x11(LinuxShell *s) {
    x11_clip_release(s);
    free(s->x11_syms);
    s->x11_syms = NULL;
    s->x11_has_xkb = false;
    s->x11_mods_valid = false;
    s->x11_mods_dirty = false;
    s->x11_xkb_ev = 0u;
    s->x11_xkb_core_dev = 0u;
    s->x11_xkb_raw_mods = 0u;
    s->x11_last_mods = 0u;
    s->xkb_rules_names = XCB_ATOM_NONE;
    s->x11_min_kc = 0u;
    s->x11_max_kc = 0u;
    s->x11_syms_per_kc = 0u;
    s->x11_mod_num_lock = 0u;
    s->x11_mod_mode_switch = 0u;
    s->x11_mod_level3 = 0u;
    s->x11_mod_level5 = 0u;
    s->x11_xkb_mod_num = 0u;
    s->x11_xkb_mod_level3 = 0u;
    s->x11_xkb_mod_level5 = 0u;
    s->x11_mod_preserve = 0u;
    s->x11_lock_mode = 0u;
    s->x11_lock_map_empty = false;
    s->x11_xkb_shifted_caps_only = false;
    memset(s->x11_mod_kc_bits, 0, sizeof(s->x11_mod_kc_bits));
    free(s->x11_xkb_names);
    s->x11_xkb_names = NULL;
    s->x11_xkb_names_len = 0u;
    if (s->xkb_st) { xkb_state_unref(s->xkb_st); s->xkb_st = NULL; }
    if (s->xkb_map) { xkb_keymap_unref(s->xkb_map); s->xkb_map = NULL; }
    if (s->xcb) {
        for (uint32_t i = 0u; i <= UI_CURSOR_RESIZE_NS; i++) {
            if (s->x11_cursors[i] != XCB_CURSOR_NONE) xcb_free_cursor(s->xcb, s->x11_cursors[i]);
        }
        if (s->x11_cursor_font != (xcb_font_t)XCB_NONE) xcb_close_font(s->xcb, s->x11_cursor_font);
        if (s->xwin) { xcb_destroy_window(s->xcb, s->xwin); s->xwin = 0; }
        if (s->x11_argb_colormap) xcb_free_colormap(s->xcb, s->x11_argb_colormap);
        xcb_disconnect(s->xcb);
        s->xcb = NULL;
    }
    memset(s->x11_cursors, 0, sizeof(s->x11_cursors));
    s->x11_cursor_font = (xcb_font_t)XCB_NONE;
    s->x11_cursor_font_failed = false;
    s->wm_state = XCB_ATOM_NONE;
    s->net_sticky = XCB_ATOM_NONE;
    s->x11_withdraw_deadline_ns = 0uLL;
    s->x11_withdraw_seq = 0u;
    s->x11_map_seq = 0u;
    s->x11_above_mode = X11_ABOVE_DEFAULT;
    s->x11_withdraw_state = X11_WITHDRAW_IDLE;
    s->x11_mapped = false;
    s->x11_acked_full = false;
    if (s->kind == UI_SURFACE_XCB) s->cur_kind = UI_CURSOR_DEFAULT;
}

UI_LINUX_INTERNAL void x11_wait(LinuxShell *s, uint64_t host, int timeout) {
    if (s->x11_withdraw_state == X11_WITHDRAW_SHOW_PENDING) {
        int rem = ms_until(s->x11_withdraw_deadline_ns, mono_ns());
        if (timeout < 0 || rem < timeout) timeout = rem;
    }
    struct pollfd display = { .fd = xcb_get_file_descriptor(s->xcb), .events = POLLIN };
    // A closed X server hangs its connection up and never sends another event.
    if (ui_linux_poll_fds(s, host, &display, timeout) > 0 &&
        (display.revents & (POLLHUP | POLLERR | POLLNVAL))) shell_die(s);
}

UI_LINUX_INTERNAL void x11_set_visible(LinuxShell *s) {
    if (!s || s->dead || !s->xcb || !s->xwin) return;
    bool managed = !(s->no_key || s->is_overlay);
    if (!ui_shell_core_is_visible(&s->core)) {
        s->x11_mapped = false;
        s->x11_acked_full = false;
        if (managed && s->x11_withdraw_state != X11_WITHDRAW_IDLE) {
            // Already withdrawing: cancel any deferred remap without resending unmap.
            s->x11_withdraw_state = X11_WITHDRAW_PENDING;
            s->x11_withdraw_deadline_ns = 0uLL;
            return;
        }
        xcb_void_cookie_t uc = xcb_unmap_window(s->xcb, s->xwin);
        // ICCCM 4.1.4: withdraw via synthetic UnmapNotify so an already-iconified window leaves
        // IconicState instead of treating UnmapWindow as a no-op.
        if (managed && s->xroot != XCB_WINDOW_NONE) {
            union { xcb_unmap_notify_event_t un; char raw[32]; } ev;
            memset(&ev, 0, sizeof(ev));
            ev.un.response_type = XCB_UNMAP_NOTIFY;
            ev.un.event = s->xroot;
            ev.un.window = s->xwin;
            xcb_send_event(s->xcb, 0, s->xroot,
                           XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT
                           | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                           ev.raw);
            if (s->wm_state != XCB_ATOM_NONE) {
                s->x11_withdraw_state = X11_WITHDRAW_PENDING;
                s->x11_withdraw_seq = (uint32_t)uc.sequence;
                s->x11_withdraw_deadline_ns = 0uLL;
            }
        }
        xcb_flush(s->xcb);
        return;
    }
    if (managed && s->x11_withdraw_state != X11_WITHDRAW_IDLE) {
        // ICCCM 4.1.4: wait until the WM deletes WM_STATE or sets WithdrawnState before
        // rewriting _NET_WM_STATE and remapping; probe once in case it already finished.
        if (s->wm_state == XCB_ATOM_NONE || x11_wm_state_withdrawn(s)) {
            s->x11_withdraw_state = X11_WITHDRAW_SHOW_PENDING;
            x11_finish_withdraw(s);
        } else if (!s->dead) {
            if (s->x11_withdraw_state == X11_WITHDRAW_PENDING) {
                s->x11_withdraw_state = X11_WITHDRAW_SHOW_PENDING;
                s->x11_withdraw_deadline_ns = mono_ns() + X11_WITHDRAW_TIMEOUT_NS;
            } else if (mono_ns() >= s->x11_withdraw_deadline_ns) {
                x11_finish_withdraw(s);
            }
        }
        return;
    }
    x11_map_with_state(s);
}

UI_LINUX_INTERNAL uint64_t x11_set_window_level(LinuxShell *s, uint64_t level) {
    if (!s->xcb || s->net_state == XCB_ATOM_NONE || s->net_above == XCB_ATOM_NONE) return 0u;
    bool above = level >= UI_WINDOW_LEVEL_FLOATING;
    s->x11_above_mode = above ? X11_ABOVE_ON : X11_ABOVE_OFF;
    x11_send_net_wm_state(s, above ? 1u : 0u, s->net_above);
    xcb_flush(s->xcb);
    return 1u;
}

UI_LINUX_INTERNAL void x11_set_title(LinuxShell *s) {
    if (!s || !s->xcb || !s->xwin) return;
    uint32_t tlen = (uint32_t)strlen(s->title);
    xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, tlen, s->title);
    xcb_atom_t net_wm_name = intern(s->xcb, "_NET_WM_NAME");
    xcb_atom_t utf8_str = intern(s->xcb, "UTF8_STRING");
    if (net_wm_name != XCB_ATOM_NONE && utf8_str != XCB_ATOM_NONE) {
        xcb_change_property(s->xcb, XCB_PROP_MODE_REPLACE, s->xwin, net_wm_name, utf8_str, 8, tlen, s->title);
    }
    xcb_flush(s->xcb);
}

UI_LINUX_INTERNAL uint64_t x11_toggle_fullscreen(LinuxShell *s) {
    if (!s->xcb || s->dead) return 0;
    // A mapped window leaves its last WM-observed state so a refused request can be retried,
    // matching Wayland; a hidden, withdrawing, or pre-map window flips the desired state.
    // Explicit _NET_WM_STATE_ADD (1) / _NET_WM_STATE_REMOVE (0) avoids inverting on races.
    bool can_send = x11_can_sync_wm_state(s)
        && s->net_state != XCB_ATOM_NONE && s->net_full != XCB_ATOM_NONE;
    s->fullscreen = (s->x11_mapped && can_send) ? !s->x11_acked_full : !s->fullscreen;
    if (can_send) {
        x11_send_net_wm_state(s, s->fullscreen ? 1u : 0u, s->net_full);
        xcb_flush(s->xcb);
    }
    return 1;
}

// Core X11 "cursor" font glyph indices (<X11/cursorfont.h> XC_*; mask is glyph + 1),
// kept inline so builds only require libxcb without Xlib headers.
static uint16_t x11_cursor_glyph(uint32_t kind) {
    switch (kind) {
        case UI_CURSOR_POINTER:   return 60u;  // XC_hand2
        case UI_CURSOR_TEXT:      return 152u; // XC_xterm
        case UI_CURSOR_RESIZE_EW: return 108u; // XC_sb_h_double_arrow
        case UI_CURSOR_RESIZE_NS: return 116u; // XC_sb_v_double_arrow
        default:                  return 0u;
    }
}

_Static_assert(XCB_CURSOR_NONE == 0 && XCB_NONE == 0 && UI_CURSOR_DEFAULT == 0u,
               "X11 cursor state relies on zero-init");

static bool x11_cursor_check(LinuxShell *s, xcb_void_cookie_t cookie) {
    xcb_generic_error_t *err = xcb_request_check(s->xcb, cookie);
    bool ok = (err == NULL);
    free(err);
    if (xcb_connection_has_error(s->xcb)) { shell_die(s); return false; }
    return ok;
}

static bool x11_cursor_valid_xid(LinuxShell *s, uint32_t xid) {
    if (xid != (uint32_t)XCB_NONE && xid != UINT32_MAX) return true;
    if (xcb_connection_has_error(s->xcb)) shell_die(s);
    return false;
}

UI_LINUX_INTERNAL uint64_t x11_set_cursor(LinuxShell *s, uint32_t kind) {
    if (!s || s->dead || !s->xcb || !s->xwin || kind > UI_CURSOR_RESIZE_NS) return 0uLL;
    if (xcb_connection_has_error(s->xcb)) { shell_die(s); return 0uLL; }
    if (s->cur_kind == kind) return 1uLL;
    xcb_cursor_t cid = XCB_CURSOR_NONE;
    if (kind != UI_CURSOR_DEFAULT) {
        cid = s->x11_cursors[kind];
        if (cid == XCB_CURSOR_NONE) {
            uint16_t glyph = x11_cursor_glyph(kind);
            if (glyph == 0u) return 0uLL;
            if (s->x11_cursor_font == (xcb_font_t)XCB_NONE) {
                if (s->x11_cursor_font_failed) return 0uLL;
                xcb_font_t font = xcb_generate_id(s->xcb);
                if (!x11_cursor_valid_xid(s, font)) return 0uLL;
                if (!x11_cursor_check(s, xcb_open_font_checked(s->xcb, font, 6u, "cursor"))) {
                    if (!s->dead) s->x11_cursor_font_failed = true;
                    return 0uLL;
                }
                s->x11_cursor_font = font;
            }
            xcb_cursor_t created = xcb_generate_id(s->xcb);
            if (!x11_cursor_valid_xid(s, created)) return 0uLL;
            if (!x11_cursor_check(s, xcb_create_glyph_cursor_checked(
                s->xcb, created, s->x11_cursor_font, s->x11_cursor_font,
                glyph, (uint16_t)(glyph + 1u),
                0u, 0u, 0u, 0xFFFFu, 0xFFFFu, 0xFFFFu
            ))) return 0uLL;
            s->x11_cursors[kind] = created;
            cid = created;
        }
    }
    uint32_t val = cid;
    if (!x11_cursor_check(s, xcb_change_window_attributes_checked(s->xcb, s->xwin, XCB_CW_CURSOR, &val))) {
        return 0uLL;
    }
    s->cur_kind = kind;
    return 1uLL;
}

UI_LINUX_INTERNAL uint64_t fill_x11_display(LinuxShell *s, bool at_pointer, UiDisplayMetrics *out) {
    if (!s->xcb || xcb_connection_has_error(s->xcb) || s->xscr_w == 0 || s->xscr_h == 0) return 0u;
    int32_t px = 0;
    int32_t py = 0;
    if (at_pointer) {
        xcb_query_pointer_reply_t *qp = xcb_query_pointer_reply(s->xcb, xcb_query_pointer(s->xcb, s->xroot), NULL);
        if (qp) {
            px = qp->root_x;
            py = qp->root_y;
            free(qp);
        }
    }
    if (!at_pointer && s->xwin) {
        xcb_get_geometry_reply_t *gr = xcb_get_geometry_reply(s->xcb, xcb_get_geometry(s->xcb, s->xwin), NULL);
        if (gr) {
            int16_t cx = (int16_t)(gr->width / 2u);
            int16_t cy = (int16_t)(gr->height / 2u);
            free(gr);
            xcb_translate_coordinates_reply_t *tr = xcb_translate_coordinates_reply(
                s->xcb, xcb_translate_coordinates(s->xcb, s->xwin, s->xroot, cx, cy), NULL);
            if (tr) {
                px = tr->dst_x;
                py = tr->dst_y;
                free(tr);
            }
        }
    }
    int32_t fx = 0, fy = 0;
    int32_t fw = (int32_t)s->xscr_w, fh = (int32_t)s->xscr_h;
    bool primary = true;
    (void)px; (void)py;
#if UI_LINUX_HAS_XRANDR
    xcb_randr_get_screen_resources_current_reply_t *sr = xcb_randr_get_screen_resources_current_reply(
        s->xcb, xcb_randr_get_screen_resources_current(s->xcb, s->xroot), NULL);
    if (sr) {
        xcb_randr_output_t prim_out = 0;
        xcb_randr_get_output_primary_reply_t *pr = xcb_randr_get_output_primary_reply(
            s->xcb, xcb_randr_get_output_primary(s->xcb, s->xroot), NULL);
        if (pr) { prim_out = pr->output; free(pr); }
        xcb_randr_crtc_t *crtcs = xcb_randr_get_screen_resources_current_crtcs(sr);
        int nc = xcb_randr_get_screen_resources_current_crtcs_length(sr);
        bool matched = false;
        for (int i = 0; i < nc; i++) {
            xcb_randr_get_crtc_info_reply_t *ci = xcb_randr_get_crtc_info_reply(
                s->xcb, xcb_randr_get_crtc_info(s->xcb, crtcs[i], sr->config_timestamp), NULL);
            if (!ci) continue;
            if (ci->width > 0 && ci->height > 0 &&
                px >= ci->x && px < (int32_t)ci->x + (int32_t)ci->width &&
                py >= ci->y && py < (int32_t)ci->y + (int32_t)ci->height) {
                fx = ci->x;
                fy = ci->y;
                fw = (int32_t)ci->width;
                fh = (int32_t)ci->height;
                primary = false;
                xcb_randr_output_t *outs = xcb_randr_get_crtc_info_outputs(ci);
                int no = xcb_randr_get_crtc_info_outputs_length(ci);
                for (int j = 0; j < no; j++) {
                    if (prim_out != 0 && outs[j] == prim_out) { primary = true; break; }
                }
                if (prim_out == 0 && i == 0) primary = true;
                matched = true;
            }
            free(ci);
            if (matched) break;
        }
        free(sr);
    }
#endif
    int32_t vx = fx, vy = fy, vw = fw, vh = fh;
    if (s->net_workarea != XCB_ATOM_NONE) {
        xcb_get_property_reply_t *wr = xcb_get_property_reply(
            s->xcb, xcb_get_property(s->xcb, 0, s->xroot, s->net_workarea, XCB_ATOM_CARDINAL, 0, 4), NULL);
        if (wr && xcb_get_property_value_length(wr) >= 16) {
            const uint32_t *wa = (const uint32_t *)xcb_get_property_value(wr);
            int64_t wx0 = (int64_t)wa[0], wy0 = (int64_t)wa[1];
            int64_t wx1 = wx0 + (int64_t)wa[2], wy1 = wy0 + (int64_t)wa[3];
            int64_t fx0 = (int64_t)fx, fy0 = (int64_t)fy;
            int64_t fx1 = fx0 + (int64_t)fw, fy1 = fy0 + (int64_t)fh;
            int64_t ix0 = wx0 > fx0 ? wx0 : fx0;
            int64_t iy0 = wy0 > fy0 ? wy0 : fy0;
            int64_t ix1 = wx1 < fx1 ? wx1 : fx1;
            int64_t iy1 = wy1 < fy1 ? wy1 : fy1;
            if (ix1 > ix0 && iy1 > iy0) {
                vx = (int32_t)ix0; vy = (int32_t)iy0; vw = (int32_t)(ix1 - ix0); vh = (int32_t)(iy1 - iy0);
            }
        }
        free(wr);
    }
    float sc = s->scale > 0.0f ? s->scale : 1.0f;
    memset(out, 0, sizeof(*out));
    out->frame = (blood_f32x4){ (float)fx / sc, (float)fy / sc, (float)fw / sc, (float)fh / sc };
    out->visible = (blood_f32x4){ (float)vx / sc, (float)vy / sc, (float)vw / sc, (float)vh / sc };
    out->safe_insets = (blood_f32x4){ 0.0f, 0.0f, 0.0f, 0.0f };
    out->scale = sc;
    out->flags = UI_DISPLAY_TOP_LEFT_ORIGIN | (primary ? UI_DISPLAY_IS_PRIMARY : 0u);
    return 1u;
}

#else
typedef int ui_linux_x11_stub_t;
#endif
