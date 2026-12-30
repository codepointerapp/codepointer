// Internal shared types and backend contracts for pkg/ui/linux/{shell,wayland,x11}_linux.c.
#pragma once
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "ui_linux.h"
#include "../ui_ime.h"
#include "../ui_inbox.h"

#if UI_LINUX_HAS_SHELL
#include "third_party/xdg-shell-client-protocol.h"
#include "third_party/xdg-decoration-unstable-v1-client-protocol.h"
#include "third_party/cursor-shape-v1-client-protocol.h"
#if UI_LINUX_HAS_TEXT_INPUT
#include "third_party/text-input-unstable-v3-client-protocol.h"
#endif
#include "../ui_host_table.h"
#include "../ui_shell_core.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xcb/xcb.h>
#include <xcb/xcbext.h>
#if UI_LINUX_HAS_XRANDR
#  include <xcb/randr.h>
#endif
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#ifndef UI_LINUX_A11Y_ENABLED
#define UI_LINUX_A11Y_ENABLED 0
#endif

// When shell_linux.c unity-includes wayland_linux.c and x11_linux.c (default so package.blood
// requires no extra c_sources), internal helpers stay translation-unit static. Compiling each .c
// standalone (or with -DUI_LINUX_SHELL_SEPARATE_TU) gives them external linkage with zero warnings.
#ifdef UI_LINUX_SHELL_UNITY
#  define UI_LINUX_INTERNAL static
#else
#  define UI_LINUX_INTERNAL
#endif

#define INBOX_CAP   256u
#define BENCH_MAX   512u
#define MAX_OUTPUTS 8u
#define TICK_NS     8333333uLL
#define WL_FRAME_WAIT_NS 100000000uLL

#define EV_TICK   1u
#define EV_RESIZE 2u
#define EV_MOVE   3u
#define EV_DOWN   4u
#define EV_UP     5u
#define EV_SCROLL 6u
#define EV_KEY    7u
#define EV_TEXT   8u
#define EV_QUIT   10u
#define EV_BLUR   12u
#define EV_FOCUS  13u
#define EV_MODS   14u

// HostEvent.mods, as the Mac host sends them.
#define MOD_PRIMARY 1u
#define MOD_SHIFT   2u
#define MOD_ALT     4u
#define MOD_SUPER   8u
#define MOD_REPEAT  16u
_Static_assert(MOD_REPEAT == UI_MOD_REPEAT, "MOD_REPEAT must match UI_MOD_REPEAT");

// Events from blood_ui_post_event, apart from the shell's own inbox so that a producer on any
// thread can never use up the room compositor events need. Guarded by LinuxShell.mu.
typedef struct LinuxPosts {
    HostEvent ring[INBOX_CAP];
    uint32_t  head, tail;
    uint32_t  lead; // posts to deliver before the shell's next event
    bool      quit_pending;
    uint32_t  quit_pending_mods;
    uint64_t  quit_pending_ns;
} LinuxPosts;

typedef struct LinuxShell {
    UiSurfaceKind kind;
    UiGpu        *gpu;
    uint32_t      w_pt, h_pt;
    float         scale;
    float         ui_scale;
    float         min_w_pt;
    float         min_h_pt;
    bool          fullscreen; // as last asked for; a hidden Wayland window comes back this way
    bool          animating;
    atomic_bool   dead;
    bool          focused;
    bool          is_panel;
    bool          is_overlay;
    bool          no_key;
    bool          ignores_mouse;
    bool          activating;
    uint64_t      next_tick_ns;
    char          title[256];

    // Headless: the PNG close writes, and how many events the input script runs before it quits.
    bool          custom_headless;
    bool          headless_daemon;
    const char   *png_path;
    char          png_buf[1024];
    int           script_step;
    int           script_len;
    // Finite poll limit from --frames N in silent headless mode (0 = unlimited).
    int           max_frames;
    // Live windowed --frames N limit (0 = unlimited).
    int           live_frame_limit;
    uint32_t      live_frames_presented;
    bool          live_quit_sent;

    // Wayland
    struct wl_display    *wl_dpy;
    struct wl_registry   *wl_reg;
    struct wl_compositor *wl_comp;
    uint32_t              wl_comp_ver;
    int32_t               wl_buffer_scale;
    bool                  wl_scale_pending; // a new buffer scale waits for a buffer that fits it
    struct xdg_wm_base   *xdg_base;
    struct zxdg_decoration_manager_v1 *deco_mgr;
    struct zxdg_toplevel_decoration_v1 *deco;
    struct wl_seat       *wl_seat;
    uint32_t              wl_seat_ver;
    struct wl_keyboard   *wl_kbd;
    struct wl_pointer    *wl_ptr;
    struct wp_cursor_shape_manager_v1 *cur_mgr;
    struct wp_cursor_shape_device_v1 *cur_dev;
    uint32_t              cur_kind;
    uint32_t              ptr_serial;
    bool                  ptr_inside;
    uint8_t               ptr_buttons; // bit 0 left, bit 1 right, bit 2 middle
    struct wl_output     *wl_out[MAX_OUTPUTS];
    int32_t               out_x[MAX_OUTPUTS];
    int32_t               out_y[MAX_OUTPUTS];
    int32_t               out_w_px[MAX_OUTPUTS];
    int32_t               out_h_px[MAX_OUTPUTS];
    int32_t               out_scale[MAX_OUTPUTS];
    int32_t               out_transform[MAX_OUTPUTS];
    uint32_t              out_name[MAX_OUTPUTS];
    bool                  out_shows[MAX_OUTPUTS]; // the window is on this output
    uint32_t              out_n;
    uint32_t              active_out;
    bool                  has_active_out;
    struct wl_surface    *wl_surf;
    struct xdg_surface   *xdg_surf;
    struct xdg_toplevel  *xdg_top;
#if UI_LINUX_HAS_TEXT_INPUT
    struct zwp_text_input_manager_v3 *ti_mgr;
    struct zwp_text_input_v3         *ti;
    bool                              ti_pending_preedit;
    bool                              ti_pending_commit;
    bool                              ti_commit_failed;
    UiImeBuf                          ti_preedit_pend;
    int32_t                           ti_preedit_pend_begin;
    int32_t                           ti_preedit_pend_end;
    UiImeBuf                          ti_commit_pend;
#endif
    struct wl_callback   *frame_cb;
    bool                  frame_skipped;
    bool                  configured;
    int32_t               pending_w, pending_h;
    bool                  pending_full;
    bool                  acked_full; // the last acked configure was fullscreen
    double                ptr_x, ptr_y;
    bool                  axis_fine;
    int32_t               axis_discrete_y;

    // Keyboard: xkbcommon state, and key repeat on Wayland (X11 repeats on its own).
    struct xkb_context   *xkb_ctx;
    struct xkb_keymap    *xkb_map;
    struct xkb_state     *xkb_st;
    struct xkb_compose_state *compose; // NULL without a Compose table: keys then type as they are
    bool                  compose_held; // the last key went into a sequence, so its repeats type nothing
    int32_t               rep_rate;
    int32_t               rep_delay_ms;
    bool                  rep_active;
    uint32_t              rep_key;
    uint64_t              rep_next_ns;

    // X11
    xcb_colormap_t    x11_argb_colormap;
    xcb_connection_t *xcb;
    xcb_window_t      xwin;
    xcb_window_t      xroot;
    bool              x11_positioned;
    uint16_t          xscr_w, xscr_h;
    xcb_atom_t        wm_protocols, wm_delete, net_state, net_full, net_above, net_workarea;
    uint32_t          x11_last_rel_time;
    uint8_t           x11_last_rel_detail;
    bool              x11_has_rel;
    // Latched by X11 expose/map and Wayland frame_done on skipped frames; drained as EV_RESIZE
    // with the current dimensions.
    bool              repaint_pending;
    // Zero until a full poll leaves the repaint behind, then one more than the inbox events ahead of it.
    uint32_t          repaint_turn; // guarded by mu
    bool              x11_has_xkb;
    bool              x11_mods_valid;
    bool              x11_mods_dirty;
    bool              x11_lock_map_empty;
    bool              x11_xkb_shifted_caps_only;
    uint8_t           x11_xkb_ev;
    uint8_t           x11_xkb_core_dev;
    uint8_t           x11_xkb_raw_mods;
    uint32_t          x11_last_mods;
    xcb_atom_t        xkb_rules_names;
    xcb_keysym_t     *x11_syms;
    uint8_t           x11_min_kc;
    uint8_t           x11_max_kc;
    uint8_t           x11_syms_per_kc;
    uint8_t           x11_mod_num_lock;
    uint8_t           x11_mod_mode_switch;
    uint8_t           x11_mod_level3;
    uint8_t           x11_mod_level5;
    uint8_t           x11_mod_preserve;
    uint8_t           x11_lock_mode;
    uint8_t           x11_xkb_mod_num;
    uint8_t           x11_xkb_mod_level3;
    uint8_t           x11_xkb_mod_level5;
    uint64_t          x11_mod_kc_bits[4];
    char             *x11_xkb_names;
    uint16_t          x11_xkb_names_len;
    xcb_font_t        x11_cursor_font;
    bool              x11_cursor_font_failed;
    xcb_cursor_t      x11_cursors[UI_CURSOR_RESIZE_NS + 1u];
    xcb_atom_t        wm_state;
    xcb_atom_t        net_sticky;
    uint64_t          x11_withdraw_deadline_ns;
    uint32_t          x11_withdraw_seq;
    uint32_t          x11_map_seq;
    uint8_t           x11_above_mode;     // 0 = default (panel/override-redirect), 1 = off, 2 = on
    uint8_t           x11_withdraw_state; // 0 = idle, 1 = pending, 2 = show pending
    bool              x11_mapped;         // non-synthetic MapNotify seen since open or last hide
    bool              x11_acked_full;     // last WM-observed _NET_WM_STATE_FULLSCREEN while mapped

    pthread_mutex_t mu;
    bool            mu_init;
    int             wake_fds[2];
    bool            fd_waiting; // guarded by g_fd_mu
    bool            fd_first;
    uint32_t        fd_next;
    UiShellCore     core;
    HostEvent inbox[INBOX_CAP];
    uint32_t  head, tail;
    bool      quit_pending;
    uint32_t  quit_pending_mods;
    uint64_t  quit_pending_ns;
    bool      ev_hidden_pending;
    uint64_t  ev_hidden_pending_ns;
    LinuxPosts posts;
#if UI_LINUX_HAS_ATSPI && UI_LINUX_A11Y_ENABLED
    UiLinuxA11y *a11y;
#endif
#if UI_LINUX_HAS_TEXT_INPUT
    UiImeBuf         ime_preedit;
    UiImeCommitQueue ime_commits;
#endif

    bool      theme_light;

    // Reusable per-shell scratch buffers for lowering IconRun entries into TextRuns.
    TextRun  *icon_runs;
    size_t    icon_runs_cap;
    uint8_t  *icon_text;
    size_t    icon_text_cap;
    ClipRect *icon_clips;
    size_t    icon_clips_cap;

    // Headless telemetry: frames by kind, and GPU submit samples (microseconds).
    uint32_t  paint_n, relayout_n, rebuild_n;
    uint64_t  gpu_us[BENCH_MAX];
    uint32_t  gpu_n;
    uint32_t  last_quads, last_runs, last_strokes, last_images;
} LinuxShell;

static inline void ui_linux_scrub(uint8_t *buf, size_t len) {
    if (!buf || len == 0u) return;
    volatile uint8_t *p = (volatile uint8_t *)buf;
    for (size_t i = 0u; i < len; i++) p[i] = 0u;
}

// Core dispatcher helpers (shell_linux.c).
UI_LINUX_INTERNAL uint64_t mono_ns(void);
UI_LINUX_INTERNAL int      ms_until(uint64_t when, uint64_t now);
#if UI_LINUX_HAS_TEXT_INPUT
UI_LINUX_INTERNAL bool     ui_linux_push_locked(LinuxShell *s, HostEvent ev);
#endif
UI_LINUX_INTERNAL void     ui_linux_push(LinuxShell *s, HostEvent ev);
UI_LINUX_INTERNAL void     ui_linux_wake(LinuxShell *s);
UI_LINUX_INTERNAL void     ui_linux_request_repaint(LinuxShell *s);
UI_LINUX_INTERNAL int      ui_linux_poll_fds(LinuxShell *s, uint64_t host, struct pollfd *display, int timeout);
UI_LINUX_INTERNAL void     drain_wake(LinuxShell *s);
UI_LINUX_INTERNAL void     set_focus(LinuxShell *s, bool on);
UI_LINUX_INTERNAL int32_t  clamp_fp16(double v);
UI_LINUX_INTERNAL void     push_point(LinuxShell *s, uint32_t kind, uint32_t mods, double x_pt, double y_pt);
UI_LINUX_INTERNAL float    ui_scale_of(const LinuxShell *s);
UI_LINUX_INTERNAL float    effective_scale(const LinuxShell *s);
UI_LINUX_INTERNAL void     ui_linux_wayland_gpu_dims(LinuxShell *s, float es, uint32_t *gw_out, uint32_t *gh_out, float *es_out);
UI_LINUX_INTERNAL void     resize_gpu_for_shell(LinuxShell *s);
UI_LINUX_INTERNAL void     set_size(LinuxShell *s, uint32_t w, uint32_t h);
UI_LINUX_INTERNAL void     shell_die(LinuxShell *s);
UI_LINUX_INTERNAL uint64_t ui_linux_borrow_shell_ptr(LinuxShell *target);
UI_LINUX_INTERNAL void     ui_linux_end_borrow_shell(uint64_t handle);
UI_LINUX_INTERNAL uint32_t xkb_mods(struct xkb_state *st);
UI_LINUX_INTERNAL void     compose_reset(LinuxShell *s);
UI_LINUX_INTERNAL void     key_down(LinuxShell *s, uint32_t key);
UI_LINUX_INTERNAL void     key_down_sym_repeat(LinuxShell *s, xkb_keysym_t sym, uint32_t text_ch, bool is_repeat);
UI_LINUX_INTERNAL void     key_down_repeat(LinuxShell *s, uint32_t key, bool is_repeat);
#if UI_LINUX_HAS_TEXT_INPUT
UI_LINUX_INTERNAL bool     ui_linux_ime_queue_commit_locked(LinuxShell *s, const uint8_t *bytes,
                                                            uint32_t len, bool composed,
                                                            uint64_t ts);
UI_LINUX_INTERNAL void     ui_linux_ti_clear_pending_locked(LinuxShell *s);
#endif

// Wayland backend (wayland_linux.c).
UI_LINUX_INTERNAL void     sync_wayland_min_size(LinuxShell *s);
UI_LINUX_INTERNAL void     teardown_wayland(LinuxShell *s);
UI_LINUX_INTERNAL bool     open_wayland(LinuxShell *s);
UI_LINUX_INTERNAL bool     wayland_wait(LinuxShell *s, uint64_t host, int timeout);
UI_LINUX_INTERNAL void     wayland_dispatch_pending(LinuxShell *s);
UI_LINUX_INTERNAL void     wayland_request_frame(LinuxShell *s);
UI_LINUX_INTERNAL void     wayland_drop_frame(LinuxShell *s);
UI_LINUX_INTERNAL bool     wayland_frame_ready(LinuxShell *s);
UI_LINUX_INTERNAL uint64_t wayland_set_visible(LinuxShell *s);
UI_LINUX_INTERNAL void     wayland_clear_remap_backoff(LinuxShell *s);
UI_LINUX_INTERNAL uint64_t wayland_toggle_fullscreen(LinuxShell *s);
UI_LINUX_INTERNAL void     wayland_set_title(LinuxShell *s);
UI_LINUX_INTERNAL uint64_t wayland_set_cursor(LinuxShell *s, uint32_t kind);
UI_LINUX_INTERNAL uint64_t fill_wayland_display(const LinuxShell *s, UiDisplayMetrics *out);
#if UI_LINUX_HAS_TEXT_INPUT
UI_LINUX_INTERNAL uint64_t wayland_sync_ime_cursor(LinuxShell *s, UiImeCursor next);
#endif

// X11/XCB backend (x11_linux.c).
UI_LINUX_INTERNAL void     configure_x11_window_size(LinuxShell *s);
UI_LINUX_INTERNAL bool     x11_panel_origin(LinuxShell *s, float *xy);
UI_LINUX_INTERNAL bool     x11_set_panel_origin(LinuxShell *s, float x, float y);
UI_LINUX_INTERNAL void     sync_x11_min_size(LinuxShell *s);
UI_LINUX_INTERNAL bool     open_x11(LinuxShell *s);
UI_LINUX_INTERNAL void     teardown_x11(LinuxShell *s);
UI_LINUX_INTERNAL void     pump_x11(LinuxShell *s);
UI_LINUX_INTERNAL void     x11_wait(LinuxShell *s, uint64_t host, int timeout);
UI_LINUX_INTERNAL void     x11_set_visible(LinuxShell *s);
UI_LINUX_INTERNAL uint64_t x11_set_window_level(LinuxShell *s, uint64_t level);
UI_LINUX_INTERNAL uint64_t x11_toggle_fullscreen(LinuxShell *s);
UI_LINUX_INTERNAL void     x11_set_title(LinuxShell *s);
UI_LINUX_INTERNAL uint64_t x11_set_cursor(LinuxShell *s, uint32_t kind);
UI_LINUX_INTERNAL uint64_t fill_x11_display(LinuxShell *s, bool at_pointer, UiDisplayMetrics *out);

#endif // UI_LINUX_HAS_SHELL
