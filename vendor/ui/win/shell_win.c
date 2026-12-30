// Native Windows desktop shell for Blood UI (pkg/ui/win/shell_win.c):
// Implements all 60 blood_ui_* host functions from pkg/ui/ui_host_abi.h backed by:
// - pkg/ui/ui_host_table.h (Win32 SRWLOCK + CONDITION_VARIABLE 16-slot ABA-safe handle table)
// - pkg/ui/ui_ime.h (RFC-3629 UTF-8 clamping + UiImeCommitQueue FIFO)
// - pkg/ui/win/d3d12_win.c (owned D3D12 renderer + offline signed DXIL)
// - pkg/ui/win/text_win.c (DirectWrite R8 2048x2048 subpixel glyph atlas)
// - pkg/ui/win/uia_win.c (C23 UI Automation COM provider)
// - DirectComposition (tear-free SwapChainForComposition + DWM Mica/Acrylic & immersive dark mode)
// - Per-Monitor V2 DPI, IMM32 IME, Win32 keyboard/mouse/scroll/cursor/clipboard/hotkeys,
//   and zero-polling MsgWaitForMultipleObjectsEx + PostMessageW(WM_APP + 1) wake.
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
#include <windows.h>
#include <objbase.h>
#include <dwmapi.h>
#include <imm.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ui_host_abi.h"
#include "../ui_host_table.h"
#include "../ui_shell_core.h"
#include "../ui_ime.h"
#include "../ui_inbox.h"
#include "../ui_clips.h"
#include "ui_win.h"

// -----------------------------------------------------------------------------
// Constants & fallback SDK definitions
// -----------------------------------------------------------------------------
#define EV_TICK           1u
#define EV_RESIZE         2u
#define EV_MOVE           3u
#define EV_DOWN           4u
#define EV_UP             5u
#define EV_SCROLL         6u
#define EV_KEY            7u
#define EV_TEXT           8u
#define EV_MENU           9u
#define EV_QUIT           10u

_Static_assert(EV_TICK == UI_INBOX_EV_TICK, "EV_TICK must match UI_INBOX_EV_TICK");
_Static_assert(EV_RESIZE == UI_INBOX_EV_RESIZE, "EV_RESIZE must match UI_INBOX_EV_RESIZE");
_Static_assert(EV_MOVE == UI_INBOX_EV_MOVE, "EV_MOVE must match UI_INBOX_EV_MOVE");
_Static_assert(EV_DOWN == UI_INBOX_EV_DOWN, "EV_DOWN must match UI_INBOX_EV_DOWN");
_Static_assert(EV_UP == UI_INBOX_EV_UP, "EV_UP must match UI_INBOX_EV_UP");
_Static_assert(EV_SCROLL == UI_INBOX_EV_SCROLL, "EV_SCROLL must match UI_INBOX_EV_SCROLL");
_Static_assert(EV_KEY == UI_INBOX_EV_KEY, "EV_KEY must match UI_INBOX_EV_KEY");
_Static_assert(EV_TEXT == UI_INBOX_EV_TEXT, "EV_TEXT must match UI_INBOX_EV_TEXT");
_Static_assert(EV_QUIT == UI_INBOX_EV_QUIT, "EV_QUIT must match UI_INBOX_EV_QUIT");
_Static_assert((UI_BUTTON_MASK & (UI_MOD_CMD | UI_MOD_SHIFT | UI_MOD_OPT | UI_MOD_CTRL | UI_MOD_REPEAT)) == 0u, "UI_BUTTON_MASK/UI_MOD_* overlap");

#define INBOX_CAP         256u
#define BENCH_MAX         4096u
#define TICK_NS                   8333333uLL // ~120 Hz fallback pacing while animating
#define FRAME_LATENCY_POLL_CAP_MS 50u        // Bounds waitable-swapchain poll sleep if occluded
#define WM_APP_WAKE       (WM_APP + 1u)

#ifndef DWMWA_TRANSITIONS_FORCEDISABLED
#define DWMWA_TRANSITIONS_FORCEDISABLED 3
#endif
#ifndef DWMWA_CLOAK
#define DWMWA_CLOAK                     13
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE   20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE  33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR              34
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR             35
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE       38
#endif
#ifndef DWMWCP_DONOTROUND
#define DWMWCP_DONOTROUND               1
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND                    2
#endif
#ifndef DWMWA_COLOR_NONE
#define DWMWA_COLOR_NONE                0xFFFFFFFEu
#endif
#ifndef DWMWA_COLOR_DEFAULT
#define DWMWA_COLOR_DEFAULT             0xFFFFFFFFu
#endif
#ifndef RRF_RT_REG_BINARY
#define RRF_RT_REG_BINARY               0x00000008u
#endif
#ifndef RRF_RT_REG_DWORD
#define RRF_RT_REG_DWORD                0x00000010u
#endif
#ifndef SPI_GETWHEELSCROLLCHARS
#define SPI_GETWHEELSCROLLCHARS         0x006Cu
#endif
#ifndef SPI_SETCLIENTAREAANIMATION
#define SPI_SETCLIENTAREAANIMATION      0x1043u
#endif
#define WIN_CAPTION_BTN_W               46.0f
#define WIN_CAPTION_BTN_H               32.0f
#define WIN_CAPTION_GLYPH_PT            10.0f
#define WIN_RESIZE_BORDER_PT            6.0f
#define WIN_SYSMENU_SIZE_PT             36.0f
#define WIN_REVEAL_MAX_RENDER_FAILS     8u
#define WIN_CAPTION_CACHE_MAX_BYTES     (16u * 1024u * 1024u)
#ifndef DWMSBT_NONE
#define DWMSBT_NONE                     1
#define DWMSBT_MAINWINDOW               2
#endif
#ifndef DWMSBT_TRANSIENTWINDOW
#define DWMSBT_TRANSIENTWINDOW          3
#endif
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002u
#endif
#ifndef WDA_NONE
#define WDA_NONE                      0x00000000u
#endif
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE        0x00000011u
#endif
#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT                  0x4000u
#endif
#ifndef UNICODE_NOCHAR
#define UNICODE_NOCHAR                0xFFFFu
#endif
#ifndef IS_HIGH_SURROGATE
#define IS_HIGH_SURROGATE(wch)        (((wch) >= 0xD800u) && ((wch) <= 0xDBFFu))
#endif
#ifndef IS_LOW_SURROGATE
#define IS_LOW_SURROGATE(wch)         (((wch) >= 0xDC00u) && ((wch) <= 0xDFFFu))
#endif

static inline int win_lparam_x(LPARAM lp) { return (int)(short)(uint16_t)(lp & 0xFFFFu); }
static inline int win_lparam_y(LPARAM lp) { return (int)(short)(uint16_t)((lp >> 16) & 0xFFFFu); }

// -----------------------------------------------------------------------------
// Pure C23 DirectComposition COM vtables (exact x86_64-pc-windows-msvc layout)
// -----------------------------------------------------------------------------
typedef struct BloodDCompDevice BloodDCompDevice;
typedef struct BloodDCompTarget BloodDCompTarget;
typedef struct BloodDCompVisual BloodDCompVisual;
typedef struct BloodDCompEffectGroup BloodDCompEffectGroup;

typedef struct BloodDCompDeviceVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(BloodDCompDevice *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(BloodDCompDevice *);
    ULONG   (STDMETHODCALLTYPE *Release)(BloodDCompDevice *);
    HRESULT (STDMETHODCALLTYPE *Commit)(BloodDCompDevice *);
    HRESULT (STDMETHODCALLTYPE *WaitForCommitCompletion)(BloodDCompDevice *);
    HRESULT (STDMETHODCALLTYPE *GetFrameStatistics)(BloodDCompDevice *, void *);
    HRESULT (STDMETHODCALLTYPE *CreateTargetForHwnd)(BloodDCompDevice *, HWND, BOOL, BloodDCompTarget **);
    HRESULT (STDMETHODCALLTYPE *CreateVisual)(BloodDCompDevice *, BloodDCompVisual **);
    void   *slot8_create_surface;
    void   *slot9_create_virtual_surface;
    void   *slot10_create_surface_from_handle;
    void   *slot11_create_surface_from_hwnd;
    void   *slot12_create_translate_transform;
    void   *slot13_create_scale_transform;
    void   *slot14_create_rotate_transform;
    void   *slot15_create_skew_transform;
    void   *slot16_create_matrix_transform;
    void   *slot17_create_transform_group;
    void   *slot18_create_translate_transform_3d;
    void   *slot19_create_scale_transform_3d;
    void   *slot20_create_rotate_transform_3d;
    void   *slot21_create_matrix_transform_3d;
    void   *slot22_create_transform_3d_group;
    HRESULT (STDMETHODCALLTYPE *CreateEffectGroup)(BloodDCompDevice *, BloodDCompEffectGroup **);
} BloodDCompDeviceVtbl;

struct BloodDCompDevice {
    const BloodDCompDeviceVtbl *lpVtbl;
};

typedef struct BloodDCompTargetVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(BloodDCompTarget *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(BloodDCompTarget *);
    ULONG   (STDMETHODCALLTYPE *Release)(BloodDCompTarget *);
    HRESULT (STDMETHODCALLTYPE *SetRoot)(BloodDCompTarget *, BloodDCompVisual *);
} BloodDCompTargetVtbl;

struct BloodDCompTarget {
    const BloodDCompTargetVtbl *lpVtbl;
};

typedef struct BloodDCompVisualVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(BloodDCompVisual *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(BloodDCompVisual *);
    ULONG   (STDMETHODCALLTYPE *Release)(BloodDCompVisual *);
    void   *slot3_set_offset_x_0;
    void   *slot4_set_offset_x_1;
    void   *slot5_set_offset_y_0;
    void   *slot6_set_offset_y_1;
    void   *slot7_set_transform_0;
    void   *slot8_set_transform_1;
    void   *slot9_set_transform_parent;
    HRESULT (STDMETHODCALLTYPE *SetEffect)(BloodDCompVisual *, BloodDCompEffectGroup *);
    void   *slot11_set_interp_mode;
    void   *slot12_set_border_mode;
    void   *slot13_set_clip_0;
    void   *slot14_set_clip_1;
    HRESULT (STDMETHODCALLTYPE *SetContent)(BloodDCompVisual *, IUnknown *);
} BloodDCompVisualVtbl;

struct BloodDCompVisual {
    const BloodDCompVisualVtbl *lpVtbl;
};

// MSVC C++ ABI lays out overloaded virtual methods in reverse declaration order:
// dcomp.h declares SetOpacity(float) before SetOpacity(IDCompositionAnimation *),
// so slot 3 is the animation overload and slot 4 is SetOpacity(float).
typedef struct BloodDCompEffectGroupVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(BloodDCompEffectGroup *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(BloodDCompEffectGroup *);
    ULONG   (STDMETHODCALLTYPE *Release)(BloodDCompEffectGroup *);
    void   *slot3_set_opacity_animation;
    HRESULT (STDMETHODCALLTYPE *SetOpacity)(BloodDCompEffectGroup *, float);
    void   *slot5_set_transform_3d;
} BloodDCompEffectGroupVtbl;

struct BloodDCompEffectGroup {
    const BloodDCompEffectGroupVtbl *lpVtbl;
};

_Static_assert(offsetof(BloodDCompDeviceVtbl, Commit) == 3u * sizeof(void *), "IDCompositionDevice::Commit slot");
_Static_assert(offsetof(BloodDCompDeviceVtbl, CreateTargetForHwnd) == 6u * sizeof(void *), "IDCompositionDevice::CreateTargetForHwnd slot");
_Static_assert(offsetof(BloodDCompDeviceVtbl, CreateVisual) == 7u * sizeof(void *), "IDCompositionDevice::CreateVisual slot");
_Static_assert(offsetof(BloodDCompDeviceVtbl, CreateEffectGroup) == 23u * sizeof(void *), "IDCompositionDevice::CreateEffectGroup slot");
_Static_assert(offsetof(BloodDCompTargetVtbl, SetRoot) == 3u * sizeof(void *), "IDCompositionTarget::SetRoot slot");
_Static_assert(offsetof(BloodDCompVisualVtbl, SetEffect) == 10u * sizeof(void *), "IDCompositionVisual::SetEffect slot");
_Static_assert(offsetof(BloodDCompVisualVtbl, SetContent) == 15u * sizeof(void *), "IDCompositionVisual::SetContent slot");
_Static_assert(offsetof(BloodDCompEffectGroupVtbl, SetOpacity) == 4u * sizeof(void *), "IDCompositionEffectGroup::SetOpacity(float) slot");

static const GUID DCOMP_IID_Device =
    { 0xC37EA93Au, 0xE7AAu, 0x450Du, { 0xB1u, 0x6Fu, 0x97u, 0x46u, 0xCBu, 0x04u, 0x07u, 0xF3u } };

STDAPI DCompositionCreateDevice(IUnknown *dxgiDevice, REFIID iid, void **dcompositionDevice);

// -----------------------------------------------------------------------------
// Optional dynamic DPI & Shcore helpers (graceful on older Windows builds)
// -----------------------------------------------------------------------------
typedef HRESULT (WINAPI *PFN_GetDpiForMonitor)(HMONITOR, int, UINT *, UINT *);
typedef LSTATUS (WINAPI *PFN_RegGetValueW)(HKEY, LPCWSTR, LPCWSTR, DWORD, LPDWORD, PVOID, LPDWORD);

static INIT_ONCE            g_win_init_once = INIT_ONCE_STATIC_INIT;
static INIT_ONCE            g_qpc_once = INIT_ONCE_STATIC_INIT;
static INIT_ONCE            g_wake_once = INIT_ONCE_STATIC_INIT;
static INIT_ONCE            g_reg_once = INIT_ONCE_STATIC_INIT;
static HANDLE               g_global_wake_event = NULL;
static INIT_ONCE            g_backdrop_once = INIT_ONCE_STATIC_INIT;
static bool                 g_backdrop_supported = false;
static PFN_GetDpiForMonitor g_get_dpi_for_monitor = NULL;
static PFN_RegGetValueW     g_reg_get_value_w = NULL;
#ifdef UI_WIN_TEST
static int                  g_test_backdrop_override = -1; // -1 = live probe, 0 = off, 1 = on
static bool                 g_test_force_no_dcomp = false;
static bool                 g_test_fail_extend_frame = false;
void ui_win_test_set_backdrop_override(int mode) { g_test_backdrop_override = mode; }
void ui_win_test_force_no_dcomp(bool enable) { g_test_force_no_dcomp = enable; }
void ui_win_test_fail_next_extend_frame(bool enable) { g_test_fail_extend_frame = enable; }
#endif

static BOOL CALLBACK win_wake_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    g_global_wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    return TRUE;
}

static HANDLE win_global_wake_event(void) {
    InitOnceExecuteOnce(&g_wake_once, win_wake_init_cb, NULL, NULL);
    return g_global_wake_event;
}

static BOOL CALLBACK win_reg_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    HMODULE advapi = LoadLibraryExW(L"advapi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (advapi) {
        g_reg_get_value_w = (PFN_RegGetValueW)(void *)GetProcAddress(advapi, "RegGetValueW");
    }
    return TRUE;
}

static PFN_RegGetValueW win_reg_get_value_w(void) {
    InitOnceExecuteOnce(&g_reg_once, win_reg_init_cb, NULL, NULL);
    return g_reg_get_value_w;
}

static bool win_reg_read_dword(PFN_RegGetValueW reg_get, const wchar_t *subkey, const wchar_t *name, DWORD *out) {
    if (!reg_get || !subkey || !name || !out) return false;
    DWORD val = 0u;
    DWORD sz = (DWORD)sizeof(val);
    if (reg_get(HKEY_CURRENT_USER, subkey, name, RRF_RT_REG_DWORD, NULL, &val, &sz) != ERROR_SUCCESS) {
        return false;
    }
    *out = val;
    return true;
}
static LARGE_INTEGER        g_qpc_freq = { 0 };
static const wchar_t        g_wndclass_name[] = L"BloodUiWindowClass";
static SRWLOCK              g_wndclass_lock = SRWLOCK_INIT;
static HINSTANCE            g_wndclass_hinst = NULL;
static uint32_t             g_wndclass_refs = 0u;
static bool                 g_wndclass_owned = false;

static LRESULT CALLBACK blood_win_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

static BOOL CALLBACK win_global_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    (void)SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HMODULE shcore = LoadLibraryExW(L"shcore.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (shcore) {
        g_get_dpi_for_monitor = (PFN_GetDpiForMonitor)(void *)GetProcAddress(shcore, "GetDpiForMonitor");
    }
    (void)win_reg_get_value_w();
    // Resolve this image's HMODULE (not the host EXE's) so multiple Blood UI DLLs in one process
    // register separate application-local (hInstance, className) entries instead of sharing a WndProc.
    HMODULE self_mod = NULL;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            g_wndclass_name,
            &self_mod
        ) && self_mod) {
        g_wndclass_hinst = self_mod;
    }
    (void)win_global_wake_event();
    return TRUE;
}

static void ensure_win_init(void) {
    InitOnceExecuteOnce(&g_win_init_once, win_global_init_cb, NULL, NULL);
}

static BOOL CALLBACK win_probe_backdrop_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    BOOL comp = FALSE;
    if (FAILED(DwmIsCompositionEnabled(&comp)) || !comp) return TRUE;
    // Probe DWMWA_SYSTEMBACKDROP_TYPE (Windows 11 22H2+, build 22621) directly on a hidden
    // top-level system-class window so detection uses only documented APIs and ignores missing
    // executable compatibility manifests (unlike VerifyVersionInfoW/GetVersionExW).
    HWND probe = CreateWindowExW(
        0u, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, NULL, NULL
    );
    if (!probe) return FALSE;
    int backdrop = DWMSBT_TRANSIENTWINDOW;
    HRESULT hr = DwmSetWindowAttribute(probe, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
    DestroyWindow(probe);
    g_backdrop_supported = SUCCEEDED(hr);
    return TRUE;
}

static bool win_supports_system_backdrop(void) {
#ifdef UI_WIN_TEST
    if (g_test_backdrop_override >= 0) return g_test_backdrop_override != 0;
#endif
    // Establish process DPI awareness before creating the one-time probe HWND.
    ensure_win_init();
    if (!InitOnceExecuteOnce(&g_backdrop_once, win_probe_backdrop_cb, NULL, NULL)) return false;
    return g_backdrop_supported;
}

static bool win_wndclass_acquire(void) {
    HINSTANCE hinst = g_wndclass_hinst;
    if (!hinst) return false;
    AcquireSRWLockExclusive(&g_wndclass_lock);
    if (g_wndclass_refs == UINT32_MAX) {
        ReleaseSRWLockExclusive(&g_wndclass_lock);
        return false;
    }
    if (g_wndclass_refs > 0u) {
        g_wndclass_refs++;
        ReleaseSRWLockExclusive(&g_wndclass_lock);
        return true;
    }
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    // Deliver repeated client clicks as WM_*BUTTONDOWN (EV_DOWN) rather than WM_*BUTTONDBLCLK.
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = blood_win_wndproc;
    wc.hInstance = hinst;
    HINSTANCE exe_inst = GetModuleHandleW(NULL);
    if (exe_inst) {
        wc.hIcon = (HICON)LoadImageW(
            exe_inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
            GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED
        );
        wc.hIconSm = (HICON)LoadImageW(
            exe_inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED
        );
    }
    wc.hCursor = NULL; // Managed per-window in WM_SETCURSOR
    wc.hbrBackground = NULL; // Avoid white GDI flash before first D3D12 frame
    wc.lpszClassName = g_wndclass_name;
    bool ok = false;
    if (RegisterClassExW(&wc) != 0) {
        g_wndclass_owned = true;
        ok = true;
    } else if (GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
        // Reuse an existing class only when it already targets this module's WndProc;
        // fail closed instead of unregistering or dispatching into a foreign class.
        WNDCLASSEXW existing;
        memset(&existing, 0, sizeof(existing));
        existing.cbSize = sizeof(existing);
        if (GetClassInfoExW(hinst, g_wndclass_name, &existing)
            && existing.lpfnWndProc == blood_win_wndproc) {
            // Preserve g_wndclass_owned so a prior failed UnregisterClassW retries on next close.
            ok = true;
        }
    }
    if (ok) g_wndclass_refs = 1u;
    ReleaseSRWLockExclusive(&g_wndclass_lock);
    return ok;
}

static void win_wndclass_release(void) {
    HINSTANCE hinst = g_wndclass_hinst;
    AcquireSRWLockExclusive(&g_wndclass_lock);
    if (g_wndclass_refs > 0u) {
        g_wndclass_refs--;
        if (g_wndclass_refs == 0u && g_wndclass_owned && hinst) {
            // Unregister when the last window closes so DLL unload leaves no stale class behind
            // without running UnregisterClassW under DllMain's loader lock.
            if (UnregisterClassW(g_wndclass_name, hinst)) {
                g_wndclass_owned = false;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_wndclass_lock);
}

static BOOL CALLBACK win_qpc_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    (void)QueryPerformanceFrequency(&g_qpc_freq);
    return TRUE;
}

static void ensure_qpc_init(void) {
    InitOnceExecuteOnce(&g_qpc_once, win_qpc_init_cb, NULL, NULL);
}

static uint64_t mono_ns(void) {
    ensure_qpc_init();
    LARGE_INTEGER now = { 0 };
    if (!QueryPerformanceCounter(&now) || g_qpc_freq.QuadPart <= 0) return 0uLL;
    uint64_t ticks = (uint64_t)now.QuadPart;
    uint64_t freq = (uint64_t)g_qpc_freq.QuadPart;
    uint64_t sec = ticks / freq;
    uint64_t rem = ticks % freq;
    return sec * 1000000000uLL + (rem * 1000000000uLL) / freq;
}

static float monitor_dpi_scale(HMONITOR mon, HWND fallback_hwnd) {
    if (mon && g_get_dpi_for_monitor) {
        UINT dx = 96u, dy = 96u;
        // MDT_EFFECTIVE_DPI == 0
        if (SUCCEEDED(g_get_dpi_for_monitor(mon, 0, &dx, &dy)) && dx >= 48u) {
            return (float)dx / 96.0f;
        }
    }
    if (fallback_hwnd) {
        UINT dpi = GetDpiForWindow(fallback_hwnd);
        if (dpi >= 48u) return (float)dpi / 96.0f;
    }
    return 1.0f;
}

// -----------------------------------------------------------------------------
// Shell state & 16-slot ABA-safe handle table
// -----------------------------------------------------------------------------
typedef struct WinHotkeySlot {
    bool     used;
    uint32_t id;
} WinHotkeySlot;

typedef struct WinRectF {
    float x;
    float y;
    float w;
    float h;
} WinRectF;

// Retained last onscreen caller frame for unified_toolbar windows with host-drawn caption buttons.
// Allows instant redraw on caption hover/press/activation changes even when the app loop is idle,
// while also serving as the reusable append buffer so caller arrays are never mutated.
typedef struct WinCaptionFrame {
    bool        valid;
    uint32_t    w_pt;
    uint32_t    h_pt;
    float       scale;
    float       sidebar_w_pt;
    uint64_t    flags;
    uint32_t    ic_prefix;
    QuadInst   *quads;
    size_t      quads_cap;
    uint32_t    qn;
    TriInst    *tris;
    size_t      tris_cap;
    uint32_t    tn;
    TextRun    *runs;
    size_t      runs_cap;
    uint32_t    rn;
    uint8_t    *text;
    size_t      text_cap;
    size_t      tlen;
    StrokeInst *strokes;
    size_t      strokes_cap;
    uint32_t    sn;
    ImageInst  *images;
    size_t      images_cap;
    uint32_t    in_n;
    ClipRect   *clips;
    size_t      clips_cap;
    uint32_t    cn;
} WinCaptionFrame;

typedef struct WinShell {
    SRWLOCK           mu;
    // Serializes a11y readers/update/announce against adopt; lock order is always a11y_mu -> mu.
    SRWLOCK           a11y_mu;
    uint64_t          self_handle;
    DWORD             owner_tid;
    HWND              hwnd;
    HANDLE            wake_event;
    HANDLE            hires_timer;
    bool              hires_timer_tried;
    bool              wake_signaled;
    UiShellCore       core;

    // Surface & GPU
    bool              headless;
    bool              headless_daemon;
    bool              custom_headless;
    bool              prefer_warp;
    bool              hidden;
    bool              has_presented;
    bool              cloaked;
    bool              cloak_disabled_transitions;
    uint32_t          reveal_fail_count;
    bool              pending_activate;
    bool              suppress_dpi_suggested;
    bool              is_panel;
    bool              is_overlay;
    bool              unified_toolbar;
    bool              no_key;
    bool              activating;
    bool              ignores_mouse;
    bool              wants_glass;
    bool              glass_dark;
    bool              dwm_glass_applied;
    bool              uses_dcomp;
    uint32_t          resizing_programmatic_depth;
    bool              fullscreen;
    bool              in_fullscreen_toggle;
    bool              screen_share_private;
    bool              mouse_tracked;
    bool              nc_mouse_tracked;
    bool              win_active;
    bool              in_present;
    int               nc_hover;   // 0 or HTMINBUTTON / HTMAXBUTTON / HTCLOSE
    int               nc_pressed; // 0 or HTMINBUTTON / HTMAXBUTTON / HTCLOSE
    uint8_t           buttons_down; // bit 0 left, bit 1 right, bit 2 middle
    bool              focused;
    bool              has_origin;
    bool              theme_light;

    // Unified titlebar configuration & per-window icons (owner thread only)
    float             titlebar_h_pt;
    uint32_t          titlebar_flags;
    WinRectF         *titlebar_rects;
    uint32_t          titlebar_rect_count;
    HICON             icon_small;
    HICON             icon_big;
    bool              has_custom_icon;

    uint32_t          w_pt;
    uint32_t          h_pt;
    float             min_w_pt;
    float             min_h_pt;
    float             scale;             // Monitor DPI scale (dpi / 96.0f)
    float             pending_dpi_scale; // Target DPI scale during cross-DPI SetWindowPos (else 0)
    float             ui_scale;          // User logical UI scale (0.75..1.60)
    float             win_x;
    float             win_y;
    WINDOWPLACEMENT   saved_placement;
    DWORD             saved_style;
    HCURSOR           hcursor;
    uint32_t          last_mods;
    uint16_t          pending_high_surrogate;
    uint16_t          consumed_keys; // Bitmask of win_consumable_key_bit() for suppressed initial presses.
    int32_t           pending_char_key;
    int32_t           pending_char_sc;
    char              title[UI_WIN_TITLE_CAP];

    // DirectComposition & D3D12
    BloodDCompDevice      *dcomp_dev;
    BloodDCompTarget      *dcomp_target;
    BloodDCompVisual      *dcomp_visual;
    BloodDCompEffectGroup *dcomp_effect;
    bool                   dcomp_effect_attached;
    float                  opacity;
    void                  *bound_swapchain;
    uint64_t          bound_swapchain_gen;
    UiGpu            *gpu;
    UiWinA11y        *a11y;
    bool              com_init;

    // Animation, live --frames limit & headless script
    bool              animating;
    uint64_t          next_tick_ns;
    int               script_step;
    int               script_len;
    // Finite poll limit from --frames N in silent headless mode (0 = unlimited).
    int               max_frames;
    int               live_frame_limit;
    uint32_t          live_frames_presented;
    bool              live_quit_sent;
    char              png_buf[4096];
    const char       *png_path;
    uint32_t          last_quads;
    uint32_t          last_runs;
    uint32_t          last_strokes;
    uint32_t          last_images;
    uint32_t          paint_n;
    uint32_t          relayout_n;
    uint32_t          rebuild_n;
    uint64_t          gpu_us[BENCH_MAX];
    uint32_t          gpu_n;

    // Hotkeys
    WinHotkeySlot    *hotkeys;
    size_t            hotkeys_cap;

    // Event inbox (coalescing ring)
    HostEvent         inbox[INBOX_CAP];
    uint32_t          head;
    uint32_t          tail;
    bool              quit_pending;
    uint32_t          quit_pending_mods;
    uint64_t          quit_pending_ns;
    bool              queued_resize_synthetic;

    // IMM32 IME staging
    UiImeCursor       ime_cursor;
    UiImeBuf          ime_preedit;
    UiImeCommitQueue  ime_commits;

    // Reusable scratch buffers for lowering IconRun entries into TextRuns.
    TextRun          *icon_runs;
    size_t            icon_runs_cap;
    uint8_t          *icon_text;
    size_t            icon_text_cap;
    ClipRect         *icon_clips;
    size_t            icon_clips_cap;

    // Reusable scratch / replay buffers for host-injected unified titlebar caption buttons.
    WinCaptionFrame   cap_frame;
} WinShell;

static UiHostTable g_shells = UI_HOST_TABLE_INIT;

#define BORROW_SHELL(var, host) UI_HOST_BORROW(WinShell, var, &g_shells, (host))

// Per-thread creation context: during CreateWindowExW the shell is not yet published in
// g_shells, so blood_win_wndproc resolves it from this thread-local pair until alloc succeeds.
static _Thread_local WinShell *tl_win_creating_shell = NULL;
static _Thread_local HWND      tl_win_creating_hwnd = NULL;

static bool match_shell_hwnd(void *ptr, void *ctx) {
    WinShell *cand = (WinShell *)ptr;
    return !cand->headless && cand->hwnd == (HWND)ctx;
}

// Acquires an active borrow on the live shell owning hwnd and outputs its generation handle.
static WinShell *borrow_shell_for_hwnd(HWND hwnd, uint64_t *handle_out) {
    if (handle_out) *handle_out = 0uLL;
    if (!hwnd) return NULL;
    return (WinShell *)ui_host_table_borrow_matching(
        &g_shells, match_shell_hwnd, (void *)hwnd, handle_out
    );
}

static bool win_live_enter(uint64_t host) {
    BORROW_SHELL(s, host);
    return s && ui_shell_core_live_enter(&s->core);
}

static void win_live_leave(uint64_t host) {
    BORROW_SHELL(s, host);
    if (s) (void)ui_shell_core_live_leave(&s->core);
}

static _Thread_local bool          tl_win_in_live_cb = false;
static _Thread_local UiLiveEventFn tl_win_live_fn = NULL;
static _Thread_local uint64_t      tl_win_live_ctx = 0uLL;

// -----------------------------------------------------------------------------
// Inbox, wake & geometry helpers
// -----------------------------------------------------------------------------
static float ui_scale_of(const WinShell *s) {
    return (s && s->ui_scale > 0.0f) ? s->ui_scale : 1.0f;
}

static float effective_scale(const WinShell *s) {
    float bs = (s && s->scale > 0.0f) ? s->scale : 1.0f;
    float es = bs * ui_scale_of(s);
    return es < 0.5f ? 0.5f : es;
}

static int32_t clamp_fp16(double v) {
    if (!isfinite(v)) return 0;
    double scaled = v * 16.0;
    if (scaled < -160000000.0) return -160000000;
    if (scaled > 160000000.0) return 160000000;
    return (int32_t)llround(scaled);
}

static float clamp_min_dim_pt(float v) {
    if (!(v > 0.0f)) return 0.0f;
    return v > 16384.0f ? 16384.0f : v;
}

static bool push_core_locked(WinShell *s, HostEvent ev) {
    if (s->head != s->tail) {
        uint32_t last = (s->tail + INBOX_CAP - 1u) % INBOX_CAP;
        HostEvent *prev = &s->inbox[last];
        if (ev.kind == EV_RESIZE && prev->kind == EV_RESIZE && prev->mods == ev.mods) {
            prev->a = ev.a;
            prev->b = ev.b;
            prev->t_ns = ev.t_ns;
            if (ev.mods == 0u) s->queued_resize_synthetic = false;
            return true;
        }
        if (ev.kind == EV_MOVE && prev->kind == EV_MOVE && prev->mods == ev.mods) {
            prev->a = ev.a;
            prev->b = ev.b;
            prev->t_ns = ev.t_ns;
            return true;
        }
        if (ev.kind == EV_TICK
            && prev->kind == EV_TICK && prev->mods == ev.mods && prev->a == ev.a && prev->b == ev.b) {
            prev->t_ns = ev.t_ns;
            return true;
        }
    }
    uint32_t next = (s->tail + 1u) % INBOX_CAP;
    if (next == s->head) {
        if (ev.kind == EV_QUIT) return false;
        if (!ui_inbox_is_never_drop(ev.kind)) return false;
        if (!ui_inbox_evict_one(s->inbox, INBOX_CAP, s->head, &s->tail)) return false;
        next = (s->tail + 1u) % INBOX_CAP;
    }
    s->inbox[s->tail] = ev;
    s->tail = next;
    if (ev.kind == EV_RESIZE && ev.mods == 0u) s->queued_resize_synthetic = false;
    return true;
}

static bool push_locked(WinShell *s, HostEvent ev) {
    if (ev.kind == EV_QUIT) {
        if (!s->quit_pending && push_core_locked(s, ev)) return true;
        ui_inbox_latch_quit(&s->quit_pending, &s->quit_pending_mods, &s->quit_pending_ns, ev.mods, ev.t_ns);
        return true;
    }
    return push_core_locked(s, ev);
}

static bool flush_quit_locked(WinShell *s) {
    if (!s->quit_pending) return false;
    if (push_core_locked(s, (HostEvent){ .kind = EV_QUIT, .mods = s->quit_pending_mods, .t_ns = s->quit_pending_ns })) {
        s->quit_pending = false;
        s->quit_pending_mods = 0u;
        s->quit_pending_ns = 0uLL;
        return true;
    }
    return false;
}

static void win_patch_synthetic_resize_locked(WinShell *s) {
    if (!s || !s->queued_resize_synthetic) return;
    for (uint32_t idx = s->head; idx != s->tail; idx = (idx + 1u) % INBOX_CAP) {
        if (s->inbox[idx].kind == EV_RESIZE && s->inbox[idx].mods == 0u) {
            s->inbox[idx].a = (int32_t)(s->w_pt * 16u);
            s->inbox[idx].b = (int32_t)(s->h_pt * 16u);
            break;
        }
    }
}

static void inbox_drop_resize_locked(WinShell *s) {
    uint32_t dst = s->head;
    for (uint32_t src = s->head; src != s->tail; src = (src + 1u) % INBOX_CAP) {
        if (s->inbox[src].kind == EV_RESIZE) {
            if (s->inbox[src].mods == 0u) s->queued_resize_synthetic = false;
            continue;
        }
        if (dst != src) s->inbox[dst] = s->inbox[src];
        dst = (dst + 1u) % INBOX_CAP;
    }
    s->tail = dst;
}

static bool push_event_shell(WinShell *s, HostEvent ev) {
    AcquireSRWLockExclusive(&s->mu);
    bool ok = push_locked(s, ev);
    ReleaseSRWLockExclusive(&s->mu);
    return ok;
}

static void signal_wake_post_hwnd(WinShell *s) {
    if (!s || !s->hwnd) return;
    if (ui_shell_wake_claim(&s->core.wake)) {
        if (!PostMessageW(s->hwnd, WM_APP_WAKE, 0u, 0)) {
            ui_shell_wake_cancel(&s->core.wake);
        }
    }
}

static void signal_wake(WinShell *s) {
    if (!s) return;
    AcquireSRWLockExclusive(&s->mu);
    s->wake_signaled = true;
    if (s->wake_event) (void)SetEvent(s->wake_event);
    ReleaseSRWLockExclusive(&s->mu);
    signal_wake_post_hwnd(s);
}

static inline bool win_shell_non_activating(const WinShell *s) {
    return s->no_key || (s->is_panel && !s->activating);
}

static bool match_live_inbox_pending(void *ptr, void *ctx) {
    WinShell *cand = (WinShell *)ptr;
    DWORD tid = *(const DWORD *)ctx;
    if (cand->headless || cand->owner_tid != tid) return false;
    AcquireSRWLockShared(&cand->mu);
    bool pending = (cand->head != cand->tail) || cand->quit_pending || cand->wake_signaled;
    ReleaseSRWLockShared(&cand->mu);
    return pending;
}

static bool any_live_inbox_pending(void) {
    DWORD tid = GetCurrentThreadId();
    return ui_host_table_for_each(&g_shells, match_live_inbox_pending, &tid);
}

typedef struct WinQuitFanOutCtx {
    DWORD    tid;
    uint64_t ts;
} WinQuitFanOutCtx;

static bool visit_fan_out_quit(void *ptr, void *ctx_ptr) {
    WinShell *cand = (WinShell *)ptr;
    const WinQuitFanOutCtx *ctx = (const WinQuitFanOutCtx *)ctx_ptr;
    if (cand->headless || cand->owner_tid != ctx->tid) return false;
    AcquireSRWLockExclusive(&cand->mu);
    (void)push_locked(cand, (HostEvent){ .kind = EV_QUIT, .mods = UI_QUIT_APP, .t_ns = ctx->ts });
    if (cand->wake_event) (void)SetEvent(cand->wake_event);
    ReleaseSRWLockExclusive(&cand->mu);
    return false;
}

static void fan_out_quit_app(void) {
    WinQuitFanOutCtx ctx = { .tid = GetCurrentThreadId(), .ts = mono_ns() };
    (void)ui_host_table_for_each(&g_shells, visit_fan_out_quit, &ctx);
}

typedef struct WinAnimSibCtx {
    const WinShell *self;
    DWORD           tid;
    uint64_t        ids[UI_MAX_WINDOWS];
    uint32_t        count;
} WinAnimSibCtx;

static bool collect_anim_sibling_handles(void *ptr, void *ctx_ptr) {
    const WinShell *cand = (const WinShell *)ptr;
    WinAnimSibCtx *ctx = (WinAnimSibCtx *)ctx_ptr;
    if (cand == ctx->self || cand->headless || cand->owner_tid != ctx->tid) return false;
    if (cand->self_handle == 0uLL || cand->hidden || !cand->animating || !cand->gpu) return false;
    if (ctx->count < UI_MAX_WINDOWS) {
        ctx->ids[ctx->count++] = cand->self_handle;
    }
    return false;
}

static void wake_shell_for_close(void *ptr) {
    WinShell *s = (WinShell *)ptr;
    if (!s) return;
    (void)ui_shell_core_begin_close(&s->core);
    if (s->wake_event) (void)SetEvent(s->wake_event);
    if (s->hwnd) (void)PostMessageW(s->hwnd, WM_APP_WAKE, 0u, 0);
}

static void on_a11y_action(void *ctx, uint32_t action, uint64_t node_id) {
    WinShell *s = (WinShell *)ctx;
    if (!s) return;
    HostEvent ev = {
        .kind = UI_EV_A11Y_ACTION,
        .mods = action,
        .a = (int32_t)(uint32_t)(node_id & 0xFFFFFFFFuLL),
        .b = (int32_t)(uint32_t)(node_id >> 32),
        .t_ns = mono_ns(),
    };
    AcquireSRWLockExclusive(&s->mu);
    bool ok = push_locked(s, ev);
    if (ok && s->wake_event) (void)SetEvent(s->wake_event);
    ReleaseSRWLockExclusive(&s->mu);
    if (ok) signal_wake_post_hwnd(s);
}

// -----------------------------------------------------------------------------
// Keyboard, Modifier & Surrogate-Pair Decoding
// -----------------------------------------------------------------------------
static bool win_is_altgr(void) {
    return ((GetKeyState(VK_CONTROL) & 0x8000) != 0) && ((GetKeyState(VK_RMENU) & 0x8000) != 0);
}

static uint32_t win_current_mods(void) {
    uint32_t m = 0u;
    if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) m |= UI_MOD_CMD;
    if ((GetKeyState(VK_SHIFT) & 0x8000) != 0)   m |= UI_MOD_SHIFT;
    if ((GetKeyState(VK_MENU) & 0x8000) != 0)    m |= UI_MOD_OPT;
    if (((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) != 0) m |= UI_MOD_CTRL;
    return m;
}

static inline uint8_t win_wparam_buttons(WPARAM wp) {
    uint8_t m = 0u;
    if (wp & MK_LBUTTON) m |= (uint8_t)(1u << UI_BUTTON_LEFT);
    if (wp & MK_RBUTTON) m |= (uint8_t)(1u << UI_BUTTON_RIGHT);
    if (wp & MK_MBUTTON) m |= (uint8_t)(1u << UI_BUTTON_MIDDLE);
    return m;
}

// Win32 WM_KEYDOWN/WM_SYSKEYDOWN/WM_CHAR/WM_UNICHAR set bit 30 (previous key state down) and
// bit 31 (KF_UP transition to released; e.g. Alt+Numpad WM_CHAR from WM_SYSKEYUP). Require
// bit 30 set and bit 31 clear so only held-down repeats carry UI_MOD_REPEAT.
uint32_t ui_win_repeat_mod(uint64_t lparam_bits) {
    return ((lparam_bits & ((1uLL << 30) | (1uLL << 31))) == (1uLL << 30)) ? UI_MOD_REPEAT : 0u;
}

static inline uint32_t win_repeat_mod(LPARAM lp) {
    return ui_win_repeat_mod((uint64_t)(uintptr_t)lp);
}

bool ui_win_should_accept_char(uint32_t mods, bool is_altgr) {
    if (is_altgr) return true;
    return (mods & (UI_MOD_CMD | UI_MOD_CTRL | UI_MOD_OPT)) == 0u;
}

static inline int32_t win_lparam_scancode(LPARAM lp) {
    return (int32_t)(((uintptr_t)lp >> 16) & 0x1FFu);
}

static inline bool win_is_bare_alt(uint32_t mods, bool altgr) {
    return !altgr
        && (mods & UI_MOD_OPT) != 0u
        && (mods & (UI_MOD_CMD | UI_MOD_CTRL | UI_MOD_SHIFT)) == 0u;
}

static inline bool win_is_alt_numpad(uint32_t vk, uint32_t mods, bool altgr) {
    return !altgr
        && vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9
        && (mods & UI_MOD_OPT) != 0u
        && (mods & (UI_MOD_CMD | UI_MOD_CTRL)) == 0u;
}

// Tracks keys whose initial press may be consumed by the shell/OS (bare F11, Alt+F4, bare
// Alt+Space, Alt+Numpad digits) so repeats and key-ups keep the initial press decision even if
// modifiers change before release.
static inline uint16_t win_consumable_key_bit(uint32_t vk) {
    if (vk == VK_F11) return (uint16_t)(1u << 0);
    if (vk == VK_F4) return (uint16_t)(1u << 1);
    if (vk == VK_SPACE) return (uint16_t)(1u << 2);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return (uint16_t)(1u << (3u + (vk - VK_NUMPAD0)));
    }
    return 0u;
}

int32_t ui_win_mapvk_char_to_scalar(uint32_t raw) {
    // MapVirtualKeyW marks dead keys (diacritics) with the high bit; do not treat them as base keys.
    if ((raw & 0x80000000u) != 0u) return 0;
    uint32_t mapped = raw & 0xFFFFu;
    if (mapped >= 'A' && mapped <= 'Z') mapped += 32u;
    if (mapped >= 32u && mapped != 127u
        && (mapped < 0xD800u || mapped > 0xDFFFu)
        && (mapped < 0xF700u || mapped > 0xF8FFu)) {
        return (int32_t)mapped;
    }
    return 0;
}

static int32_t win_vk_base_scalar(uint32_t vk) {
    if (vk >= 'A' && vk <= 'Z') return (int32_t)(vk + 32u);
    if (vk >= '0' && vk <= '9') return (int32_t)vk;
    return ui_win_mapvk_char_to_scalar((uint32_t)MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR));
}

static inline void win_clear_pending_char(WinShell *s) {
    s->pending_char_key = 0;
    s->pending_char_sc = 0;
}

// Resolves the unshifted base scalar for a completed WM_CHAR / WM_UNICHAR so EV_TEXT.a pairs
// overlapping shifted presses (e.g. Shift+2, Shift+3, release 2) with their UI_EV_KEY_UP.
static int32_t win_take_char_base_key(WinShell *s, LPARAM lp) {
    // Alt+Numpad delivers WM_CHAR on Alt release (KF_UP, bit 31); it has no printable key release.
    if ((((uintptr_t)lp >> 31) & 1u) != 0u) return 0;
    int32_t sc = win_lparam_scancode(lp);
    if (s->pending_char_key != 0 && s->pending_char_sc == sc) {
        int32_t base = s->pending_char_key;
        win_clear_pending_char(s);
        return base;
    }
    if (sc != 0) {
        UINT sc_ex = ((uint32_t)sc & 0x100u) != 0u
            ? (0xE000u | ((uint32_t)sc & 0xFFu))
            : ((uint32_t)sc & 0xFFu);
        UINT vk = MapVirtualKeyW(sc_ex, MAPVK_VSC_TO_VK_EX);
        if (vk != 0u && ui_win_vk_to_key(vk) == 0) {
            return win_vk_base_scalar(vk);
        }
    }
    return 0;
}

int32_t ui_win_vk_to_key(uint32_t vk) {
    switch (vk) {
        case VK_TAB:    return UI_KEY_TAB;
        case VK_RETURN: return UI_KEY_ENTER;
        case VK_ESCAPE: return UI_KEY_ESCAPE;
        case VK_SPACE:  return UI_KEY_SPACE;
        case VK_BACK:   return UI_KEY_BACKSPACE;
        case VK_UP:     return UI_KEY_UP;
        case VK_DOWN:   return UI_KEY_DOWN;
        case VK_LEFT:   return UI_KEY_LEFT;
        case VK_RIGHT:  return UI_KEY_RIGHT;
        case VK_F1:     return UI_KEY_F1;
        case VK_F2:     return UI_KEY_F2;
        case VK_F3:     return UI_KEY_F3;
        case VK_F4:     return UI_KEY_F4;
        case VK_F5:     return UI_KEY_F5;
        case VK_F6:     return UI_KEY_F6;
        case VK_F7:     return UI_KEY_F7;
        case VK_F8:     return UI_KEY_F8;
        case VK_F9:     return UI_KEY_F9;
        case VK_F10:    return UI_KEY_F10;
        case VK_F11:    return UI_KEY_F11;
        case VK_F12:    return UI_KEY_F12;
        case VK_INSERT: return UI_KEY_INSERT;
        case VK_DELETE: return UI_KEY_DELETE;
        case VK_HOME:   return UI_KEY_HOME;
        case VK_END:    return UI_KEY_END;
        case VK_PRIOR:  return UI_KEY_PAGE_UP;
        case VK_NEXT:   return UI_KEY_PAGE_DOWN;
        default:        return 0;
    }
}

uint32_t ui_win_decode_wm_char(uint16_t *pending_high, uint32_t wparam) {
    if (!pending_high) return 0u;
    if (wparam <= 0xFFFFu) {
        uint16_t u = (uint16_t)wparam;
        if (IS_HIGH_SURROGATE(u)) {
            *pending_high = u;
            return 0u;
        }
        if (IS_LOW_SURROGATE(u)) {
            uint16_t hi = *pending_high;
            *pending_high = 0u;
            if (hi == 0u) return 0u;
            return 0x10000u + (((uint32_t)(hi - 0xD800u) << 10) | (uint32_t)(u - 0xDC00u));
        }
        *pending_high = 0u;
        if (u >= 0x20u && u != 0x7Fu && (u < 0xF700u || u > 0xF8FFu)) return (uint32_t)u;
        return 0u;
    }
    *pending_high = 0u;
    if (wparam >= 0x20u && wparam <= 0x10FFFFu && !(wparam >= 0xD800u && wparam <= 0xDFFFu)
        && wparam != 0x7Fu && (wparam < 0xF700u || wparam > 0xF8FFu)) {
        return wparam;
    }
    return 0u;
}

static void maybe_push_mods(WinShell *s, uint32_t cur_mods, uint64_t ts) {
    if (s->last_mods != cur_mods) {
        s->last_mods = cur_mods;
        (void)push_event_shell(s, (HostEvent){ .kind = UI_EV_MODS, .mods = cur_mods, .t_ns = ts });
    }
}

// -----------------------------------------------------------------------------
// Win32 Clipboard UTF-8 <-> UTF-16 (CF_UNICODETEXT)
// -----------------------------------------------------------------------------
// Another process (such as a clipboard manager or viewer) can briefly hold the
// Win32 clipboard lock and cause OpenClipboard to fail with ERROR_ACCESS_DENIED.
static bool win_open_clipboard(HWND hwnd) {
    static const DWORD k_delays_ms[] = { 1u, 2u, 4u, 8u, 16u };
    const size_t retries = sizeof(k_delays_ms) / sizeof(k_delays_ms[0]);
    for (size_t attempt = 0u; ; attempt++) {
        if (OpenClipboard(hwnd)) return true;
        if (attempt >= retries || GetLastError() != ERROR_ACCESS_DENIED) return false;
        Sleep(k_delays_ms[attempt]);
    }
}

bool ui_win_clipboard_set_utf8(uint64_t host, const uint8_t *utf8, uint64_t len) {
    BORROW_SHELL(s, host);
    if (!s || s->headless || !s->hwnd) return false;
    if (!utf8 && len > 0uLL) return false;
    if (len > (uint64_t)INT32_MAX) return false;
    size_t valid = len > 0uLL ? ui_utf8_clamp(utf8, (size_t)len, (size_t)len) : 0u;
    int wlen = valid > 0u ? MultiByteToWideChar(CP_UTF8, 0u, (const char *)utf8, (int)valid, NULL, 0) : 0;
    if (valid > 0u && wlen <= 0) return false;

    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, ((size_t)wlen + 1u) * sizeof(wchar_t));
    if (!hmem) return false;
    wchar_t *dst = (wchar_t *)GlobalLock(hmem);
    if (!dst) {
        GlobalFree(hmem);
        return false;
    }
    if (wlen > 0) {
        int written = MultiByteToWideChar(CP_UTF8, 0u, (const char *)utf8, (int)valid, dst, wlen);
        if (written <= 0) {
            GlobalUnlock(hmem);
            GlobalFree(hmem);
            return false;
        }
        dst[written] = L'\0';
    } else {
        dst[0] = L'\0';
    }
    GlobalUnlock(hmem);

    if (!win_open_clipboard(s->hwnd)) {
        GlobalFree(hmem);
        return false;
    }
    bool ok = false;
    if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, hmem) != NULL) {
        ok = true; // OS owns hmem now
    } else {
        GlobalFree(hmem);
    }
    CloseClipboard();
    return ok;
}

uint64_t ui_win_clipboard_get_utf8(uint64_t host, uint8_t *out, uint64_t out_cap) {
    BORROW_SHELL(s, host);
    if (!s || s->headless || !s->hwnd) return 0uLL;
    if (!win_open_clipboard(s->hwnd)) return 0uLL;
    uint64_t result = 0uLL;
    HANDLE hdata = GetClipboardData(CF_UNICODETEXT);
    if (hdata) {
        SIZE_T gbytes = GlobalSize(hdata);
        size_t max_wchars = (size_t)(gbytes / sizeof(wchar_t));
        const wchar_t *src = max_wchars > 0u ? (const wchar_t *)GlobalLock(hdata) : NULL;
        if (src) {
            size_t wlen = wcsnlen(src, max_wchars);
            if (wlen > 0u && wlen <= (size_t)INT32_MAX) {
                int need = WideCharToMultiByte(CP_UTF8, 0u, src, (int)wlen, NULL, 0, NULL, NULL);
                if (need > 0) {
                    if (!out || out_cap == 0uLL) {
                        result = (uint64_t)need;
                    } else if ((uint64_t)need <= out_cap) {
                        int got = WideCharToMultiByte(CP_UTF8, 0u, src, (int)wlen, (char *)out, need, NULL, NULL);
                        if (got > 0) {
                            result = (uint64_t)got;
                            if (result < out_cap) out[result] = 0u;
                        }
                    }
                }
            }
            GlobalUnlock(hdata);
        }
    }
    CloseClipboard();
    return result;
}

// -----------------------------------------------------------------------------
// DWM, DirectComposition & IMM32 helpers
// -----------------------------------------------------------------------------
static COLORREF win_dwm_border_color(bool active) {
    if (!active) return (COLORREF)DWMWA_COLOR_DEFAULT;
    PFN_RegGetValueW reg_get = win_reg_get_value_w();
    static const wchar_t k_subkey[] = L"Software\\Microsoft\\Windows\\DWM";
    DWORD prev = 0u;
    if (!win_reg_read_dword(reg_get, k_subkey, L"ColorPrevalence", &prev) || prev == 0u) {
        return (COLORREF)DWMWA_COLOR_DEFAULT;
    }
    DWORD acc = 0u;
    if (!win_reg_read_dword(reg_get, k_subkey, L"AccentColor", &acc)) {
        return (COLORREF)DWMWA_COLOR_DEFAULT;
    }
    // DWM stores AccentColor as 0xAABBGGRR; low 24 bits are already COLORREF (0x00BBGGRR).
    return (COLORREF)(acc & 0x00FFFFFFu);
}

static void apply_dwm_border(WinShell *s) {
    if (!s || s->headless || !s->hwnd || s->is_overlay || s->is_panel || !s->unified_toolbar) return;
    COLORREF cr = win_dwm_border_color(s->win_active);
    (void)DwmSetWindowAttribute(s->hwnd, DWMWA_BORDER_COLOR, &cr, sizeof(cr));
}

static bool apply_dwm_attributes(WinShell *s) {
    if (!s || s->headless || !s->hwnd) return false;
    BOOL dark = s->wants_glass
        ? (s->glass_dark ? TRUE : FALSE)
        : (s->theme_light ? FALSE : TRUE);

    // Keep DWMSBT_MAINWINDOW on standard windows even when EnableTransparency == 0: Windows 11 DWM
    // falls back to a solid dark/light surface automatically, whereas DWMSBT_NONE removes the
    // backdrop behind alpha == 0 pixels on WS_EX_NOREDIRECTIONBITMAP surfaces.
    int default_backdrop = (s->is_overlay || s->is_panel) ? DWMSBT_NONE : DWMSBT_MAINWINDOW;
    int backdrop = (!s->is_overlay && s->wants_glass) ? DWMSBT_TRANSIENTWINDOW : default_backdrop;
    HRESULT hr_bd = DwmSetWindowAttribute(s->hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
    if ((s->wants_glass || s->dwm_glass_applied) && FAILED(hr_bd)) return false;

    bool std_chrome = !s->is_overlay && !s->is_panel && (s->unified_toolbar || s->uses_dcomp);
    bool panel_glass = !s->is_overlay && s->is_panel && (s->wants_glass || s->dwm_glass_applied);
    if (std_chrome || panel_glass) {
        // On unified_toolbar windows (WS_CAPTION kept for exact rcWork maximize and Snap Layouts),
        // extending cyTopHeight (including {-1,-1,-1,-1}) causes DWM to paint its own shifted
        // caption buttons over transparent Mica/Acrylic. Keeping cyTopHeight = 0 with {0,0,0,1}
        // suppresses those duplicate buttons while preserving the drop shadow, rounded corners,
        // border color, and full-client backdrop (WS_EX_NOREDIRECTIONBITMAP + DWMWA_SYSTEMBACKDROP_TYPE).
        // Non-overlay floating panels extend the frame only while Acrylic is active and restore {0} when off.
        MARGINS margins = std_chrome
            ? (s->unified_toolbar ? (MARGINS){ 0, 0, 0, 1 } : (MARGINS){ -1, -1, -1, -1 })
            : (s->wants_glass ? (MARGINS){ -1, -1, -1, -1 } : (MARGINS){ 0, 0, 0, 0 });
        HRESULT hr_m;
#ifdef UI_WIN_TEST
        if (g_test_fail_extend_frame) {
            g_test_fail_extend_frame = false;
            hr_m = E_FAIL;
        } else {
            hr_m = DwmExtendFrameIntoClientArea(s->hwnd, &margins);
        }
#else
        hr_m = DwmExtendFrameIntoClientArea(s->hwnd, &margins);
#endif
        if (FAILED(hr_m) && (s->wants_glass || s->dwm_glass_applied)) {
            if (s->wants_glass != s->dwm_glass_applied) {
                int prev_backdrop = s->dwm_glass_applied ? DWMSBT_TRANSIENTWINDOW : default_backdrop;
                (void)DwmSetWindowAttribute(s->hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &prev_backdrop, sizeof(prev_backdrop));
            }
            return false;
        }
        s->dwm_glass_applied = s->wants_glass;
    }

    (void)DwmSetWindowAttribute(s->hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    int corner = (s->is_overlay || s->fullscreen) ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
    (void)DwmSetWindowAttribute(s->hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    if (s->is_overlay) {
        COLORREF no_border = (COLORREF)DWMWA_COLOR_NONE;
        (void)DwmSetWindowAttribute(s->hwnd, DWMWA_BORDER_COLOR, &no_border, sizeof(no_border));
        BOOL no_transitions = TRUE;
        (void)DwmSetWindowAttribute(s->hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &no_transitions, sizeof(no_transitions));
    } else if (std_chrome) {
        COLORREF no_caption = (COLORREF)DWMWA_COLOR_NONE;
        (void)DwmSetWindowAttribute(s->hwnd, DWMWA_CAPTION_COLOR, &no_caption, sizeof(no_caption));
        apply_dwm_border(s);
    }
    return true;
}

static void set_shell_cloaked(WinShell *s, bool cloak) {
    if (!s || s->headless || !s->hwnd || s->cloaked == cloak) return;
    if (cloak && !s->is_overlay && !s->is_panel) {
        BOOL no_trans = TRUE;
        if (SUCCEEDED(DwmSetWindowAttribute(s->hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &no_trans, sizeof(no_trans)))) {
            s->cloak_disabled_transitions = true;
        }
    }
    BOOL val = cloak ? TRUE : FALSE;
    HRESULT hr = DwmSetWindowAttribute(s->hwnd, DWMWA_CLOAK, &val, sizeof(val));
    if (SUCCEEDED(hr) || !cloak) {
        s->cloaked = cloak && SUCCEEDED(hr);
    }
    if (s->cloaked) {
        s->reveal_fail_count = 0u;
    } else if (s->cloak_disabled_transitions && !s->is_overlay) {
        BOOL no_trans = FALSE;
        (void)DwmSetWindowAttribute(s->hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &no_trans, sizeof(no_trans));
        s->cloak_disabled_transitions = false;
    }
}

static void win_adjust_window_rect(const WinShell *s, RECT *rc, DWORD style, DWORD ex_style, UINT dpi) {
    if (s && s->unified_toolbar) return;
    (void)AdjustWindowRectExForDpi(rc, style, FALSE, ex_style, dpi);
}

static inline bool win_is_caption_button(WPARAM ht) {
    return ht == HTMINBUTTON || ht == HTMAXBUTTON || ht == HTCLOSE;
}

static LRESULT win_unified_nchittest(const WinShell *s, HWND hwnd, LPARAM lp) {
    POINT pt = { win_lparam_x(lp), win_lparam_y(lp) };
    RECT cr = { 0 };
    if (!GetClientRect(hwnd, &cr) || !ScreenToClient(hwnd, &pt)) return HTNOWHERE;
    LONG cw = cr.right - cr.left;
    LONG ch = cr.bottom - cr.top;
    if (cw <= 0 || ch <= 0) return HTCLIENT;
    if (pt.x < 0 || pt.y < 0 || pt.x >= cw || pt.y >= ch) return HTNOWHERE;

    if (!IsZoomed(hwnd)) {
        float dpi_sc = s->scale > 0.0f ? s->scale : 1.0f;
        LONG bw = (LONG)lroundf(WIN_RESIZE_BORDER_PT * dpi_sc);
        if (bw < 1) bw = 1;
        bool left = pt.x < bw;
        bool right = pt.x >= cw - bw;
        bool top = pt.y < bw;
        bool bottom = pt.y >= ch - bw;
        if (top && left) return HTTOPLEFT;
        if (top && right) return HTTOPRIGHT;
        if (bottom && left) return HTBOTTOMLEFT;
        if (bottom && right) return HTBOTTOMRIGHT;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
    }

    float es = effective_scale(s);
    float lx = (float)pt.x / es;
    float ly = (float)pt.y / es;
    float ww = (float)cw / es;

    if (ly < WIN_CAPTION_BTN_H) {
        if (lx >= ww - WIN_CAPTION_BTN_W) return HTCLOSE;
        if (lx >= ww - 2.0f * WIN_CAPTION_BTN_W) return HTMAXBUTTON;
        if (lx >= ww - 3.0f * WIN_CAPTION_BTN_W) return HTMINBUTTON;
    }

    if (ly < s->titlebar_h_pt) {
        for (uint32_t i = 0u; i < s->titlebar_rect_count; i++) {
            const WinRectF *r = &s->titlebar_rects[i];
            if (lx >= r->x && lx < r->x + r->w && ly >= r->y && ly < r->y + r->h) {
                return HTCLIENT;
            }
        }
        if ((s->titlebar_flags & BLOOD_WIN_TITLEBAR_SYSMENU) != 0u &&
            lx < WIN_SYSMENU_SIZE_PT && ly < WIN_SYSMENU_SIZE_PT) {
            return HTSYSMENU;
        }
        return HTCAPTION;
    }
    return HTCLIENT;
}

static uint64_t win_caption_frame_cap_bytes(const WinCaptionFrame *cf) {
    if (!cf) return 0uLL;
    return (uint64_t)cf->quads_cap * sizeof(QuadInst)
         + (uint64_t)cf->tris_cap * sizeof(TriInst)
         + (uint64_t)cf->runs_cap * sizeof(TextRun)
         + (uint64_t)cf->text_cap
         + (uint64_t)cf->strokes_cap * sizeof(StrokeInst)
         + (uint64_t)cf->images_cap * sizeof(ImageInst)
         + (uint64_t)cf->clips_cap * sizeof(ClipRect);
}

static void win_caption_frame_free(WinCaptionFrame *cf) {
    if (!cf) return;
    free(cf->quads);
    free(cf->tris);
    free(cf->runs);
    free(cf->text);
    free(cf->strokes);
    free(cf->images);
    free(cf->clips);
    memset(cf, 0, sizeof(*cf));
}

static void win_replace_window_icons(WinShell *s, HICON new_small, HICON new_big) {
    if (!s || !s->hwnd) {
        if (new_small) (void)DestroyIcon(new_small);
        if (new_big) (void)DestroyIcon(new_big);
        return;
    }
    HICON old_small = s->icon_small;
    HICON old_big = s->icon_big;
    s->icon_small = new_small;
    s->icon_big = new_big;
    HWND hwnd = s->hwnd;
    (void)SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)new_small);
    if (IsWindow(hwnd)) {
        (void)SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)new_big);
    }
    if (old_small) (void)DestroyIcon(old_small);
    if (old_big) (void)DestroyIcon(old_big);
}

static int win_clamp_icon_px(int v, int fallback) {
    if (v <= 0) v = fallback;
    if (v < 16) v = 16;
    if (v > 256) v = 256;
    return v;
}

static void win_apply_default_window_icon(WinShell *s, UINT dpi) {
    if (!s || s->headless || !s->hwnd) return;
    if (dpi < 48u) dpi = 96u;
    int sm_w = win_clamp_icon_px(GetSystemMetricsForDpi(SM_CXSMICON, dpi), 16);
    int sm_h = win_clamp_icon_px(GetSystemMetricsForDpi(SM_CYSMICON, dpi), 16);
    int bg_w = win_clamp_icon_px(GetSystemMetricsForDpi(SM_CXICON, dpi), 32);
    int bg_h = win_clamp_icon_px(GetSystemMetricsForDpi(SM_CYICON, dpi), 32);
    HICON new_small = NULL;
    HICON new_big = NULL;
    HINSTANCE exe_inst = GetModuleHandleW(NULL);
    if (exe_inst) {
        // Omit LR_SHARED so each DPI gets its own sized HICON that we can destroy cleanly.
        new_small = (HICON)LoadImageW(exe_inst, MAKEINTRESOURCEW(1), IMAGE_ICON, sm_w, sm_h, 0u);
        new_big = (HICON)LoadImageW(exe_inst, MAKEINTRESOURCEW(1), IMAGE_ICON, bg_w, bg_h, 0u);
    }
    if (!new_small && !new_big && !s->icon_small && !s->icon_big) return;
    win_replace_window_icons(s, new_small, new_big);
}

static HICON win_create_hicon_from_rgba(const uint8_t *rgba, uint32_t sw, uint32_t sh, int dw, int dh) {
    if (!rgba || sw == 0u || sh == 0u || dw <= 0 || dh <= 0 || dw > 256 || dh > 256) return NULL;
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dw;
    bmi.bmiHeader.biHeight = -dh; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HBITMAP color_bmp = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, &bits, NULL, 0u);
    if (!color_bmp || !bits) {
        if (color_bmp) (void)DeleteObject(color_bmp);
        return NULL;
    }

    // CreateIconIndirect + DrawIconEx expects straight (unpremultiplied) BGRA8 in 32-bpp BI_RGB DIBs.
    uint8_t *dst = (uint8_t *)bits;
    if ((uint32_t)dw == sw && (uint32_t)dh == sh) {
        size_t n = (size_t)sw * (size_t)sh;
        for (size_t i = 0u; i < n; i++) {
            uint8_t a = rgba[i * 4u + 3u];
            dst[i * 4u + 0u] = a ? rgba[i * 4u + 2u] : 0u;
            dst[i * 4u + 1u] = a ? rgba[i * 4u + 1u] : 0u;
            dst[i * 4u + 2u] = a ? rgba[i * 4u + 0u] : 0u;
            dst[i * 4u + 3u] = a;
        }
    } else {
        // Bilinear resample in premultiplied space, then unpremultiply so transparent edges never fringe.
        for (int y = 0; y < dh; y++) {
            float fy = (((float)y + 0.5f) * (float)sh / (float)dh) - 0.5f;
            if (fy < 0.0f) fy = 0.0f;
            uint32_t y0 = (uint32_t)fy;
            if (y0 >= sh) y0 = sh - 1u;
            uint32_t y1 = (y0 + 1u < sh) ? (y0 + 1u) : y0;
            float wy = fy - (float)y0;
            if (wy < 0.0f) wy = 0.0f;
            if (wy > 1.0f) wy = 1.0f;
            for (int x = 0; x < dw; x++) {
                float fx = (((float)x + 0.5f) * (float)sw / (float)dw) - 0.5f;
                if (fx < 0.0f) fx = 0.0f;
                uint32_t x0 = (uint32_t)fx;
                if (x0 >= sw) x0 = sw - 1u;
                uint32_t x1 = (x0 + 1u < sw) ? (x0 + 1u) : x0;
                float wx = fx - (float)x0;
                if (wx < 0.0f) wx = 0.0f;
                if (wx > 1.0f) wx = 1.0f;
                const uint8_t *p00 = rgba + ((size_t)y0 * sw + x0) * 4u;
                const uint8_t *p10 = rgba + ((size_t)y0 * sw + x1) * 4u;
                const uint8_t *p01 = rgba + ((size_t)y1 * sw + x0) * 4u;
                const uint8_t *p11 = rgba + ((size_t)y1 * sw + x1) * 4u;
                float w00 = (1.0f - wx) * (1.0f - wy);
                float w10 = wx * (1.0f - wy);
                float w01 = (1.0f - wx) * wy;
                float w11 = wx * wy;
                float a00 = (float)p00[3] / 255.0f, a10 = (float)p10[3] / 255.0f;
                float a01 = (float)p01[3] / 255.0f, a11 = (float)p11[3] / 255.0f;
                float a = w00 * a00 + w10 * a10 + w01 * a01 + w11 * a11;
                uint8_t *d = dst + ((size_t)y * (size_t)dw + (size_t)x) * 4u;
                if (a <= 0.5f / 255.0f) {
                    d[0] = d[1] = d[2] = d[3] = 0u;
                } else {
                    float pr = (w00 * p00[0] * a00 + w10 * p10[0] * a10 + w01 * p01[0] * a01 + w11 * p11[0] * a11) / a;
                    float pg = (w00 * p00[1] * a00 + w10 * p10[1] * a10 + w01 * p01[1] * a01 + w11 * p11[1] * a11) / a;
                    float pb = (w00 * p00[2] * a00 + w10 * p10[2] * a10 + w01 * p01[2] * a01 + w11 * p11[2] * a11) / a;
                    d[0] = (uint8_t)lroundf(fminf(fmaxf(pb, 0.0f), 255.0f));
                    d[1] = (uint8_t)lroundf(fminf(fmaxf(pg, 0.0f), 255.0f));
                    d[2] = (uint8_t)lroundf(fminf(fmaxf(pr, 0.0f), 255.0f));
                    d[3] = (uint8_t)lroundf(fminf(fmaxf(a * 255.0f, 0.0f), 255.0f));
                }
            }
        }
    }
    (void)GdiFlush();

    // CreateBitmap 1-bpp scanlines are 16-bit WORD-aligned.
    size_t mask_stride = (size_t)(((dw + 15) / 16) * 2);
    uint8_t *mask = (uint8_t *)calloc(mask_stride * (size_t)dh, 1u);
    HICON icon = NULL;
    if (mask) {
        // Mark alpha-0 pixels in the AND mask so an all-transparent 32-bpp icon (where
        // Windows ignores the alpha channel) stays transparent instead of opaque black.
        for (int y = 0; y < dh; y++) {
            for (int x = 0; x < dw; x++) {
                if (dst[((size_t)y * (size_t)dw + (size_t)x) * 4u + 3u] == 0u) {
                    mask[(size_t)y * mask_stride + (size_t)(x >> 3)] |= (uint8_t)(0x80u >> (x & 7));
                }
            }
        }
        HBITMAP mask_bmp = CreateBitmap(dw, dh, 1u, 1u, mask);
        free(mask);
        if (mask_bmp) {
            ICONINFO ii;
            memset(&ii, 0, sizeof(ii));
            ii.fIcon = TRUE;
            ii.hbmMask = mask_bmp;
            ii.hbmColor = color_bmp;
            icon = CreateIconIndirect(&ii);
            (void)DeleteObject(mask_bmp);
        }
    }
    (void)DeleteObject(color_bmp);
    return icon;
}

static void win_redraw_caption(WinShell *s);
static void win_notify_caption_change(WinShell *s);

static void win_set_active_state(WinShell *s, bool active, bool resync_dwm) {
    if (!s) return;
    bool changed = (s->win_active != active);
    s->win_active = active;
    if (!active && (s->nc_hover != 0 || s->nc_pressed != 0)) {
        s->nc_hover = 0;
        s->nc_pressed = 0;
        changed = true;
    }
    if (s->unified_toolbar && !s->is_overlay && !s->is_panel) {
        if (changed || resync_dwm) {
            if (active) (void)apply_dwm_attributes(s);
            else apply_dwm_border(s);
        }
        if (changed) win_notify_caption_change(s);
    }
}

static bool sync_dcomp_swapchain(WinShell *s) {
    if (!s || !s->uses_dcomp || !s->dcomp_dev || !s->dcomp_visual || !s->gpu) return false;
    void *sc = ui_gpu_swapchain(s->gpu);
    uint64_t gen = ui_gpu_swapchain_gen(s->gpu);
    if (!sc || gen == 0uLL) return false;
    if (sc == s->bound_swapchain && gen == s->bound_swapchain_gen) return true;
    HRESULT hr = s->dcomp_visual->lpVtbl->SetContent(s->dcomp_visual, (IUnknown *)sc);
    if (FAILED(hr)) return false;
    hr = s->dcomp_dev->lpVtbl->Commit(s->dcomp_dev);
    if (FAILED(hr)) return false;
    s->bound_swapchain = sc;
    s->bound_swapchain_gen = gen;
    return true;
}

static void sync_ime_windows(WinShell *s) {
    if (!s || s->headless || !s->hwnd) return;
    UiImeCursor cur;
    AcquireSRWLockShared(&s->mu);
    cur = s->ime_cursor;
    ReleaseSRWLockShared(&s->mu);
    if (cur.active == 0u) return;

    HIMC himc = ImmGetContext(s->hwnd);
    if (!himc) return;
    float es = effective_scale(s);
    LONG px = (LONG)llround((double)cur.x * (double)es);
    LONG py = (LONG)llround((double)cur.y * (double)es);
    LONG pw = (LONG)llround((double)(cur.w > 1.0f ? cur.w : 1.0f) * (double)es);
    LONG ph = (LONG)llround((double)(cur.h > 1.0f ? cur.h : 16.0f) * (double)es);

    COMPOSITIONFORM cf;
    memset(&cf, 0, sizeof(cf));
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos.x = px;
    cf.ptCurrentPos.y = py;
    (void)ImmSetCompositionWindow(himc, &cf);

    CANDIDATEFORM cand;
    memset(&cand, 0, sizeof(cand));
    cand.dwIndex = 0u;
    cand.dwStyle = CFS_EXCLUDE;
    cand.ptCurrentPos.x = px;
    cand.ptCurrentPos.y = py + ph;
    cand.rcArea.left = px;
    cand.rcArea.top = py;
    cand.rcArea.right = px + pw;
    cand.rcArea.bottom = py + ph;
    (void)ImmSetCandidateWindow(himc, &cand);

    ImmReleaseContext(s->hwnd, himc);
}

static void handle_ime_composition(WinShell *s, LPARAM lp) {
    if (!s || !s->hwnd) return;
    HIMC himc = ImmGetContext(s->hwnd);
    if (!himc) return;
    uint64_t ts = mono_ns();

    bool result_ok = true;
    if ((lp & GCS_RESULTSTR) != 0) {
        result_ok = false;
        LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, NULL, 0u);
        if (bytes == 0) {
            result_ok = true;
        } else if (bytes > 0 && ((size_t)bytes % sizeof(wchar_t)) == 0u) {
            size_t wcount = (size_t)bytes / sizeof(wchar_t);
            wchar_t *wbuf = calloc(wcount + 1u, sizeof(wchar_t));
            if (wbuf) {
                LONG got_b = ImmGetCompositionStringW(himc, GCS_RESULTSTR, wbuf, (DWORD)bytes);
                if (got_b == 0) {
                    result_ok = true;
                } else if (got_b > 0 && got_b <= bytes &&
                           ((size_t)got_b % sizeof(wchar_t)) == 0u) {
                    int wc = (int)((size_t)got_b / sizeof(wchar_t));
                    int need = WideCharToMultiByte(CP_UTF8, 0u, wbuf, wc, NULL, 0, NULL, NULL);
                    if (need > 0) {
                        uint8_t *u8 = malloc((size_t)need);
                        if (u8) {
                            int n8 = WideCharToMultiByte(
                                CP_UTF8, 0u, wbuf, wc, (char *)u8, need, NULL, NULL);
                            if (n8 > 0) {
                                AcquireSRWLockExclusive(&s->mu);
                                bool composed = s->ime_preedit.len > 0u;
                                uint32_t queued = ui_ime_commit_queue_push(
                                    &s->ime_commits, u8, (size_t)n8);
                                if (queued > 0u) {
                                    int32_t first = (int32_t)ui_utf8_first_scalar(u8, queued);
                                    if (push_locked(s, (HostEvent){
                                        .kind = UI_EV_COMMIT,
                                        .mods = composed ? UI_COMMIT_COMPOSED : 0u,
                                        .a = (int32_t)queued,
                                        .b = first,
                                        .t_ns = ts,
                                    })) {
                                        ui_ime_buf_clear(&s->ime_preedit);
                                        result_ok = true;
                                    } else {
                                        ui_ime_commit_queue_unpush(&s->ime_commits);
                                    }
                                }
                                ReleaseSRWLockExclusive(&s->mu);
                            }
                            free(u8);
                        }
                    }
                }
                free(wbuf);
            }
        }
    }

    if (result_ok && (lp & GCS_COMPSTR) != 0) {
        LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, NULL, 0u);
        uint32_t pre_len = 0u;
        uint32_t byte_cur = 0u;
        bool emit_preedit = false;
        if (bytes > 0 && ((size_t)bytes % sizeof(wchar_t)) == 0u) {
            size_t wcount = (size_t)bytes / sizeof(wchar_t);
            wchar_t *wbuf = calloc(wcount + 1u, sizeof(wchar_t));
            if (wbuf) {
                LONG got_b = ImmGetCompositionStringW(himc, GCS_COMPSTR, wbuf, (DWORD)bytes);
                if (got_b > 0 && got_b <= bytes &&
                    ((size_t)got_b % sizeof(wchar_t)) == 0u) {
                    int wc = (int)((size_t)got_b / sizeof(wchar_t));
                    int need = WideCharToMultiByte(CP_UTF8, 0u, wbuf, wc, NULL, 0, NULL, NULL);
                    if (need > 0) {
                        uint8_t *u8 = malloc((size_t)need);
                        if (u8) {
                            int n8 = WideCharToMultiByte(CP_UTF8, 0u, wbuf, wc, (char *)u8, need, NULL, NULL);
                            if (n8 > 0) {
                                AcquireSRWLockExclusive(&s->mu);
                                if (ui_ime_buf_set(&s->ime_preedit, u8, (size_t)n8)) {
                                    pre_len = s->ime_preedit.len;
                                    emit_preedit = true;
                                }
                                ReleaseSRWLockExclusive(&s->mu);

                                if ((lp & GCS_CURSORPOS) != 0) {
                                    LONG wcur = ImmGetCompositionStringW(himc, GCS_CURSORPOS, NULL, 0u);
                                    if (wcur > 0) {
                                        int cwc = (int)(wcur > (LONG)wc ? wc : (int)wcur);
                                        int cb = WideCharToMultiByte(CP_UTF8, 0u, wbuf, cwc, NULL, 0, NULL, NULL);
                                        if (cb > 0) {
                                            byte_cur = (uint32_t)cb > pre_len ? pre_len : (uint32_t)cb;
                                        }
                                    }
                                } else {
                                    byte_cur = pre_len;
                                }
                            }
                            free(u8);
                        }
                    }
                } else if (got_b == 0) {
                    AcquireSRWLockExclusive(&s->mu);
                    ui_ime_buf_clear(&s->ime_preedit);
                    ReleaseSRWLockExclusive(&s->mu);
                    emit_preedit = true;
                }
                free(wbuf);
            }
        } else if (bytes == 0) {
            AcquireSRWLockExclusive(&s->mu);
            ui_ime_buf_clear(&s->ime_preedit);
            ReleaseSRWLockExclusive(&s->mu);
            emit_preedit = true;
        }
        if (emit_preedit) {
            (void)push_event_shell(s, (HostEvent){
                .kind = UI_EV_PREEDIT,
                .mods = pre_len,
                .a = (int32_t)byte_cur,
                .b = (int32_t)byte_cur,
                .t_ns = ts,
            });
        }
    }

    ImmReleaseContext(s->hwnd, himc);
}

static inline bool win_shell_alive(WinShell *s) {
    return s && !ui_shell_core_is_closing(&s->core)
        && (s->headless || s->hwnd != NULL);
}

static void win_fullscreen_toggle_cleanup(WinShell **sp) {
    if (!sp || !*sp) return;
    WinShell *s = *sp;
    s->in_fullscreen_toggle = false;
}

static uint64_t toggle_fullscreen_shell(WinShell *s) {
    if (!s || s->headless || s->is_panel || !s->hwnd || s->in_fullscreen_toggle ||
        ui_shell_core_is_closing(&s->core)) return 0uLL;
    s->in_fullscreen_toggle = true;
    WinShell *fs_guard __attribute__((cleanup(win_fullscreen_toggle_cleanup))) = s;
    (void)fs_guard;
    if (!s->fullscreen) {
        s->saved_style = (DWORD)GetWindowLongPtrW(s->hwnd, GWL_STYLE);
        s->saved_placement.length = sizeof(WINDOWPLACEMENT);
        (void)GetWindowPlacement(s->hwnd, &s->saved_placement);
        HMONITOR mon = MonitorFromWindow(s->hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        memset(&mi, 0, sizeof(mi));
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(mon, &mi)) return 0uLL;
        SetWindowLongPtrW(s->hwnd, GWL_STYLE, (LONG_PTR)(s->saved_style & ~(DWORD)WS_OVERLAPPEDWINDOW));
        if (ui_shell_core_is_closing(&s->core) || !s->hwnd) return 0uLL;
        SetWindowPos(
            s->hwnd, HWND_TOP,
            mi.rcMonitor.left, mi.rcMonitor.top,
            mi.rcMonitor.right - mi.rcMonitor.left,
            mi.rcMonitor.bottom - mi.rcMonitor.top,
            SWP_NOOWNERZORDER | SWP_FRAMECHANGED
        );
        if (ui_shell_core_is_closing(&s->core) || !s->hwnd) return 0uLL;
        s->fullscreen = true;
        s->nc_hover = 0;
        s->nc_pressed = 0;
        s->cap_frame.valid = false;
    } else {
        SetWindowLongPtrW(s->hwnd, GWL_STYLE, (LONG_PTR)s->saved_style);
        if (ui_shell_core_is_closing(&s->core) || !s->hwnd) return 0uLL;
        (void)SetWindowPlacement(s->hwnd, &s->saved_placement);
        if (ui_shell_core_is_closing(&s->core) || !s->hwnd) return 0uLL;
        SetWindowPos(
            s->hwnd, NULL, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED
        );
        if (ui_shell_core_is_closing(&s->core) || !s->hwnd) return 0uLL;
        s->fullscreen = false;
        s->nc_hover = 0;
        s->nc_pressed = 0;
        s->cap_frame.valid = false;
    }
    (void)apply_dwm_attributes(s);
    return win_shell_alive(s) ? 1uLL : 0uLL;
}

static void resize_gpu_for_shell(WinShell *s) {
    if (!s || !s->gpu) return;
    s->cap_frame.valid = false;
    (void)ui_gpu_resize(s->gpu, s->w_pt, s->h_pt, effective_scale(s));
    (void)sync_dcomp_swapchain(s);
}

static void resize_hwnd_for_shell(WinShell *s) {
    if (!win_shell_alive(s) || s->headless) return;
    float es = effective_scale(s);
    RECT rc = {
        0, 0,
        (LONG)llround((double)s->w_pt * (double)es),
        (LONG)llround((double)s->h_pt * (double)es),
    };
    DWORD style = (DWORD)GetWindowLongPtrW(s->hwnd, GWL_STYLE);
    DWORD ex_style = (DWORD)GetWindowLongPtrW(s->hwnd, GWL_EXSTYLE);
    UINT dpi = GetDpiForWindow(s->hwnd);
    if (dpi < 48u) dpi = 96u;
    win_adjust_window_rect(s, &rc, style, ex_style, dpi);
    s->resizing_programmatic_depth++;
    SetWindowPos(s->hwnd, NULL, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (s->resizing_programmatic_depth > 0u) s->resizing_programmatic_depth--;
}

static void track_mouse_leave(WinShell *s, HWND hwnd) {
    if (!s || s->mouse_tracked || !hwnd) return;
    TRACKMOUSEEVENT tme = {
        .cbSize = sizeof(TRACKMOUSEEVENT),
        .dwFlags = TME_LEAVE,
        .hwndTrack = hwnd,
        .dwHoverTime = HOVER_DEFAULT,
    };
    if (TrackMouseEvent(&tme)) s->mouse_tracked = true;
}

// Match macOS: a wheel event may arrive before any WM_MOUSEMOVE, after a zoom, or after the window
// moved under the cursor, so emit EV_MOVE at its screen-to-client logical position first.
static void push_wheel_pointer(WinShell *s, HWND hwnd, LPARAM lp, uint32_t mods, uint64_t ts) {
    if (!s || !hwnd) return;
    POINT pt = { win_lparam_x(lp), win_lparam_y(lp) };
    if (!ScreenToClient(hwnd, &pt)) return;
    if (!s->mouse_tracked) {
        RECT cr = { 0 };
        if (IsWindowVisible(hwnd) && GetClientRect(hwnd, &cr) && PtInRect(&cr, pt)) {
            track_mouse_leave(s, hwnd);
        }
    }
    float es = effective_scale(s);
    (void)push_event_shell(s, (HostEvent){
        .kind = EV_MOVE,
        .mods = mods,
        .a = clamp_fp16((double)pt.x / (double)es),
        .b = clamp_fp16((double)pt.y / (double)es),
        .t_ns = ts,
    });
}

_Static_assert((uint32_t)WHEEL_PAGESCROLL == UINT32_MAX, "WHEEL_PAGESCROLL must equal UINT32_MAX");

double ui_win_wheel_delta_pt(int32_t delta, uint32_t scroll_units, uint32_t page_pt) {
    if (delta == 0 || scroll_units == 0u) return 0.0;
    double ticks = (double)delta / (double)WHEEL_DELTA;
    double step_pt = 0.0;
    if (scroll_units == (uint32_t)WHEEL_PAGESCROLL) {
        // Chromium 152: cc/input/input_handler.cc, ResolveScrollGranularityToPixels (0.875 page
        // fraction; pkg/ui scales down to min(scroller, window) when UI_WHEEL_PAGE is set).
        uint32_t p = page_pt > 16384u ? 16384u : page_pt;
        double page = (double)p * 0.875;
        double min_step = 1.0 / fabs(ticks);
        step_pt = page < min_step ? min_step : page;
    } else {
        // Chromium 152: ui/events/blink/web_input_event_builders_win.cc (100/3 pt per scroll line,
        // 100 pt/notch at the default of 3 lines). Windows Settings allows 1..100.
        uint32_t u = scroll_units > 100u ? 100u : scroll_units;
        step_pt = (double)u * (100.0 / 3.0);
    }
    return ticks * step_pt;
}

static uint32_t win_query_wheel_units(UINT spi, uint32_t fallback) {
    UINT units = (UINT)fallback;
    if (!SystemParametersInfoW(spi, 0u, &units, 0u)) return fallback;
    return (uint32_t)units;
}

static bool win_shell_allows_f11_fullscreen(const WinShell *s, HWND hwnd) {
    if (!s || !hwnd || s->is_panel || s->is_overlay || s->no_key) return false;
    if ((s->titlebar_flags & BLOOD_WIN_TITLEBAR_NO_F11) != 0u) return false;
    // Entering fullscreen strips WS_OVERLAPPEDWINDOW (including WS_THICKFRAME), so still allow exit.
    if (s->fullscreen) return true;
    return (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME) != 0;
}

static void dispatch_live_resize(WinShell *s, HostEvent ev) {
    if (!s || ui_shell_core_is_closing(&s->core)) return;
    uint64_t target = s->self_handle;
    if (tl_win_live_fn && !tl_win_in_live_cb && target != 0uLL) {
        // Pin sibling handles across the live callback (poll_internal only borrows the polled host;
        // blood_win_wndproc already holds its outer wb borrow across WM_SIZE/WM_DPICHANGED, and
        // this inner BORROW_SHELL pins target as well), so re-entrant blood_ui_close(target) sets
        // closing and defers teardown until the outermost borrow on this thread exits, avoiding
        // use-after-free on enqueue.
        BORROW_SHELL(live_s, target);
        if (!live_s || ui_shell_core_is_closing(&live_s->core)) return;
        AcquireSRWLockExclusive(&live_s->mu);
        inbox_drop_resize_locked(live_s);
        ReleaseSRWLockExclusive(&live_s->mu);
        bool entered_live = ui_shell_core_live_enter(&live_s->core);
        tl_win_in_live_cb = true;
        uint64_t handled = tl_win_live_fn(target, &ev, tl_win_live_ctx);
        tl_win_in_live_cb = false;
        if (entered_live) (void)ui_shell_core_live_leave(&live_s->core);
        if (handled != 0uLL || ui_shell_core_is_closing(&live_s->core)) return;
        (void)push_event_shell(live_s, ev);
        return;
    }
    (void)push_event_shell(s, ev);
}

// -----------------------------------------------------------------------------
// Win32 Window Procedure
// -----------------------------------------------------------------------------
static inline LRESULT def_window_proc_unborrowed(
    UiHostBorrow *wb, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp
) {
    ui_host_borrow_end(wb);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK blood_win_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    UiHostBorrow wb __attribute__((cleanup(ui_host_borrow_end))) = { &g_shells, 0uLL, NULL };
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW *cs = (const CREATESTRUCTW *)lp;
        if (cs && cs->lpCreateParams && cs->lpCreateParams == (void *)tl_win_creating_shell &&
            tl_win_creating_hwnd == NULL) {
            tl_win_creating_hwnd = hwnd;
        }
        return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);
    }
    // min_w_pt/min_h_pt stay zero until blood_ui_set_min_size, so pre-WM_NCCREATE
    // messages during CreateWindowExW cleanly defer to DefWindowProcW.
    WinShell *s = borrow_shell_for_hwnd(hwnd, &wb.handle);
    wb.ptr = s;
    if (!s && tl_win_creating_shell != NULL && tl_win_creating_hwnd == hwnd) {
        s = tl_win_creating_shell;
    }
    if (!s || ui_shell_core_is_closing(&s->core)) {
        // Default WM_CLOSE handling calls DestroyWindow; never destroy early while deferred close drains.
        if (msg == WM_CLOSE) return 0;
        return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);
    }

    switch (msg) {
        case WM_APP_WAKE:
            ui_shell_wake_clear(&s->core.wake);
            return 0;

        case WM_CLOSE:
            (void)push_event_shell(s, (HostEvent){ .kind = EV_QUIT, .t_ns = mono_ns() });
            return 0;

        case WM_ENDSESSION:
            if (wp != 0u) {
                (void)push_event_shell(s, (HostEvent){ .kind = EV_QUIT, .mods = UI_QUIT_APP, .t_ns = mono_ns() });
            }
            return 0;

        case WM_SHOWWINDOW:
            if (lp == 0) {
                bool now_hidden = (wp == FALSE);
                if (now_hidden != s->hidden) {
                    s->hidden = now_hidden;
                    if (now_hidden) {
                        s->animating = false;
                        s->pending_activate = false;
                        s->nc_hover = 0;
                        s->nc_pressed = 0;
                        s->nc_mouse_tracked = false;
                    } else if (s->cloaked && s->has_presented) {
                        set_shell_cloaked(s, false);
                    }
                }
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_NCCALCSIZE:
            if (s->unified_toolbar) {
                RECT *client = (wp == TRUE)
                    ? (lp ? &((NCCALCSIZE_PARAMS *)lp)->rgrc[0] : NULL)
                    : (RECT *)lp;
                // Check WS_THICKFRAME (stripped on fullscreen enter, restored before SetWindowPlacement
                // and SWP_FRAMECHANGED on exit) rather than s->fullscreen so exiting fullscreen back
                // to a maximized window still applies the maximized frame inset.
                if (client && IsZoomed(hwnd) &&
                    (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME) != 0) {
                    UINT dpi = GetDpiForWindow(hwnd);
                    if (dpi < 48u) dpi = 96u;
                    int pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    int bx = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + pad;
                    int by = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + pad;
                    client->left += bx;
                    client->right -= bx;
                    client->top += by;
                    client->bottom -= by;
                }
                return 0;
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_NCPAINT:
            if (s->unified_toolbar) return 0;
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_NCACTIVATE:
            if (s->unified_toolbar) {
                // WM_NCACTIVATE carries the true desktop-wide caption activation state (even when
                // ShowWindow activates a background thread's window while another app is foreground).
                win_set_active_state(s, wp != FALSE, false);
                // Passing (LPARAM)-1 prevents DefWindowProcW from repainting the non-client frame.
                return def_window_proc_unborrowed(&wb, hwnd, msg, wp, (LPARAM)-1);
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_SETTEXT:
        case WM_SETICON:
            if (s->unified_toolbar) {
                LONG_PTR st = GetWindowLongPtrW(hwnd, GWL_STYLE);
                if ((st & WS_VISIBLE) != 0) {
                    // Temporarily clear WS_VISIBLE so DefWindowProcW skips classic caption redraw.
                    (void)SetWindowLongPtrW(hwnd, GWL_STYLE, st & ~(LONG_PTR)WS_VISIBLE);
                    LRESULT r = def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);
                    if (IsWindow(hwnd)) {
                        LONG_PTR cur = GetWindowLongPtrW(hwnd, GWL_STYLE);
                        (void)SetWindowLongPtrW(hwnd, GWL_STYLE, cur | (LONG_PTR)WS_VISIBLE);
                    }
                    return r;
                }
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_ERASEBKGND:
            if (!s->uses_dcomp) return 1;
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_NCHITTEST:
            if ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0) {
                return HTTRANSPARENT;
            }
            if (s->unified_toolbar && !s->fullscreen) {
                return win_unified_nchittest(s, hwnd, lp);
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_NCLBUTTONDOWN:
            if (s->unified_toolbar && !s->fullscreen) {
                if (win_is_caption_button(wp)) {
                    if (s->nc_pressed != (int)wp || s->nc_hover != (int)wp) {
                        s->nc_pressed = (int)wp;
                        s->nc_hover = (int)wp;
                        win_notify_caption_change(s);
                    }
                    return 0;
                }
                if (s->nc_pressed != 0) {
                    s->nc_pressed = 0;
                    win_notify_caption_change(s);
                }
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_NCLBUTTONUP:
            if (s->unified_toolbar && !s->fullscreen) {
                if (win_is_caption_button(wp)) {
                    int pressed = s->nc_pressed;
                    s->nc_pressed = 0;
                    bool matched = (pressed == (int)wp);
                    if (matched && (wp == HTMINBUTTON || wp == HTMAXBUTTON)) {
                        // The window moves away from the pointer without always sending WM_NCMOUSELEAVE.
                        s->nc_hover = 0;
                    }
                    if (pressed != 0) win_notify_caption_change(s);
                    if (matched) {
                        if (wp == HTMINBUTTON) {
                            (void)PostMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
                        } else if (wp == HTMAXBUTTON) {
                            WPARAM sc = IsZoomed(hwnd) ? SC_RESTORE : SC_MAXIMIZE;
                            (void)PostMessageW(hwnd, WM_SYSCOMMAND, sc, 0);
                        } else {
                            (void)PostMessageW(hwnd, WM_CLOSE, 0, 0);
                        }
                    }
                    return 0;
                }
                if (s->nc_pressed != 0) {
                    s->nc_pressed = 0;
                    win_notify_caption_change(s);
                }
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_NCLBUTTONDBLCLK:
            if (s->unified_toolbar && !s->fullscreen) {
                if (wp == HTSYSMENU) {
                    (void)PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    return 0;
                }
                if (win_is_caption_button(wp)) {
                    if (s->nc_pressed != (int)wp || s->nc_hover != (int)wp) {
                        s->nc_pressed = (int)wp;
                        s->nc_hover = (int)wp;
                        win_notify_caption_change(s);
                    }
                    return 0;
                }
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_NCMOUSEMOVE:
            if (s->unified_toolbar && !s->fullscreen) {
                if (!s->nc_mouse_tracked) {
                    TRACKMOUSEEVENT tme = {
                        .cbSize = sizeof(TRACKMOUSEEVENT),
                        .dwFlags = TME_LEAVE | TME_NONCLIENT,
                        .hwndTrack = hwnd,
                        .dwHoverTime = HOVER_DEFAULT,
                    };
                    if (TrackMouseEvent(&tme)) s->nc_mouse_tracked = true;
                }
                int nh = win_is_caption_button(wp) ? (int)wp : 0;
                bool changed = (nh != s->nc_hover);
                s->nc_hover = nh;
                if (s->nc_pressed != 0 && s->nc_pressed != nh) {
                    s->nc_pressed = 0;
                    changed = true;
                }
                if (changed) win_notify_caption_change(s);
            }
            // Forward to DefWindowProcW so Windows 11 opens Snap Layouts on HTMAXBUTTON hover.
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_NCMOUSELEAVE:
            if (s->unified_toolbar) {
                s->nc_mouse_tracked = false;
                if (s->nc_hover != 0 || s->nc_pressed != 0) {
                    s->nc_hover = 0;
                    s->nc_pressed = 0;
                    win_notify_caption_change(s);
                }
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_MOUSEACTIVATE:
            if (win_shell_non_activating(s)) return MA_NOACTIVATE;
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_SYSCOMMAND:
            // Suppress menu-less Alt modal freeze while preserving Alt+Space (system menu) and Alt+F4.
            if ((wp & 0xFFF0u) == SC_KEYMENU && lp != (LPARAM)L' ') {
                return 0;
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_MENUCHAR:
            // Suppress default Windows warning beep for menu-less Alt+key combinations.
            return MAKELRESULT(0, MNC_CLOSE);

        case WM_SYSCHAR: {
            bool altgr = win_is_altgr();
            uint32_t mods = win_current_mods();
            bool is_repeat = win_repeat_mod(lp) != 0u;
            bool space_consumed = (s->consumed_keys & win_consumable_key_bit(VK_SPACE)) != 0u;
            // Match WM_SYSKEYDOWN: only bare Alt+Space (and repeats of a consumed press) reaches
            // DefWindowProcW (SC_KEYMENU). AltGr text arrives via WM_CHAR, and win_is_bare_alt rejects it.
            if (!(wp == (WPARAM)L' ' && win_is_bare_alt(mods, altgr) && (!is_repeat || space_consumed))) {
                return 0;
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);
        }

        case WM_GETOBJECT: {
            if ((long)lp == -25L) {
                LRESULT lr = 0;
                bool handled = false;
                AcquireSRWLockShared(&s->a11y_mu);
                if (s->a11y) {
                    lr = (LRESULT)ui_win_a11y_handle_get_object(s->a11y, hwnd, (uintptr_t)wp, (intptr_t)lp);
                    handled = true;
                }
                ReleaseSRWLockShared(&s->a11y_mu);
                if (handled) return lr;
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);
        }

        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                SetCursor(s->hcursor ? s->hcursor : LoadCursorW(NULL, IDC_ARROW));
                return TRUE;
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_GETMINMAXINFO: {
            MINMAXINFO *mmi = (MINMAXINFO *)lp;
            if (mmi && (s->min_w_pt > 0.0f || s->min_h_pt > 0.0f)) {
                // During a cross-DPI blood_ui_set_panel_origin SetWindowPos, WM_GETMINMAXINFO
                // arrives before WM_DPICHANGED; use the target monitor's DPI scale so moving
                // from e.g. 200% to 100% does not clamp the new rect to the old 200% minimum.
                bool use_pending = s->pending_dpi_scale > 0.0f;
                float dpi_sc = use_pending ? s->pending_dpi_scale : (s->scale > 0.0f ? s->scale : 1.0f);
                float es = dpi_sc * ui_scale_of(s);
                if (es < 0.5f) es = 0.5f;
                RECT rc = {
                    0, 0,
                    (LONG)llround((double)s->min_w_pt * (double)es),
                    (LONG)llround((double)s->min_h_pt * (double)es),
                };
                DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
                DWORD ex_style = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                UINT dpi = 96u;
                if (use_pending) {
                    long pdpi = lroundf(s->pending_dpi_scale * 96.0f);
                    dpi = pdpi >= 48L ? (UINT)pdpi : 96u;
                } else {
                    dpi = GetDpiForWindow(hwnd);
                    if (dpi < 48u) dpi = 96u;
                }
                win_adjust_window_rect(s, &rc, style, ex_style, dpi);
                if (s->min_w_pt > 0.0f) mmi->ptMinTrackSize.x = rc.right - rc.left;
                if (s->min_h_pt > 0.0f) mmi->ptMinTrackSize.y = rc.bottom - rc.top;
                return 0;
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);
        }

        case WM_DPICHANGED: {
            UINT new_dpi = HIWORD(wp);
            if (new_dpi >= 48u) s->scale = (float)new_dpi / 96.0f;
            AcquireSRWLockShared(&s->a11y_mu);
            if (s->a11y) ui_win_a11y_set_scale(s->a11y, s->scale, ui_scale_of(s));
            ReleaseSRWLockShared(&s->a11y_mu);
            if (!s->has_custom_icon && new_dpi >= 48u) {
                win_apply_default_window_icon(s, new_dpi);
                if (!win_shell_alive(s)) return 0;
            }
            if (s->suppress_dpi_suggested) return 0;
            const RECT *suggested = (const RECT *)lp;
            if (suggested) {
                s->resizing_programmatic_depth++;
                SetWindowPos(
                    hwnd, NULL,
                    suggested->left, suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE
                );
                if (s->resizing_programmatic_depth > 0u) s->resizing_programmatic_depth--;
                if (!win_shell_alive(s)) return 0;
            }
            RECT cr = { 0 };
            if (GetClientRect(hwnd, &cr) && cr.right > cr.left && cr.bottom > cr.top) {
                float es = effective_scale(s);
                uint32_t nw = (uint32_t)lroundf((float)(cr.right - cr.left) / es);
                uint32_t nh = (uint32_t)lroundf((float)(cr.bottom - cr.top) / es);
                if (nw < 1u) nw = 1u;
                if (nh < 1u) nh = 1u;
                if (nw > 16384u) nw = 16384u;
                if (nh > 16384u) nh = 16384u;
                s->w_pt = nw;
                s->h_pt = nh;
                resize_gpu_for_shell(s);
                HostEvent ev = {
                    .kind = EV_RESIZE,
                    .a = (int32_t)(nw * 16u),
                    .b = (int32_t)(nh * 16u),
                    .t_ns = mono_ns(),
                };
                if (s->resizing_programmatic_depth == 0u) {
                    dispatch_live_resize(s, ev);
                } else {
                    (void)push_event_shell(s, ev);
                }
            }
            return 0;
        }

        case WM_SIZE: {
            if (s->unified_toolbar && (wp == SIZE_MINIMIZED || wp == SIZE_MAXIMIZED || wp == SIZE_RESTORED)) {
                s->nc_pressed = 0;
                s->nc_hover = 0;
            }
            if (wp == SIZE_MINIMIZED) return 0;
            uint32_t px_w = (uint32_t)LOWORD(lp);
            uint32_t px_h = (uint32_t)HIWORD(lp);
            if (px_w == 0u || px_h == 0u) return 0;
            float es = effective_scale(s);
            uint32_t nw = (uint32_t)lroundf((float)px_w / es);
            uint32_t nh = (uint32_t)lroundf((float)px_h / es);
            if (nw < 1u) nw = 1u;
            if (nh < 1u) nh = 1u;
            if (nw > 16384u) nw = 16384u;
            if (nh > 16384u) nh = 16384u;
            s->w_pt = nw;
            s->h_pt = nh;
            resize_gpu_for_shell(s);
            if (s->resizing_programmatic_depth == 0u) {
                HostEvent ev = {
                    .kind = EV_RESIZE,
                    .a = (int32_t)(nw * 16u),
                    .b = (int32_t)(nh * 16u),
                    .t_ns = mono_ns(),
                };
                dispatch_live_resize(s, ev);
            }
            return 0;
        }

        case WM_SETTINGCHANGE:
            if (wp == SPI_SETHIGHCONTRAST || wp == SPI_SETCLIENTAREAANIMATION ||
                (lp != 0 && wcscmp((const wchar_t *)lp, L"ImmersiveColorSet") == 0)) {
                (void)apply_dwm_attributes(s);
                (void)push_event_shell(s, (HostEvent){ .kind = EV_TICK, .t_ns = mono_ns() });
                signal_wake(s);
            }
            if ((wp == 0u && lp == 0) || wp == SPI_SETFONTSMOOTHING || wp == SPI_SETFONTSMOOTHINGTYPE ||
                wp == SPI_SETFONTSMOOTHINGCONTRAST || wp == SPI_SETFONTSMOOTHINGORIENTATION) {
                ui_gpu_refresh_cleartype();
                (void)push_event_shell(s, (HostEvent){ .kind = EV_TICK, .t_ns = mono_ns() });
                signal_wake(s);
            }
            return 0;

        case WM_DISPLAYCHANGE:
            ui_gpu_refresh_cleartype();
            (void)push_event_shell(s, (HostEvent){ .kind = EV_TICK, .t_ns = mono_ns() });
            signal_wake(s);
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_DWMCOLORIZATIONCOLORCHANGED:
            apply_dwm_border(s);
            (void)push_event_shell(s, (HostEvent){ .kind = EV_TICK, .t_ns = mono_ns() });
            signal_wake(s);
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_ACTIVATE: {
            if (LOWORD(wp) == WA_INACTIVE) {
                win_set_active_state(s, false, true);
            } else {
                // Avoid marking a background window active when ShowWindow sends WM_NCACTIVATE(FALSE)
                // followed by thread-local WM_ACTIVATE(WA_ACTIVE) while another window is foreground.
                bool active = (GetForegroundWindow() == hwnd) || s->win_active;
                win_set_active_state(s, active, true);
            }
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);
        }

        case WM_SETFOCUS:
            if (!s->focused) {
                s->focused = true;
                (void)push_event_shell(s, (HostEvent){ .kind = UI_EV_FOCUS, .t_ns = mono_ns() });
            }
            return 0;

        case WM_KILLFOCUS: {
            uint64_t ts = mono_ns();
            s->pending_high_surrogate = 0u;
            s->consumed_keys = 0u;
            win_clear_pending_char(s);
            maybe_push_mods(s, 0u, ts);
            if (s->focused) {
                s->focused = false;
                (void)push_event_shell(s, (HostEvent){ .kind = UI_EV_BLUR, .t_ns = ts });
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (s->unified_toolbar && (s->nc_hover != 0 || s->nc_pressed != 0)) {
                s->nc_hover = 0;
                s->nc_pressed = 0;
                win_notify_caption_change(s);
            }
            track_mouse_leave(s, hwnd);
            float es = effective_scale(s);
            double x_pt = (double)win_lparam_x(lp) / (double)es;
            double y_pt = (double)win_lparam_y(lp) / (double)es;
            (void)push_event_shell(s, (HostEvent){
                .kind = EV_MOVE,
                .mods = win_current_mods(),
                .a = clamp_fp16(x_pt),
                .b = clamp_fp16(y_pt),
                .t_ns = mono_ns(),
            });
            return 0;
        }

        case WM_MOUSELEAVE:
            s->mouse_tracked = false;
            // Match macOS/Wayland: move pointer off-window to clear hover unless captured by a drag.
            if (GetCapture() != hwnd) {
                (void)push_event_shell(s, (HostEvent){
                    .kind = EV_MOVE,
                    .mods = win_current_mods(),
                    .a = clamp_fp16(-1.0),
                    .b = clamp_fp16(-1.0),
                    .t_ns = mono_ns(),
                });
            }
            return 0;

        case WM_CAPTURECHANGED:
            s->buttons_down = 0u;
            return 0;

        case WM_CANCELMODE:
            s->buttons_down = 0u;
            if (s->unified_toolbar && (s->nc_hover != 0 || s->nc_pressed != 0)) {
                s->nc_hover = 0;
                s->nc_pressed = 0;
                win_notify_caption_change(s);
            }
            if (GetCapture() == hwnd) ReleaseCapture();
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);

        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN: {
            uint32_t btn = msg == WM_LBUTTONDOWN ? UI_BUTTON_LEFT
                : (msg == WM_RBUTTONDOWN ? UI_BUTTON_RIGHT : UI_BUTTON_MIDDLE);
            uint8_t bit = (uint8_t)(1u << btn);
            uint8_t held = (uint8_t)(win_wparam_buttons(wp) | bit);
            if (GetCapture() != hwnd) {
                s->buttons_down = 0u;
                SetCapture(hwnd);
            }
            s->buttons_down = (GetCapture() == hwnd) ? (uint8_t)(held & 0x07u) : 0u;
            float es = effective_scale(s);
            double x_pt = (double)win_lparam_x(lp) / (double)es;
            double y_pt = (double)win_lparam_y(lp) / (double)es;
            (void)push_event_shell(s, (HostEvent){
                .kind = EV_DOWN,
                .mods = win_current_mods() | (btn << UI_BUTTON_SHIFT),
                .a = clamp_fp16(x_pt),
                .b = clamp_fp16(y_pt),
                .t_ns = mono_ns(),
            });
            return 0;
        }

        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP: {
            uint32_t btn = msg == WM_LBUTTONUP ? UI_BUTTON_LEFT
                : (msg == WM_RBUTTONUP ? UI_BUTTON_RIGHT : UI_BUTTON_MIDDLE);
            uint8_t bit = (uint8_t)(1u << btn);
            s->buttons_down &= (uint8_t)(win_wparam_buttons(wp) & (uint8_t)~bit);
            if (s->buttons_down == 0u && GetCapture() == hwnd) ReleaseCapture();
            float es = effective_scale(s);
            double x_pt = (double)win_lparam_x(lp) / (double)es;
            double y_pt = (double)win_lparam_y(lp) / (double)es;
            (void)push_event_shell(s, (HostEvent){
                .kind = EV_UP,
                .mods = win_current_mods() | (btn << UI_BUTTON_SHIFT),
                .a = clamp_fp16(x_pt),
                .b = clamp_fp16(y_pt),
                .t_ns = mono_ns(),
            });
            return 0;
        }

        case WM_MOUSEWHEEL: {
            uint32_t mods = win_current_mods();
            uint64_t ts = mono_ns();
            push_wheel_pointer(s, hwnd, lp, mods, ts);
            short delta = (short)HIWORD(wp);
            uint32_t lines = win_query_wheel_units(SPI_GETWHEELSCROLLLINES, 3u);
            int32_t dy_fp = clamp_fp16(ui_win_wheel_delta_pt((int32_t)delta, lines, s->h_pt));
            // Keep Shift+Wheel on the vertical axis with UI_MOD_SHIFT intact (matching Linux and
            // pkg/ui/terminal's Shift+Wheel scrollback bypass).
            if (dy_fp != 0) {
                uint32_t wheel_mods = mods | (((int32_t)delta % WHEEL_DELTA) == 0 ? UI_WHEEL_NOTCH : UI_WHEEL_PRECISE);
                if (lines == (uint32_t)WHEEL_PAGESCROLL) wheel_mods |= UI_WHEEL_PAGE;
                (void)push_event_shell(s, (HostEvent){
                    .kind = EV_SCROLL,
                    .mods = wheel_mods,
                    .a = 0,
                    .b = dy_fp,
                    .t_ns = ts,
                });
            }
            return 0;
        }

        case WM_MOUSEHWHEEL: {
            uint32_t mods = win_current_mods();
            uint64_t ts = mono_ns();
            push_wheel_pointer(s, hwnd, lp, mods, ts);
            short delta = (short)HIWORD(wp);
            uint32_t chars = win_query_wheel_units(SPI_GETWHEELSCROLLCHARS, 1u);
            int32_t dx_fp = clamp_fp16(-ui_win_wheel_delta_pt((int32_t)delta, chars, s->w_pt));
            if (dx_fp != 0) {
                uint32_t wheel_mods = mods | (((int32_t)delta % WHEEL_DELTA) == 0 ? UI_WHEEL_NOTCH : UI_WHEEL_PRECISE);
                if (chars == (uint32_t)WHEEL_PAGESCROLL) wheel_mods |= UI_WHEEL_PAGE;
                (void)push_event_shell(s, (HostEvent){
                    .kind = EV_SCROLL,
                    .mods = wheel_mods,
                    .a = dx_fp,
                    .b = 0,
                    .t_ns = ts,
                });
            }
            return 0;
        }

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            uint64_t ts = mono_ns();
            uint32_t vk = (uint32_t)wp;
            uint32_t mods = win_current_mods();
            maybe_push_mods(s, mods, ts);
            bool altgr = win_is_altgr();
            int32_t sc = win_lparam_scancode(lp);
            bool is_repeat = win_repeat_mod(lp) != 0u;
            uint16_t cbit = win_consumable_key_bit(vk);
            if (cbit != 0u) {
                if (is_repeat) {
                    // Keep the initial press's consumed decision across auto-repeats and modifier changes.
                    if ((s->consumed_keys & cbit) != 0u) {
                        win_clear_pending_char(s);
                        if (vk == VK_F11) return 0;
                        return msg == WM_SYSKEYDOWN ? def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp) : 0;
                    }
                } else {
                    s->consumed_keys &= (uint16_t)~cbit;
                    if ((vk == VK_F4 && (mods & UI_MOD_OPT) != 0u)
                        || (vk == VK_SPACE && win_is_bare_alt(mods, altgr))) {
                        s->consumed_keys |= cbit;
                        win_clear_pending_char(s);
                        return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp); // Alt+F4 / Alt+Space
                    }
                    if (vk == VK_F11 && mods == 0u && win_shell_allows_f11_fullscreen(s, hwnd)) {
                        s->consumed_keys |= cbit;
                        win_clear_pending_char(s);
                        uint64_t self = s->self_handle;
                        if (self != 0uLL) (void)blood_ui_toggle_fullscreen(self);
                        return 0;
                    }
                    if (win_is_alt_numpad(vk, mods, altgr)) {
                        s->consumed_keys |= cbit;
                        win_clear_pending_char(s);
                        return msg == WM_SYSKEYDOWN ? def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp) : 0;
                    }
                }
            }
            int32_t named = ui_win_vk_to_key(vk);
            if (named != 0) {
                win_clear_pending_char(s);
                (void)push_event_shell(s, (HostEvent){
                    .kind = EV_KEY,
                    .mods = mods | win_repeat_mod(lp),
                    .a = named,
                    .b = sc,
                    .t_ns = ts,
                });
                return 0;
            }
            // Emit Cmd/Ctrl/Alt chords as EV_KEY (matching macOS); skip AltGr text and Alt+Numpad entry.
            if (!altgr && (mods & (UI_MOD_CMD | UI_MOD_CTRL | UI_MOD_OPT)) != 0u
                && !win_is_alt_numpad(vk, mods, altgr)) {
                int32_t ch = win_vk_base_scalar(vk);
                if (ch != 0) {
                    win_clear_pending_char(s);
                    (void)push_event_shell(s, (HostEvent){
                        .kind = EV_KEY,
                        .mods = mods | win_repeat_mod(lp),
                        .a = ch,
                        .b = sc,
                        .t_ns = ts,
                    });
                    return 0;
                }
            }
            if (msg == WM_KEYDOWN) {
                int32_t base = win_vk_base_scalar(vk);
                s->pending_char_key = base;
                s->pending_char_sc = base != 0 ? sc : 0;
            } else {
                win_clear_pending_char(s);
            }
            return msg == WM_SYSKEYDOWN ? def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp) : 0;
        }

        case WM_KEYUP:
        case WM_SYSKEYUP: {
            uint64_t ts = mono_ns();
            uint32_t vk = (uint32_t)wp;
            uint32_t mods = win_current_mods();
            int32_t sc = win_lparam_scancode(lp);
            maybe_push_mods(s, mods, ts);
            if (s->pending_char_sc == sc) win_clear_pending_char(s);
            uint16_t cbit = win_consumable_key_bit(vk);
            if (cbit != 0u && (s->consumed_keys & cbit) != 0u) {
                s->consumed_keys &= (uint16_t)~cbit;
                return msg == WM_SYSKEYUP ? def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp) : 0;
            }
            int32_t key = ui_win_vk_to_key(vk);
            if (key == 0) key = win_vk_base_scalar(vk);
            if (key != 0) {
                (void)push_event_shell(s, (HostEvent){
                    .kind = UI_EV_KEY_UP,
                    .mods = mods,
                    .a = key,
                    .b = sc,
                    .t_ns = ts,
                });
            }
            return msg == WM_SYSKEYUP ? def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp) : 0;
        }

        case WM_CHAR: {
            uint32_t mods = win_current_mods();
            bool altgr = win_is_altgr();
            if (!ui_win_should_accept_char(mods, altgr)) {
                if (s->pending_char_sc == win_lparam_scancode(lp)) win_clear_pending_char(s);
                return 0;
            }
            if (altgr) mods &= ~(UI_MOD_CMD | UI_MOD_OPT);
            uint32_t scalar = ui_win_decode_wm_char(&s->pending_high_surrogate, (uint32_t)wp);
            if (scalar != 0u) {
                (void)push_event_shell(s, (HostEvent){
                    .kind = EV_TEXT,
                    .mods = mods | win_repeat_mod(lp),
                    .a = win_take_char_base_key(s, lp),
                    .b = (int32_t)scalar,
                    .t_ns = mono_ns(),
                });
            } else if (s->pending_high_surrogate == 0u && s->pending_char_sc == win_lparam_scancode(lp)) {
                win_clear_pending_char(s);
            }
            return 0;
        }

        case WM_UNICHAR: {
            if (wp == UNICODE_NOCHAR) return TRUE;
            uint32_t mods = win_current_mods();
            bool altgr = win_is_altgr();
            if (!ui_win_should_accept_char(mods, altgr)) {
                if (s->pending_char_sc == win_lparam_scancode(lp)) win_clear_pending_char(s);
                return 0;
            }
            if (altgr) mods &= ~(UI_MOD_CMD | UI_MOD_OPT);
            uint32_t scalar = ui_win_decode_wm_char(&s->pending_high_surrogate, (uint32_t)wp);
            if (scalar != 0u) {
                (void)push_event_shell(s, (HostEvent){
                    .kind = EV_TEXT,
                    .mods = mods | win_repeat_mod(lp),
                    .a = win_take_char_base_key(s, lp),
                    .b = (int32_t)scalar,
                    .t_ns = mono_ns(),
                });
            } else if (s->pending_high_surrogate == 0u && s->pending_char_sc == win_lparam_scancode(lp)) {
                win_clear_pending_char(s);
            }
            return 0;
        }

        case WM_HOTKEY:
            (void)push_event_shell(s, (HostEvent){
                .kind = UI_EV_HOTKEY,
                .a = (int32_t)wp,
                .t_ns = mono_ns(),
            });
            return 0;

        case WM_IME_STARTCOMPOSITION:
            win_clear_pending_char(s);
            sync_ime_windows(s);
            return 0;

        case WM_IME_COMPOSITION:
            sync_ime_windows(s);
            handle_ime_composition(s, lp);
            return 0;

        case WM_IME_ENDCOMPOSITION: {
            bool had_preedit = false;
            AcquireSRWLockExclusive(&s->mu);
            if (s->ime_preedit.len > 0u) {
                ui_ime_buf_clear(&s->ime_preedit);
                had_preedit = true;
            }
            ReleaseSRWLockExclusive(&s->mu);
            if (had_preedit) {
                (void)push_event_shell(s, (HostEvent){
                    .kind = UI_EV_PREEDIT,
                    .mods = 0u,
                    .a = 0,
                    .b = 0,
                    .t_ns = mono_ns(),
                });
            }
            return 0;
        }

        default:
            return def_window_proc_unborrowed(&wb, hwnd, msg, wp, lp);
    }
}

// -----------------------------------------------------------------------------
// Display Metrics & Window Construction / Teardown
// -----------------------------------------------------------------------------
static bool fill_win_display_metrics(HMONITOR mon, HWND fallback_hwnd, UiDisplayMetrics *out) {
    if (!mon || !out) return false;
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;

    float scale = monitor_dpi_scale(mon, fallback_hwnd);
    if (!(scale > 0.0f)) scale = 1.0f;

    // Anchor each monitor at its physical rcMonitor origin and scale only extents (and work-area
    // insets) by 1/scale. Because physical monitor rects are disjoint and Windows DPI scales are
    // >= 1.0, each logical rect stays inside its physical rect and never overlaps a neighbor on
    // mixed-DPI layouts (e.g. 100% primary next to 150%/200% secondary, or negative-x displays).
    float fx = (float)mi.rcMonitor.left;
    float fy = (float)mi.rcMonitor.top;
    memset(out, 0, sizeof(*out));
    out->frame = (blood_f32x4){
        fx,
        fy,
        (float)(mi.rcMonitor.right - mi.rcMonitor.left) / scale,
        (float)(mi.rcMonitor.bottom - mi.rcMonitor.top) / scale,
    };
    out->visible = (blood_f32x4){
        fx + (float)(mi.rcWork.left - mi.rcMonitor.left) / scale,
        fy + (float)(mi.rcWork.top - mi.rcMonitor.top) / scale,
        (float)(mi.rcWork.right - mi.rcWork.left) / scale,
        (float)(mi.rcWork.bottom - mi.rcWork.top) / scale,
    };
    out->scale = scale;
    out->flags = UI_DISPLAY_TOP_LEFT_ORIGIN
               | ((mi.dwFlags & MONITORINFOF_PRIMARY) != 0u ? UI_DISPLAY_IS_PRIMARY : 0u);
    return true;
}

bool ui_win_resolve_panel_origin(
    const UiWinMonitor *mons, size_t mon_count,
    float x, float y, float w_pt, float h_pt,
    int32_t *px_out, int32_t *py_out, float *scale_out
) {
    if (!mons || mon_count == 0u || !px_out || !py_out) return false;
    if (!isfinite(x) || !isfinite(y) || !isfinite(w_pt) || !isfinite(h_pt)) return false;
    if (w_pt <= 0.0f || h_pt <= 0.0f) return false;

    double wx0 = (double)x;
    double wy0 = (double)y;
    double wx1 = wx0 + (double)w_pt;
    double wy1 = wy0 + (double)h_pt;
    if (!isfinite(wx1) || !isfinite(wy1)) return false;

    size_t best_idx = mon_count;
    double best_area = 0.0;
    bool best_contains = false;
    for (size_t i = 0u; i < mon_count; i++) {
        const UiWinMonitor *m = &mons[i];
        if (m->right <= m->left || m->bottom <= m->top) continue;
        float sc = (isfinite(m->scale) && m->scale > 0.0f) ? m->scale : 1.0f;
        double mx0 = (double)m->left;
        double my0 = (double)m->top;
        double mx1 = mx0 + (double)((int64_t)m->right - (int64_t)m->left) / (double)sc;
        double my1 = my0 + (double)((int64_t)m->bottom - (int64_t)m->top) / (double)sc;
        double ix0 = wx0 > mx0 ? wx0 : mx0;
        double iy0 = wy0 > my0 ? wy0 : my0;
        double ix1 = wx1 < mx1 ? wx1 : mx1;
        double iy1 = wy1 < my1 ? wy1 : my1;
        if (ix1 <= ix0 || iy1 <= iy0) continue;
        double area = (ix1 - ix0) * (iy1 - iy0);
        bool contains = (wx0 >= mx0 && wx0 < mx1 && wy0 >= my0 && wy0 < my1);
        if (area > best_area || (area == best_area && contains && !best_contains)) {
            best_area = area;
            best_contains = contains;
            best_idx = i;
        }
    }
    if (best_idx >= mon_count) return false;

    const UiWinMonitor *best = &mons[best_idx];
    float sc = (isfinite(best->scale) && best->scale > 0.0f) ? best->scale : 1.0f;
    double dpx = (double)best->left + (wx0 - (double)best->left) * (double)sc;
    double dpy = (double)best->top + (wy0 - (double)best->top) * (double)sc;
    if (!isfinite(dpx) || !isfinite(dpy)) return false;
    if (dpx < (double)INT32_MIN || dpx > (double)INT32_MAX) return false;
    if (dpy < (double)INT32_MIN || dpy > (double)INT32_MAX) return false;
    *px_out = (int32_t)llround(dpx);
    *py_out = (int32_t)llround(dpy);
    if (scale_out) *scale_out = sc;
    return true;
}

typedef struct WinMonitorList {
    UiWinMonitor items[32];
    size_t       count;
    HWND         fallback_hwnd;
} WinMonitorList;

static BOOL CALLBACK win_enum_monitors_cb(HMONITOR mon, HDC hdc, LPRECT rc, LPARAM lp) {
    (void)hdc; (void)rc;
    WinMonitorList *list = (WinMonitorList *)lp;
    if (!list || list->count >= 32u) return FALSE;
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        float sc = monitor_dpi_scale(mon, list->fallback_hwnd);
        if (!(sc > 0.0f)) sc = 1.0f;
        list->items[list->count++] = (UiWinMonitor){
            .left = (int32_t)mi.rcMonitor.left,
            .top = (int32_t)mi.rcMonitor.top,
            .right = (int32_t)mi.rcMonitor.right,
            .bottom = (int32_t)mi.rcMonitor.bottom,
            .scale = sc,
        };
    }
    return TRUE;
}

static void win_phys_to_logical_origin(HWND hwnd, float fallback_scale, LONG px, LONG py, float *x_out, float *y_out) {
    HMONITOR mon = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : NULL;
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        float sc = monitor_dpi_scale(mon, hwnd);
        if (!(sc > 0.0f)) sc = fallback_scale > 0.0f ? fallback_scale : 1.0f;
        *x_out = (float)mi.rcMonitor.left + (float)(px - mi.rcMonitor.left) / sc;
        *y_out = (float)mi.rcMonitor.top + (float)(py - mi.rcMonitor.top) / sc;
        return;
    }
    float sc = fallback_scale > 0.0f ? fallback_scale : 1.0f;
    *x_out = (float)px / sc;
    *y_out = (float)py / sc;
}

static bool env_flag_set(const wchar_t *name) {
    wchar_t buf[16];
    DWORD n = GetEnvironmentVariableW(name, buf, 16u);
    return n > 0u && n < 16u && buf[0] != L'0' && buf[0] != L'\0';
}

static size_t next_win_token(const wchar_t **pp, wchar_t *out, size_t cap) {
    const wchar_t *p = *pp;
    while (*p == L' ' || *p == L'\t') p++;
    size_t n = 0u;
    bool in_q = false;
    while (*p && (in_q || (*p != L' ' && *p != L'\t'))) {
        if (*p == L'"') { in_q = !in_q; p++; continue; }
        if (n + 1u < cap) out[n++] = *p;
        p++;
    }
    out[n] = L'\0';
    *pp = p;
    return n;
}

static void parse_win_cmdline(WinShell *s) {
    const wchar_t *cmd = GetCommandLineW();
    if (!cmd) return;
    // Lightweight token scan without shell32.lib (CommandLineToArgvW) so zero extra DLL imports.
    const wchar_t *p = cmd;
    bool first = true;
    while (*p) {
        while (*p == L' ' || *p == L'\t') p++;
        if (!*p) break;
        wchar_t tok[512];
        (void)next_win_token(&p, tok, 512u);
        if (first) { first = false; continue; }
        if (wcscmp(tok, L"--headless-daemon") == 0) {
            s->headless_daemon = true;
            s->custom_headless = true;
        } else if (wcscmp(tok, L"--headless-render") == 0) {
            wchar_t arg[1024];
            size_t an = next_win_token(&p, arg, 1024u);
            if (an > 0u) {
                int n8 = WideCharToMultiByte(
                    CP_UTF8, 0u, arg, (int)an, s->png_buf, (int)sizeof(s->png_buf) - 1, NULL, NULL
                );
                if (n8 > 0) {
                    s->png_buf[n8] = '\0';
                    s->png_path = s->png_buf;
                }
            }
        } else if (wcscmp(tok, L"--frames") == 0) {
            wchar_t arg[64];
            if (next_win_token(&p, arg, 64u) > 0u) {
                wchar_t *endp = NULL;
                long v = wcstol(arg, &endp, 10);
                if (endp && endp != arg && *endp == L'\0') {
                    s->script_len = v < 16 ? 16 : (v > 100000 ? 100000 : (int)v);
                    s->live_frame_limit = v < 1 ? 1 : (v > 100000 ? 100000 : (int)v);
                }
            }
        }
    }
}

static void release_dcomp(WinShell *s) {
    if (!s) return;
    if (s->dcomp_visual && s->dcomp_effect_attached) {
        (void)s->dcomp_visual->lpVtbl->SetEffect(s->dcomp_visual, NULL);
    }
    if (s->dcomp_target) {
        (void)s->dcomp_target->lpVtbl->SetRoot(s->dcomp_target, NULL);
    }
    if (s->dcomp_dev) {
        (void)s->dcomp_dev->lpVtbl->Commit(s->dcomp_dev);
    }
    if (s->dcomp_effect) {
        (void)s->dcomp_effect->lpVtbl->Release(s->dcomp_effect);
        s->dcomp_effect = NULL;
    }
    s->dcomp_effect_attached = false;
    s->opacity = 1.0f;
    if (s->dcomp_visual) {
        (void)s->dcomp_visual->lpVtbl->Release(s->dcomp_visual);
        s->dcomp_visual = NULL;
    }
    if (s->dcomp_target) {
        (void)s->dcomp_target->lpVtbl->Release(s->dcomp_target);
        s->dcomp_target = NULL;
    }
    if (s->dcomp_dev) {
        (void)s->dcomp_dev->lpVtbl->Release(s->dcomp_dev);
        s->dcomp_dev = NULL;
    }
    s->bound_swapchain = NULL;
    s->bound_swapchain_gen = 0uLL;
    s->uses_dcomp = false;
}

bool ui_win_clamp_rect_to_work(
    int32_t *x, int32_t *y, int32_t *w, int32_t *h,
    int32_t work_l, int32_t work_t, int32_t work_r, int32_t work_b
) {
    if (!x || !y || !w || !h) return false;
    int64_t wl = work_l, wt = work_t, wr = work_r, wb = work_b;
    int64_t ww = wr - wl, wh = wb - wt;
    if (ww <= 0 || wh <= 0 || *w <= 0 || *h <= 0) return false;
    int64_t nx = *x, ny = *y, nw = *w, nh = *h;
    if (nw > ww) nw = ww;
    if (nh > wh) nh = wh;
    if (nx + nw > wr) nx = wr - nw;
    if (ny + nh > wb) ny = wb - nh;
    if (nx < wl) nx = wl;
    if (ny < wt) ny = wt;
    *x = (int32_t)nx;
    *y = (int32_t)ny;
    *w = (int32_t)nw;
    *h = (int32_t)nh;
    return true;
}

static void clamp_window_to_work(
    WinShell *s, HWND hwnd, uint32_t expected_w, uint32_t expected_h, bool notify_on_shrink
) {
    if (!s || !hwnd || s->is_panel || s->is_overlay || s->has_origin ||
        s->fullscreen || IsIconic(hwnd) || IsZoomed(hwnd)) return;
    bool clamped_size = false;
    for (int pass = 0; pass < 2; pass++) {
        RECT cur = { 0 };
        if (!GetWindowRect(hwnd, &cur)) break;
        int64_t cw = (int64_t)cur.right - (int64_t)cur.left;
        int64_t ch = (int64_t)cur.bottom - (int64_t)cur.top;
        if (cw <= 0 || ch <= 0 || cw > INT32_MAX || ch > INT32_MAX) break;
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        memset(&mi, 0, sizeof(mi));
        mi.cbSize = sizeof(mi);
        if (!mon || !GetMonitorInfoW(mon, &mi)) break;
        int32_t x = (int32_t)cur.left, y = (int32_t)cur.top;
        int32_t w = (int32_t)cw, h = (int32_t)ch;
        if (!ui_win_clamp_rect_to_work(&x, &y, &w, &h,
                (int32_t)mi.rcWork.left, (int32_t)mi.rcWork.top,
                (int32_t)mi.rcWork.right, (int32_t)mi.rcWork.bottom)) break;
        if (x == (int32_t)cur.left && y == (int32_t)cur.top &&
            w == (int32_t)cw && h == (int32_t)ch) break;
        UINT flags = SWP_NOZORDER | SWP_NOACTIVATE;
        if (x == (int32_t)cur.left && y == (int32_t)cur.top) flags |= SWP_NOMOVE;
        if (w == (int32_t)cw && h == (int32_t)ch) flags |= SWP_NOSIZE;
        UINT dpi_before = GetDpiForWindow(hwnd);
        s->resizing_programmatic_depth++;
        BOOL moved = SetWindowPos(hwnd, NULL, x, y, w, h, flags);
        if (s->resizing_programmatic_depth > 0u) s->resizing_programmatic_depth--;
        if (!win_shell_alive(s)) return;
        if (moved && (flags & SWP_NOSIZE) == 0u) {
            clamped_size = true;
            RECT cr = { 0 };
            if (GetClientRect(hwnd, &cr) && cr.right > cr.left && cr.bottom > cr.top) {
                float es = effective_scale(s);
                long nw = lroundf((float)(cr.right - cr.left) / es);
                long nh = lroundf((float)(cr.bottom - cr.top) / es);
                if (nw < 1L) nw = 1L;
                if (nh < 1L) nh = 1L;
                if (nw > 16384L) nw = 16384L;
                if (nh > 16384L) nh = 16384L;
                s->w_pt = (uint32_t)nw;
                s->h_pt = (uint32_t)nh;
            }
        }
        if (!moved || GetDpiForWindow(hwnd) == dpi_before) break;
    }
    bool shrank = notify_on_shrink && (s->w_pt + 1u < expected_w || s->h_pt + 1u < expected_h);
    if (win_shell_alive(s) && (clamped_size || shrank)) {
        // Notify callers when clamping altered the size, without flipping a genuine
        // WM_DPICHANGED EV_RESIZE to synthetic or leaving a stale size queued.
        AcquireSRWLockExclusive(&s->mu);
        bool was_synthetic = s->queued_resize_synthetic;
        int32_t want_a = (int32_t)(s->w_pt * 16u);
        int32_t want_b = (int32_t)(s->h_pt * 16u);
        bool had_resize = false;
        bool last_matches = false;
        for (uint32_t idx = s->head; idx != s->tail; idx = (idx + 1u) % INBOX_CAP) {
            if (s->inbox[idx].kind == EV_RESIZE && s->inbox[idx].mods == 0u) {
                had_resize = true;
                last_matches = (s->inbox[idx].a == want_a && s->inbox[idx].b == want_b);
            }
        }
        if ((had_resize && !last_matches) || (!had_resize && (s->w_pt != expected_w || s->h_pt != expected_h))) {
            if (had_resize) inbox_drop_resize_locked(s);
            bool resize_queued = push_locked(s, (HostEvent){
                .kind = EV_RESIZE,
                .mods = 0u,
                .a = want_a,
                .b = want_b,
                .t_ns = mono_ns(),
            });
            s->queued_resize_synthetic = resize_queued && (!had_resize || was_synthetic);
        }
        ReleaseSRWLockExclusive(&s->mu);
    }
}

// Copies up to UI_WIN_TITLE_CAP - 1 valid UTF-8 bytes (stopping at the first NUL) into dst.
static size_t win_copy_title_utf8(char dst[UI_WIN_TITLE_CAP], const uint8_t *title, uint64_t title_len) {
    size_t tl = 0u;
    if (title && title_len > 0uLL) {
        const size_t cap = (size_t)UI_WIN_TITLE_CAP - 1u;
        size_t max_t = title_len < (uint64_t)cap ? (size_t)title_len : cap;
        const uint8_t *nul = memchr(title, 0, max_t);
        if (nul) max_t = (size_t)(nul - title);
        tl = ui_utf8_clamp(title, max_t, max_t);
        if (tl > 0u) memcpy(dst, title, tl);
    }
    dst[tl] = '\0';
    return tl;
}

static bool init_windowed_surface(WinShell *s) {
    if (!win_wndclass_acquire()) return false;

    wchar_t wtitle[UI_WIN_TITLE_CAP];
    ui_win_title_to_wide(s->title, wtitle, L"Blood UI");

    // Keep WS_OVERLAPPEDWINDOW (including WS_CAPTION, which CreateWindowExW adds to WS_OVERLAPPED
    // anyway): stripping WS_CAPTION after creation makes SW_MAXIMIZE cover the taskbar and drop
    // 1 px of frame inset on Windows 11. WM_NCCALCSIZE, WM_NCPAINT, WM_NCACTIVATE, cyTopHeight = 0
    // frame margins, and the WM_SETTEXT/WM_SETICON WS_VISIBLE guard suppress native caption paint.
    DWORD style = s->is_panel
        ? (DWORD)WS_POPUP
        : (s->unified_toolbar
            ? (DWORD)(WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN)
            : (DWORD)WS_OVERLAPPEDWINDOW);
    DWORD ex_base = 0u;
    if (win_shell_non_activating(s)) ex_base |= WS_EX_NOACTIVATE;
    if (s->ignores_mouse) ex_base |= WS_EX_LAYERED | WS_EX_TRANSPARENT;
    if (s->is_panel || s->is_overlay) ex_base |= WS_EX_TOPMOST | WS_EX_TOOLWINDOW;

    // Resolve the active (or primary) monitor work area so new standard windows open centered.
    bool have_init_work = false;
    RECT init_work = { 0 };
    if (!s->is_panel && !s->is_overlay) {
        HMONITOR init_mon = NULL;
        HWND fg = GetForegroundWindow();
        if (fg) init_mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONULL);
        if (!init_mon) {
            POINT origin = { 0, 0 };
            init_mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
        }
        if (init_mon) {
            MONITORINFO mi;
            memset(&mi, 0, sizeof(mi));
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(init_mon, &mi)) {
                init_work = mi.rcWork;
                have_init_work = true;
            }
        }
    }

    // Try DirectComposition first for tear-free SwapChainForComposition + vibrancy.
    BloodDCompDevice *dcomp_dev = NULL;
    bool try_dcomp = false;
#ifdef UI_WIN_TEST
    if (!g_test_force_no_dcomp)
#endif
    {
        try_dcomp = SUCCEEDED(DCompositionCreateDevice(NULL, &DCOMP_IID_Device, (void **)&dcomp_dev)) && dcomp_dev != NULL;
    }

    for (int attempt = 0; attempt < 2; attempt++) {
        bool use_dcomp = (attempt == 0) && try_dcomp;
        DWORD ex_style = ex_base | (use_dcomp ? (DWORD)WS_EX_NOREDIRECTIONBITMAP : 0u);

        RECT wr = { 0, 0, (LONG)s->w_pt, (LONG)s->h_pt };
        win_adjust_window_rect(s, &wr, style, ex_style, 96u);
        int init_x = have_init_work ? (int)init_work.left : CW_USEDEFAULT;
        int init_y = have_init_work ? (int)init_work.top : CW_USEDEFAULT;
        tl_win_creating_hwnd = NULL;
        HWND hwnd = CreateWindowExW(
            ex_style,
            g_wndclass_name,
            wtitle,
            style,
            init_x, init_y,
            wr.right - wr.left,
            wr.bottom - wr.top,
            NULL, NULL, g_wndclass_hinst, s
        );
        if (!hwnd) {
            tl_win_creating_hwnd = NULL;
            if (use_dcomp) continue;
            break;
        }
        if (!use_dcomp && s->ignores_mouse) {
            (void)SetLayeredWindowAttributes(hwnd, 0u, 255u, LWA_ALPHA);
        }
        // Keep IME disabled until blood_ui_set_ime_cursor activates a text input field.
        (void)ImmAssociateContextEx(hwnd, NULL, 0u);
        s->hwnd = hwnd;
        tl_win_creating_hwnd = hwnd;

        UINT dpi = GetDpiForWindow(hwnd);
        s->scale = dpi >= 48u ? (float)dpi / 96.0f : 1.0f;
        if (dpi != 96u || have_init_work || s->unified_toolbar) {
            RECT dr = {
                0, 0,
                (LONG)llround((double)s->w_pt * (double)s->scale),
                (LONG)llround((double)s->h_pt * (double)s->scale),
            };
            win_adjust_window_rect(s, &dr, style, ex_style, dpi >= 48u ? dpi : 96u);
            int dw = (int)(dr.right - dr.left);
            int dh = (int)(dr.bottom - dr.top);
            int dx = 0, dy = 0;
            UINT swp_flags = SWP_NOZORDER | SWP_NOACTIVATE;
            if (s->unified_toolbar) swp_flags |= SWP_FRAMECHANGED;
            if (dpi == 96u) swp_flags |= SWP_NOSIZE;
            if (have_init_work) {
                int64_t ww = (int64_t)init_work.right - (int64_t)init_work.left;
                int64_t wh = (int64_t)init_work.bottom - (int64_t)init_work.top;
                int32_t cx = (int32_t)((int64_t)init_work.left + (ww - (int64_t)dw) / 2);
                int32_t cy = (int32_t)((int64_t)init_work.top + (wh - (int64_t)dh) / 2);
                int32_t cw = (int32_t)dw;
                int32_t ch = (int32_t)dh;
                if (ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch,
                        (int32_t)init_work.left, (int32_t)init_work.top,
                        (int32_t)init_work.right, (int32_t)init_work.bottom)) {
                    dx = cx;
                    dy = cy;
                } else {
                    swp_flags |= SWP_NOMOVE;
                }
            } else {
                swp_flags |= SWP_NOMOVE;
            }
            if (s->unified_toolbar || (swp_flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE)) {
                s->resizing_programmatic_depth++;
                SetWindowPos(hwnd, NULL, dx, dy, dw, dh, swp_flags);
                if (s->resizing_programmatic_depth > 0u) s->resizing_programmatic_depth--;
            }
        }
        clamp_window_to_work(s, hwnd, s->w_pt, s->h_pt, false);
        if (!win_shell_alive(s)) {
            tl_win_creating_hwnd = NULL;
            break;
        }
        if (dpi >= 48u && dpi != GetDpiForSystem()) {
            win_apply_default_window_icon(s, dpi);
            if (!win_shell_alive(s)) {
                tl_win_creating_hwnd = NULL;
                break;
            }
        }

        if (use_dcomp) {
            BloodDCompTarget *target = NULL;
            BloodDCompVisual *visual = NULL;
            bool dc_ok = SUCCEEDED(dcomp_dev->lpVtbl->CreateTargetForHwnd(dcomp_dev, hwnd, TRUE, &target))
                      && target != NULL
                      && SUCCEEDED(dcomp_dev->lpVtbl->CreateVisual(dcomp_dev, &visual))
                      && visual != NULL
                      && SUCCEEDED(target->lpVtbl->SetRoot(target, visual));
            if (dc_ok) {
                UiWinSurface surf = {
                    .kind = UI_WIN_SURFACE_DCOMP,
                    .hwnd = hwnd,
                    .prefer_warp = s->prefer_warp,
                    .is_overlay = s->is_overlay,
                    .theme_light = s->theme_light,
                };
                UiGpu *gpu = ui_gpu_create(&surf, s->w_pt, s->h_pt, effective_scale(s));
                if (gpu) {
                    s->gpu = gpu;
                    s->dcomp_dev = dcomp_dev;
                    s->dcomp_target = target;
                    s->dcomp_visual = visual;
                    s->uses_dcomp = true;
                    dcomp_dev = NULL;
                    if (sync_dcomp_swapchain(s)) {
                        (void)apply_dwm_attributes(s);
                        return true;
                    }
                    ui_gpu_destroy(s->gpu);
                    s->gpu = NULL;
                    release_dcomp(s);
                } else {
                    (void)visual->lpVtbl->Release(visual);
                    (void)target->lpVtbl->Release(target);
                }
            } else {
                if (visual) (void)visual->lpVtbl->Release(visual);
                if (target) (void)target->lpVtbl->Release(target);
            }
            // DComp bind failed: destroy NOREDIRECTIONBITMAP window and fall back to HWND swapchain.
            tl_win_creating_hwnd = NULL;
            DestroyWindow(hwnd);
            s->hwnd = NULL;
            continue;
        } else {
            UiWinSurface surf = {
                .kind = UI_WIN_SURFACE_HWND,
                .hwnd = hwnd,
                .prefer_warp = s->prefer_warp,
                .is_overlay = s->is_overlay,
                .theme_light = s->theme_light,
            };
            UiGpu *gpu = ui_gpu_create(&surf, s->w_pt, s->h_pt, effective_scale(s));
            if (gpu) {
                s->gpu = gpu;
                if (dcomp_dev) (void)dcomp_dev->lpVtbl->Release(dcomp_dev);
                (void)apply_dwm_attributes(s);
                return true;
            }
            tl_win_creating_hwnd = NULL;
            DestroyWindow(hwnd);
            s->hwnd = NULL;
        }
    }

    if (dcomp_dev) (void)dcomp_dev->lpVtbl->Release(dcomp_dev);
    if (!s->hwnd) win_wndclass_release();
    return false;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static void destroy_shell(WinShell *s, bool save_png) {
    if (!s) return;
    if (save_png && s->headless && s->gpu && !s->headless_daemon && s->png_path) {
        bool ok = ui_gpu_save_png(s->gpu, s->png_path);
        printf("saved PNG: %s (%s)\n", s->png_path, ok ? "ok" : "FAILED");
        printf("ui headless run (Blood + owned D3D12 + DirectWrite R8 atlas):\n");
        printf("  last frame: %u quads, %u text runs, %u strokes, %u images, viewport %ux%u@%.0fx\n",
               s->last_quads, s->last_runs, s->last_strokes, s->last_images, s->w_pt, s->h_pt, (double)s->scale);
        printf("  frames: %u paint, %u relayout, %u rebuild\n", s->paint_n, s->relayout_n, s->rebuild_n);
        if (s->gpu_n > 0u) {
            qsort(s->gpu_us, s->gpu_n, sizeof(uint64_t), cmp_u64);
            printf("  GPU submit: n=%u min=%llu us p50=%llu us p99=%llu us max=%llu us\n",
                   s->gpu_n,
                   (unsigned long long)s->gpu_us[0],
                   (unsigned long long)s->gpu_us[(s->gpu_n * 50u) / 100u],
                   (unsigned long long)s->gpu_us[(s->gpu_n * 99u) / 100u],
                   (unsigned long long)s->gpu_us[s->gpu_n - 1u]);
        }
    }

    if (s->hwnd) {
        for (size_t i = 0u; i < s->hotkeys_cap; i++) {
            if (s->hotkeys[i].used) {
                (void)UnregisterHotKey(s->hwnd, (int)s->hotkeys[i].id);
                s->hotkeys[i].used = false;
            }
        }
    }
    free(s->hotkeys);
    s->hotkeys = NULL;
    s->hotkeys_cap = 0u;

    AcquireSRWLockExclusive(&s->a11y_mu);
    UiWinA11y *old_a11y = s->a11y;
    s->a11y = NULL;
    ReleaseSRWLockExclusive(&s->a11y_mu);
    if (old_a11y) ui_win_a11y_destroy(old_a11y);

    release_dcomp(s);

    if (s->gpu) {
        ui_gpu_destroy(s->gpu);
        s->gpu = NULL;
    }

    if (s->hwnd) {
        DestroyWindow(s->hwnd);
        s->hwnd = NULL;
        win_wndclass_release();
    }

    if (s->icon_small) {
        (void)DestroyIcon(s->icon_small);
        s->icon_small = NULL;
    }
    if (s->icon_big) {
        (void)DestroyIcon(s->icon_big);
        s->icon_big = NULL;
    }

    if (s->hires_timer) {
        CloseHandle(s->hires_timer);
        s->hires_timer = NULL;
    }

    if (s->wake_event) {
        CloseHandle(s->wake_event);
        s->wake_event = NULL;
    }

    if (s->com_init) {
        CoUninitialize();
        s->com_init = false;
    }

    free(s->titlebar_rects);
    win_caption_frame_free(&s->cap_frame);
    free(s->icon_runs);
    free(s->icon_text);
    free(s->icon_clips);
    ui_ime_buf_free(&s->ime_preedit);
    ui_ime_commit_queue_free(&s->ime_commits);
    free(s);
}

// -----------------------------------------------------------------------------
// Opt-in headless smoke script (BLOOD_UI_HEADLESS_SCRIPT=1) & poll helpers
// -----------------------------------------------------------------------------
static uint64_t headless_next_event(WinShell *s, HostEvent *ev_buf) {
    HostEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.t_ns = 1000000000uLL + (uint64_t)s->script_step * TICK_NS;
    int step = s->script_step++;
    switch (step) {
        case 0: ev.kind = EV_MOVE; ev.a = (int32_t)(s->w_pt * 8u); ev.b = (int32_t)(s->h_pt * 8u); break;
        case 1: ev.kind = EV_KEY;  ev.a = UI_KEY_TAB; break;
        case 2: ev.kind = EV_KEY;  ev.a = UI_KEY_SPACE; break;
        case 3: ev.kind = EV_KEY;  ev.a = UI_KEY_RIGHT; break;
        case 4: ev.kind = EV_KEY;  ev.a = UI_KEY_DOWN; break;
        case 5: ev.kind = EV_TEXT; ev.b = 'a'; break;
        case 6: ev.kind = EV_KEY;  ev.mods = UI_MOD_CMD | UI_MOD_CTRL; ev.a = 'f'; break;
        default: ev.kind = step < s->script_len ? EV_TICK : EV_QUIT; break;
    }
    ev_buf[0] = ev;
    return 1uLL;
}

static DWORD ms_until(uint64_t when, uint64_t now) {
    if (when <= now) return 0u;
    uint64_t ms = (when - now + 999999uLL) / 1000000uLL;
    return ms > 2000uLL ? 2000u : (DWORD)ms;
}

static uint64_t drain_inbox(WinShell *s, HostEvent *ev_buf, uint64_t ev_cap) {
    uint64_t written = 0uLL;
    AcquireSRWLockExclusive(&s->mu);
    (void)flush_quit_locked(s);
    while (s->head != s->tail && written < ev_cap) {
        HostEvent popped = s->inbox[s->head];
        if (popped.kind == EV_RESIZE && popped.mods == 0u) s->queued_resize_synthetic = false;
        ev_buf[written++] = popped;
        s->head = (s->head + 1u) % INBOX_CAP;
    }
    written = ui_inbox_finish_drain_quit(&s->quit_pending, &s->quit_pending_mods, &s->quit_pending_ns, s->head, s->tail, ev_buf, written, ev_cap);
    if (s->quit_pending) (void)flush_quit_locked(s);
    ReleaseSRWLockExclusive(&s->mu);
    return written;
}

UiWinSpaceAction ui_win_classify_space_key(uint32_t mods, bool altgr, bool kbd_ok, int rc, const uint16_t *wbuf, int wbuf_len) {
    if (!ui_win_should_accept_char(mods, altgr)) return UI_WIN_SPACE_PASS;
    if (!kbd_ok) return UI_WIN_SPACE_SKIP_TRANSLATE; // Fail closed to single EV_KEY output.
    if (!altgr && rc == 1 && wbuf && wbuf_len >= 1 && wbuf[0] == 0x20u) {
        return UI_WIN_SPACE_SKIP_TRANSLATE;
    }
    if (rc < 0) return UI_WIN_SPACE_SKIP_DISPATCH; // VK_SPACE itself is a dead key.
    if (rc > 0 && wbuf && wbuf_len >= 1) {
        uint16_t tmp_hi = 0u;
        int lim = rc < wbuf_len ? rc : wbuf_len;
        for (int k = 0; k < lim; k++) {
            if (ui_win_decode_wm_char(&tmp_hi, (uint32_t)wbuf[k]) != 0u) {
                return UI_WIN_SPACE_SKIP_DISPATCH;
            }
        }
    }
    return UI_WIN_SPACE_PASS;
}

static void pump_win_messages(void) {
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0u, 0u, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            fan_out_quit_app();
            break;
        }
        bool skip_translate = false;
        bool skip_dispatch = false;
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_SPACE && msg.hwnd) {
            UiHostBorrow wb = { &g_shells, 0uLL, NULL };
            WinShell *sw = borrow_shell_for_hwnd(msg.hwnd, &wb.handle);
            wb.ptr = sw;
            if (sw && !ui_shell_core_is_closing(&sw->core)) {
                bool altgr = win_is_altgr();
                uint32_t mods = win_current_mods();
                if (ui_win_should_accept_char(mods, altgr)) {
                BYTE kbd[256];
                bool kbd_ok = GetKeyboardState(kbd) != 0;
                uint16_t wbuf[4] = { 0u, 0u, 0u, 0u };
                int rc = 0;
                if (kbd_ok) {
                    UINT scan = (UINT)(((uintptr_t)msg.lParam >> 16) & 0xFFu);
                    // Flag 0x4 (Win10 1607+) peeks translation without mutating dead-key state.
                    rc = ToUnicodeEx(VK_SPACE, scan, kbd, (LPWSTR)wbuf, 4, 0x4u, GetKeyboardLayout(0));
                }
                UiWinSpaceAction act = ui_win_classify_space_key(mods, altgr, kbd_ok, rc, wbuf, 4);
                if (act == UI_WIN_SPACE_SKIP_TRANSLATE) {
                    skip_translate = true;
                    sw->pending_high_surrogate = 0u;
                    win_clear_pending_char(sw);
                } else if (act == UI_WIN_SPACE_SKIP_DISPATCH) {
                    skip_dispatch = true;
                    win_clear_pending_char(sw);
                    maybe_push_mods(sw, mods, mono_ns());
                }
                }
            }
            ui_host_borrow_end(&wb);
        }
        if (!skip_translate) TranslateMessage(&msg);
        if (!skip_dispatch) DispatchMessageW(&msg);
    }
}

// -----------------------------------------------------------------------------
// Windows internal helper exports (declared in ui_win.h)
// -----------------------------------------------------------------------------
void blood_win_wake_ui(void) {
    HANDLE ev = win_global_wake_event();
    if (ev) (void)SetEvent(ev);
}

void *blood_win_hwnd_for_host(uint64_t host) {
    return ui_win_hwnd_for_host(host);
}

uint32_t blood_win_set_window_opacity(void *hwnd, float alpha) {
    if (!hwnd || isnan(alpha)) return 0u;
    if (alpha < 0.0f) alpha = 0.0f;
    else if (alpha > 1.0f) alpha = 1.0f;

    UiHostBorrow wb __attribute__((cleanup(ui_host_borrow_end))) = { &g_shells, 0uLL, NULL };
    WinShell *s = borrow_shell_for_hwnd((HWND)hwnd, &wb.handle);
    wb.ptr = s;
    if (!s || s->headless || !s->hwnd || ui_shell_core_is_closing(&s->core)) return 0u;
    if (s->owner_tid != GetCurrentThreadId()) return 0u;
    if (alpha == s->opacity) return 1u;

    if (s->uses_dcomp) {
        if (!s->dcomp_dev || !s->dcomp_visual) return 0u;
        if (alpha >= 1.0f) {
            if (s->dcomp_effect_attached) {
                if (FAILED(s->dcomp_visual->lpVtbl->SetEffect(s->dcomp_visual, NULL))) return 0u;
                if (FAILED(s->dcomp_dev->lpVtbl->Commit(s->dcomp_dev))) return 0u;
                s->dcomp_effect_attached = false;
            }
            s->opacity = 1.0f;
            return 1u;
        }
        if (!s->dcomp_effect) {
            BloodDCompEffectGroup *eg = NULL;
            HRESULT hr = s->dcomp_dev->lpVtbl->CreateEffectGroup(s->dcomp_dev, &eg);
            if (FAILED(hr) || !eg) return 0u;
            s->dcomp_effect = eg;
        }
        if (FAILED(s->dcomp_effect->lpVtbl->SetOpacity(s->dcomp_effect, alpha))) return 0u;
        if (!s->dcomp_effect_attached) {
            if (FAILED(s->dcomp_visual->lpVtbl->SetEffect(s->dcomp_visual, s->dcomp_effect))) return 0u;
            s->dcomp_effect_attached = true;
        }
        if (FAILED(s->dcomp_dev->lpVtbl->Commit(s->dcomp_dev))) return 0u;
        s->opacity = alpha;
        return 1u;
    }

    LONG_PTR ex = GetWindowLongPtrW(s->hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_LAYERED) == 0) {
        if (alpha >= 1.0f) {
            s->opacity = 1.0f;
            return 1u;
        }
        SetLastError(0u);
        if (SetWindowLongPtrW(s->hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED) == 0 && GetLastError() != 0u) {
            return 0u;
        }
    }
    BYTE b_alpha = (BYTE)llround((double)alpha * 255.0);
    if (!SetLayeredWindowAttributes(s->hwnd, 0u, b_alpha, LWA_ALPHA)) return 0u;
    s->opacity = alpha;
    return 1u;
}

uint32_t blood_win_set_titlebar(
    void *hwnd, float height_pt, uint32_t flags,
    const float *client_rects_xywh, uint32_t rect_count
) {
    const uint32_t known_flags = BLOOD_WIN_TITLEBAR_CUSTOM_BUTTONS
                               | BLOOD_WIN_TITLEBAR_SYSMENU
                               | BLOOD_WIN_TITLEBAR_NO_F11;
    if (!hwnd || !isfinite(height_pt) || height_pt < 0.0f || height_pt > 16384.0f) return 0u;
    if ((flags & ~known_flags) != 0u) return 0u;
    if (rect_count > BLOOD_WIN_TITLEBAR_MAX_RECTS) return 0u;
    if (rect_count > 0u && !client_rects_xywh) return 0u;

    uint32_t keep = 0u;
    for (uint32_t i = 0u; i < rect_count; i++) {
        const float *r = client_rects_xywh + (size_t)i * 4u;
        if (!isfinite(r[0]) || !isfinite(r[1]) || !isfinite(r[2]) || !isfinite(r[3])) return 0u;
        if (r[2] < 0.0f || r[3] < 0.0f) return 0u;
        if (r[2] > 0.0f && r[3] > 0.0f) keep++;
    }

    UiHostBorrow wb __attribute__((cleanup(ui_host_borrow_end))) = { &g_shells, 0uLL, NULL };
    WinShell *s = borrow_shell_for_hwnd((HWND)hwnd, &wb.handle);
    wb.ptr = s;
    if (!s || s->headless || !s->hwnd || ui_shell_core_is_closing(&s->core)) return 0u;
    if (s->owner_tid != GetCurrentThreadId() || !s->unified_toolbar) return 0u;

    WinRectF *copy = NULL;
    if (keep > 0u) {
        copy = (WinRectF *)malloc((size_t)keep * sizeof(WinRectF));
        if (!copy) return 0u;
        uint32_t dst = 0u;
        for (uint32_t i = 0u; i < rect_count; i++) {
            const float *r = client_rects_xywh + (size_t)i * 4u;
            if (r[2] > 0.0f && r[3] > 0.0f) {
                copy[dst++] = (WinRectF){ r[0], r[1], r[2], r[3] };
            }
        }
    }

    bool custom_changed = ((s->titlebar_flags ^ flags) & BLOOD_WIN_TITLEBAR_CUSTOM_BUTTONS) != 0u;
    free(s->titlebar_rects);
    s->titlebar_rects = copy;
    s->titlebar_rect_count = keep;
    s->titlebar_h_pt = height_pt;
    s->titlebar_flags = flags;
    if (custom_changed) {
        win_notify_caption_change(s);
        if ((flags & BLOOD_WIN_TITLEBAR_CUSTOM_BUTTONS) != 0u) {
            s->cap_frame.valid = false;
        }
    }
    return 1u;
}

uint32_t blood_win_set_window_icon(void *hwnd, const uint8_t *rgba, uint32_t w, uint32_t h) {
    if (!hwnd) return 0u;
    if (!rgba) {
        if (w != 0u || h != 0u) return 0u;
    } else if (w == 0u || h == 0u || w > 1024u || h > 1024u) {
        return 0u;
    }

    UiHostBorrow wb __attribute__((cleanup(ui_host_borrow_end))) = { &g_shells, 0uLL, NULL };
    WinShell *s = borrow_shell_for_hwnd((HWND)hwnd, &wb.handle);
    wb.ptr = s;
    if (!s || s->headless || !s->hwnd || ui_shell_core_is_closing(&s->core)) return 0u;
    if (s->owner_tid != GetCurrentThreadId()) return 0u;

    UINT dpi = GetDpiForWindow(s->hwnd);
    if (dpi < 48u) dpi = 96u;
    if (!rgba) {
        s->has_custom_icon = false;
        win_apply_default_window_icon(s, dpi);
        return 1u;
    }

    int sm_w = win_clamp_icon_px(GetSystemMetricsForDpi(SM_CXSMICON, dpi), 16);
    int sm_h = win_clamp_icon_px(GetSystemMetricsForDpi(SM_CYSMICON, dpi), 16);
    int bg_w = win_clamp_icon_px(GetSystemMetricsForDpi(SM_CXICON, dpi), 32);
    int bg_h = win_clamp_icon_px(GetSystemMetricsForDpi(SM_CYICON, dpi), 32);
    HICON new_small = win_create_hicon_from_rgba(rgba, w, h, sm_w, sm_h);
    HICON new_big = win_create_hicon_from_rgba(rgba, w, h, bg_w, bg_h);
    if (!new_small || !new_big) {
        if (new_small) (void)DestroyIcon(new_small);
        if (new_big) (void)DestroyIcon(new_big);
        return 0u;
    }
    s->has_custom_icon = true;
    win_replace_window_icons(s, new_small, new_big);
    return 1u;
}

uint32_t blood_win_system_appearance(uint32_t *out_words, uint32_t cap) {
    if (!out_words || cap == 0u) return 0u;
    uint32_t words[BLOOD_WIN_APPEARANCE_WORDS];
    memset(words, 0, sizeof(words));

    PFN_RegGetValueW reg_get = win_reg_get_value_w();
    static const wchar_t k_pers[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    static const wchar_t k_dwm[] = L"Software\\Microsoft\\Windows\\DWM";
    static const wchar_t k_accent[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent";

    DWORD apps_light = 1u;
    DWORD sys_light = 0u;
    DWORD transparency = 1u;
    (void)win_reg_read_dword(reg_get, k_pers, L"AppsUseLightTheme", &apps_light);
    (void)win_reg_read_dword(reg_get, k_pers, L"SystemUsesLightTheme", &sys_light);
    (void)win_reg_read_dword(reg_get, k_pers, L"EnableTransparency", &transparency);

    uint32_t flags = 0u;
    if (apps_light != 0u) flags |= BLOOD_WIN_APPEARANCE_APPS_LIGHT;
    if (sys_light != 0u) flags |= BLOOD_WIN_APPEARANCE_SYSTEM_LIGHT;
    if (transparency != 0u) flags |= BLOOD_WIN_APPEARANCE_TRANSPARENCY;

    HIGHCONTRASTW hc;
    memset(&hc, 0, sizeof(hc));
    hc.cbSize = (UINT)sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, (UINT)sizeof(hc), &hc, 0u) &&
        (hc.dwFlags & HCF_HIGHCONTRASTON) != 0u) {
        flags |= BLOOD_WIN_APPEARANCE_HIGH_CONTRAST;
    }

    BOOL animate = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0u, &animate, 0u) && !animate) {
        flags |= BLOOD_WIN_APPEARANCE_REDUCE_MOTION;
    }

    DWORD accent = 0u;
    if (win_reg_read_dword(reg_get, k_dwm, L"AccentColor", &accent)) {
        flags |= BLOOD_WIN_APPEARANCE_HAS_ACCENT;
        words[1] = (uint32_t)accent;
    }

    if (reg_get) {
        uint8_t pal[32];
        memset(pal, 0, sizeof(pal));
        DWORD psz = (DWORD)sizeof(pal);
        if (reg_get(HKEY_CURRENT_USER, k_accent, L"AccentPalette",
                    RRF_RT_REG_BINARY, NULL, pal, &psz) == ERROR_SUCCESS &&
            psz == (DWORD)sizeof(pal)) {
            flags |= BLOOD_WIN_APPEARANCE_HAS_PALETTE;
            for (uint32_t i = 0u; i < 8u; i++) {
                const uint8_t *p = pal + (size_t)i * 4u;
                words[2u + i] = (uint32_t)p[0]
                              | ((uint32_t)p[1] << 8)
                              | ((uint32_t)p[2] << 16)
                              | ((uint32_t)p[3] << 24);
            }
        }
    }

    words[0] = flags;
    uint32_t n = cap < BLOOD_WIN_APPEARANCE_WORDS ? cap : BLOOD_WIN_APPEARANCE_WORDS;
    memcpy(out_words, words, (size_t)n * sizeof(uint32_t));
    return n;
}

static bool win_cursor_in_client(HWND hwnd) {
    if (!hwnd || !IsWindowVisible(hwnd)) return false;
    POINT pt = { 0, 0 };
    if (!GetCursorPos(&pt)) return false;
    if (WindowFromPoint(pt) != hwnd) return false;
    RECT cr = { 0 };
    POINT client_pt = pt;
    if (!GetClientRect(hwnd, &cr) || !ScreenToClient(hwnd, &client_pt)) return false;
    if (!PtInRect(&cr, client_pt)) return false;
    return SendMessageW(hwnd, WM_NCHITTEST, 0u, MAKELPARAM(pt.x, pt.y)) == HTCLIENT;
}

uint64_t ui_win_post_wake(uint64_t host) {
    BORROW_SHELL(s, host);
    if (!s) return 0uLL;
    signal_wake(s);
    return 1uLL;
}

uint64_t ui_win_set_cursor(uint64_t host, uint32_t cursor) {
    BORROW_SHELL(s, host);
    if (!s) return 0uLL;
    LPCWSTR idc = IDC_ARROW;
    switch (cursor) {
        case UI_WIN_CURSOR_IBEAM:       idc = IDC_IBEAM; break;
        case UI_WIN_CURSOR_HAND:        idc = IDC_HAND; break;
        case UI_WIN_CURSOR_SIZE_WE:     idc = IDC_SIZEWE; break;
        case UI_WIN_CURSOR_SIZE_NS:     idc = IDC_SIZENS; break;
        case UI_WIN_CURSOR_WAIT:        idc = IDC_WAIT; break;
        case UI_WIN_CURSOR_CROSS:       idc = IDC_CROSS; break;
        case UI_WIN_CURSOR_NOT_ALLOWED: idc = IDC_NO; break;
        default:                        idc = IDC_ARROW; break;
    }
    HCURSOR prev = s->hcursor;
    s->hcursor = LoadCursorW(NULL, idc);
    if (!s->headless && s->hwnd && s->hcursor != prev && s->owner_tid == GetCurrentThreadId()
        && win_cursor_in_client(s->hwnd)) {
        SetCursor(s->hcursor);
    }
    return 1uLL;
}

uint64_t ui_win_debug_error_count(uint64_t host) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu) return 0uLL;
    return ui_gpu_debug_error_count(s->gpu);
}

void *ui_win_a11y_root_for_host(uint64_t host) {
    BORROW_SHELL(s, host);
    if (!s) return NULL;
    void *provider = NULL;
    AcquireSRWLockShared(&s->a11y_mu);
    if (s->a11y) provider = ui_win_a11y_create_root_provider(s->a11y);
    ReleaseSRWLockShared(&s->a11y_mu);
    return provider;
}

void *ui_win_hwnd_for_host(uint64_t host) {
    BORROW_SHELL(s, host);
    if (!s || s->headless) return NULL;
    return (void *)s->hwnd;
}

// -----------------------------------------------------------------------------
// ALL 58 Unified WindowHost ABI Exports (pkg/ui/ui_host_abi.h)
// -----------------------------------------------------------------------------

// 1. blood_ui_capabilities
uint64_t blood_ui_capabilities(void) {
    return UI_CAP_WIN_BASE | (win_supports_system_backdrop() ? UI_CAP_GLASS : 0uLL);
}

static bool match_scripted_headless(void *ptr, void *ctx) {
    (void)ctx;
    WinShell *cand = (WinShell *)ptr;
    if (!cand->headless) return false;
    AcquireSRWLockShared(&cand->mu);
    bool scripted = !cand->custom_headless;
    ReleaseSRWLockShared(&cand->mu);
    return scripted;
}

uint64_t blood_ui_now_ns(void) {
    return ui_host_table_for_each(&g_shells, match_scripted_headless, NULL) ? 0uLL : mono_ns();
}

static void close_shell_discard(void *ptr) { destroy_shell((WinShell *)ptr, false); }

// 2. blood_ui_open
uint64_t blood_ui_open(uint64_t w, uint64_t h, const uint8_t *title, uint64_t title_len, uint64_t kind) {
    ensure_win_init();
    WinShell *s = calloc(1u, sizeof(WinShell));
    if (!s) return 0uLL;
    s->owner_tid = GetCurrentThreadId();

    InitializeSRWLock(&s->mu);
    InitializeSRWLock(&s->a11y_mu);
    ui_shell_core_init(&s->core, false);

    uint64_t base_kind = kind & UI_WINDOW_KIND_MASK;
    s->hidden = (kind & UI_WINDOW_START_HIDDEN) != 0uLL;
    s->is_overlay = (base_kind == UI_WINDOW_OVERLAY_HUD);
    s->is_panel = (base_kind == UI_WINDOW_FLOATING_PANEL) || s->is_overlay;
    s->unified_toolbar = ((kind & UI_WINDOW_UNIFIED_TOOLBAR) != 0uLL) && !s->is_panel && !s->is_overlay;
    s->titlebar_h_pt = BLOOD_WIN_TITLEBAR_DEFAULT_HEIGHT_PT;
    s->no_key = ((kind & UI_WINDOW_NO_KEY) != 0uLL) || s->is_overlay;
    s->activating = ((kind & UI_WINDOW_ACTIVATING) != 0uLL) && !s->no_key;
    s->ignores_mouse = (kind & UI_WINDOW_IGNORES_MOUSE) != 0uLL;
    s->opacity = 1.0f;
    if ((kind & UI_WINDOW_HEADLESS_DAEMON) != 0uLL) {
        s->headless_daemon = true;
        s->custom_headless = true;
    }
    s->theme_light = (kind & UI_WINDOW_LIGHT) != 0uLL;
    s->glass_dark = !s->theme_light;

    s->w_pt = (w == 0uLL) ? 800u : (w > 16384uLL ? 16384u : (uint32_t)w);
    s->h_pt = (h == 0uLL) ? 600u : (h > 16384uLL ? 16384u : (uint32_t)h);
    s->ui_scale = 1.0f;
    s->scale = 1.0f;
    s->script_len = 240;
    s->hcursor = LoadCursorW(NULL, IDC_ARROW);
    s->prefer_warp = env_flag_set(L"BLOOD_UI_PREFER_WARP");

    if (win_copy_title_utf8(s->title, title, title_len) == 0u) {
        snprintf(s->title, sizeof(s->title), "Blood UI");
    }

    parse_win_cmdline(s);
    s->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->wake_event) {
        destroy_shell(s, false);
        return 0uLL;
    }

    s->a11y = ui_win_a11y_create(s->title, on_a11y_action, s);

    WinShell *prev_creating_shell = tl_win_creating_shell;
    HWND prev_creating_hwnd = tl_win_creating_hwnd;
    bool ok = false;
    if (s->png_path || s->headless_daemon) {
        s->headless = true;
        if (s->headless_daemon) {
            s->max_frames = 0;
        } else if (!s->custom_headless) {
            wchar_t script_buf[4];
            DWORD script_n = GetEnvironmentVariableW(L"BLOOD_UI_HEADLESS_SCRIPT", script_buf, 4u);
            if (script_n == 1u && script_buf[0] == L'1') {
                s->max_frames = 0;
            } else {
                s->custom_headless = true;
                s->max_frames = s->live_frame_limit;
            }
        }
        s->scale = (kind & UI_WINDOW_SCALE_1X) != 0uLL ? 1.0f : 2.0f;
        UiWinSurface surf = {
            .kind = UI_WIN_SURFACE_HEADLESS,
            .hwnd = NULL,
            .prefer_warp = s->prefer_warp,
            .is_overlay = s->is_overlay,
            .theme_light = s->theme_light,
        };
        s->gpu = ui_gpu_create(&surf, s->w_pt, s->h_pt, effective_scale(s));
        ok = (s->gpu != NULL);
    } else {
        s->headless = false;
        // Keep headless shells thread-agile (no STA COM, HWND, DComp, or HWND-bound UIA).
        HRESULT com_hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        s->com_init = (com_hr == S_OK || com_hr == S_FALSE);
        tl_win_creating_shell = s;
        tl_win_creating_hwnd = NULL;
        ok = init_windowed_surface(s);
        if (ok && s->a11y) {
            ui_win_a11y_set_hwnd(s->a11y, s->hwnd);
            ui_win_a11y_set_scale(s->a11y, s->scale, ui_scale_of(s));
        }
    }

    if (!ok) {
        tl_win_creating_shell = prev_creating_shell;
        tl_win_creating_hwnd = prev_creating_hwnd;
        destroy_shell(s, false);
        return 0uLL;
    }

    uint64_t handle = ui_host_table_alloc(&g_shells, s);
    if (handle == 0uLL) {
        tl_win_creating_shell = prev_creating_shell;
        tl_win_creating_hwnd = prev_creating_hwnd;
        destroy_shell(s, false);
        return 0uLL;
    }
    BORROW_SHELL(pub_s, handle);
    tl_win_creating_shell = prev_creating_shell;
    tl_win_creating_hwnd = prev_creating_hwnd;
    if (!pub_s) {
        (void)ui_host_table_close(&g_shells, handle, wake_shell_for_close, close_shell_discard);
        return 0uLL;
    }
    pub_s->self_handle = handle;

    if (!pub_s->headless && !pub_s->hidden && win_shell_alive(pub_s)) {
        HWND show_hwnd = pub_s->hwnd;
        if (!pub_s->has_presented) set_shell_cloaked(pub_s, true);
        bool non_act = win_shell_non_activating(pub_s);
        ShowWindow(show_hwnd, non_act ? SW_SHOWNOACTIVATE : SW_SHOW);
        if (!win_shell_alive(pub_s)) return 0uLL;
        UpdateWindow(pub_s->hwnd);
        if (!win_shell_alive(pub_s)) return 0uLL;
        if (pub_s->cloaked && !non_act) pub_s->pending_activate = true;
    }

    return handle;
}

static void close_shell_deferred(void *ptr) {
    destroy_shell((WinShell *)ptr, true);
}

static inline bool ui_win_wrong_owner_thread(bool headless, uint32_t owner_tid, uint32_t cur_tid) {
    return !headless && owner_tid != cur_tid;
}

// 3. blood_ui_close
uint64_t blood_ui_close(uint64_t host) {
    bool wrong_thread = false;
    {
        BORROW_SHELL(s, host);
        if (!s) return 0uLL;
        wrong_thread = ui_win_wrong_owner_thread(s->headless, (uint32_t)s->owner_tid, (uint32_t)GetCurrentThreadId());
    }
    if (wrong_thread) {
        // Windowed shells stay owner-thread affine: DestroyWindow, UnregisterHotKey, and STA
        // CoUninitialize are thread-affine, so refuse off-thread close (returning
        // UI_CLOSE_WRONG_THREAD) instead of freeing WinShell under a live HWND or unbalancing
        // another thread's COM apartment. Headless shells skip STA COM / HWND and may be closed
        // from any thread when externally serialized.
        SetLastError(ERROR_ACCESS_DENIED);
        return UI_CLOSE_WRONG_THREAD;
    }
    // Re-entrant close while this thread holds BORROW_SHELL (e.g. inside WM_SIZE -> tl_win_live_fn)
    // defers teardown until the outermost borrow ends instead of self-deadlocking.
    (void)ui_host_table_close(&g_shells, host, wake_shell_for_close, close_shell_deferred);
    return 0uLL;
}

// 3b. blood_ui_adopt
uint64_t blood_ui_adopt(uint64_t host) {
    if (host == 0uLL || tl_win_live_fn != NULL || tl_win_in_live_cb) return 0uLL;
    BORROW_SHELL(s, host);
    if (!s || ui_shell_core_is_closing(&s->core)) return 0uLL;
    if (ui_win_wrong_owner_thread(s->headless, (uint32_t)s->owner_tid, (uint32_t)GetCurrentThreadId())) {
        UI_HOST_END_BORROW(s);
        SetLastError(ERROR_ACCESS_DENIED);
        return 0uLL;
    }
    if (ui_shell_core_live_active(&s->core)) return 0uLL;
    for (size_t i = 0u; i < s->hotkeys_cap; i++) {
        if (s->hotkeys[i].used) {
            if (!s->headless && s->hwnd) (void)UnregisterHotKey(s->hwnd, (int)s->hotkeys[i].id);
            s->hotkeys[i].used = false;
            s->hotkeys[i].id = 0u;
        }
    }
    free(s->hotkeys);
    s->hotkeys = NULL;
    s->hotkeys_cap = 0u;
    if (!s->headless && s->hwnd) {
        MSG hm;
        while (PeekMessageW(&hm, s->hwnd, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) {}
    }
    if (!s->headless && s->hwnd) {
        HIMC himc = ImmGetContext(s->hwnd);
        if (himc) {
            (void)ImmNotifyIME(himc, NI_COMPOSITIONSTR, CPS_CANCEL, 0u);
            ImmReleaseContext(s->hwnd, himc);
        }
        (void)ImmAssociateContextEx(s->hwnd, NULL, 0u);
    }
    HCURSOR arrow = LoadCursorW(NULL, IDC_ARROW);
    HCURSOR prev_cursor = s->hcursor;
    s->hcursor = arrow;
    if (!s->headless && s->hwnd && s->hcursor != prev_cursor && win_cursor_in_client(s->hwnd)) SetCursor(arrow);
    UiWinA11y *fresh_a11y = ui_win_a11y_create(s->title, on_a11y_action, s);
    AcquireSRWLockExclusive(&s->a11y_mu);
    AcquireSRWLockExclusive(&s->mu);
    if (ui_shell_core_is_closing(&s->core) ||
        ui_shell_core_live_active(&s->core)) {
        ReleaseSRWLockExclusive(&s->mu);
        ReleaseSRWLockExclusive(&s->a11y_mu);
        if (fresh_a11y) ui_win_a11y_destroy(fresh_a11y);
        return 0uLL;
    }
    UiWinA11y *old_a11y = s->a11y;
    s->a11y = NULL;
    ReleaseSRWLockExclusive(&s->mu);
    ReleaseSRWLockExclusive(&s->a11y_mu);
    if (old_a11y) ui_win_a11y_destroy(old_a11y);
    if (fresh_a11y) {
        if (!s->headless && s->hwnd) ui_win_a11y_set_hwnd(fresh_a11y, s->hwnd);
        ui_win_a11y_set_scale(fresh_a11y, s->scale, ui_scale_of(s));
    }
    AcquireSRWLockExclusive(&s->a11y_mu);
    AcquireSRWLockExclusive(&s->mu);
    if (ui_shell_core_is_closing(&s->core)) {
        ReleaseSRWLockExclusive(&s->mu);
        ReleaseSRWLockExclusive(&s->a11y_mu);
        if (fresh_a11y) ui_win_a11y_destroy(fresh_a11y);
        return 0uLL;
    }
    UiWinA11y *discard_a11y = NULL;
    if (s->a11y == NULL) {
        s->a11y = fresh_a11y;
    } else {
        discard_a11y = fresh_a11y;
    }
    if (ui_shell_core_live_active(&s->core)) {
        ReleaseSRWLockExclusive(&s->mu);
        ReleaseSRWLockExclusive(&s->a11y_mu);
        if (discard_a11y) ui_win_a11y_destroy(discard_a11y);
        return 0uLL;
    }
    if (s->headless) s->custom_headless = true;
    s->buttons_down = 0u;
    s->nc_hover = 0;
    s->nc_pressed = 0;
    s->cap_frame.valid = false;
    HWND adopt_hwnd = s->headless ? NULL : s->hwnd;
    s->pending_high_surrogate = 0u;
    s->consumed_keys = 0u;
    win_clear_pending_char(s);
    s->last_mods = 0u;
    s->ime_cursor = (UiImeCursor){ 0 };
    ui_ime_buf_free(&s->ime_preedit);
    ui_ime_commit_queue_free(&s->ime_commits);
    bool had_pending = s->quit_pending;
    uint32_t saved_mods = s->quit_pending_mods;
    uint64_t saved_ns = s->quit_pending_ns;
    s->quit_pending = false;
    s->quit_pending_mods = 0u;
    s->quit_pending_ns = 0uLL;
    for (uint32_t src = s->head; src != s->tail; src = (src + 1u) % INBOX_CAP) {
        if (s->inbox[src].kind == EV_QUIT) {
            ui_inbox_latch_quit(&s->quit_pending, &s->quit_pending_mods, &s->quit_pending_ns, s->inbox[src].mods, s->inbox[src].t_ns);
        }
    }
    if (had_pending) {
        ui_inbox_latch_quit(&s->quit_pending, &s->quit_pending_mods, &s->quit_pending_ns, saved_mods, saved_ns);
    }
    s->tail = s->head;
    s->queued_resize_synthetic = false;
    (void)flush_quit_locked(s);
    uint64_t ts = mono_ns();
    bool resize_queued = push_locked(s, (HostEvent){
        .kind = EV_RESIZE,
        .mods = 0u,
        .a = (int32_t)(s->w_pt * 16u),
        .b = (int32_t)(s->h_pt * 16u),
        .t_ns = ts,
    });
    s->queued_resize_synthetic = resize_queued;
    bool focused = s->headless ? true : s->focused;
    (void)push_locked(s, (HostEvent){
        .kind = focused ? UI_EV_FOCUS : UI_EV_BLUR,
        .mods = 0u,
        .a = 0,
        .b = 0,
        .t_ns = ts,
    });
    if (s->wake_event) (void)SetEvent(s->wake_event);
    ReleaseSRWLockExclusive(&s->mu);
    ReleaseSRWLockExclusive(&s->a11y_mu);
    if (discard_a11y) ui_win_a11y_destroy(discard_a11y);
    if (adopt_hwnd && GetCapture() == adopt_hwnd) ReleaseCapture();
    signal_wake_post_hwnd(s);
    return host;
}

// 4. blood_ui_set_visible
uint64_t blood_ui_set_visible(uint64_t host, uint64_t visible) {
    BORROW_SHELL(s, host);
    if (!s || s->headless || !s->hwnd) return 0uLL;
    bool want_hidden = (visible == 0uLL);
    if (want_hidden) {
        if (s->hidden) return 0uLL;
        s->hidden = true;
        s->animating = false;
        s->pending_activate = false;
        s->nc_hover = 0;
        s->nc_pressed = 0;
        s->nc_mouse_tracked = false;
        HWND hide_hwnd = s->hwnd;
        if (GetCapture() == hide_hwnd) ReleaseCapture();
        if (!win_shell_alive(s)) return 0uLL;
        ShowWindow(s->hwnd, SW_HIDE);
        if (!win_shell_alive(s)) return 0uLL;
        if (s->cloaked) set_shell_cloaked(s, false);
        return 1uLL;
    }

    bool was_hidden = s->hidden;
    bool non_act = win_shell_non_activating(s);
    s->hidden = false;
    if (was_hidden && !s->has_presented) set_shell_cloaked(s, true);
    else if (s->cloaked && s->has_presented) set_shell_cloaked(s, false);
    HWND show_hwnd = s->hwnd;
    if (non_act) {
        ShowWindow(show_hwnd, SW_SHOWNOACTIVATE);
        if (!win_shell_alive(s)) return 0uLL;
        if ((s->is_panel || s->is_overlay) && (GetWindowLongPtrW(s->hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) {
            (void)SetWindowPos(s->hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            if (!win_shell_alive(s)) return 0uLL;
        }
        if (was_hidden) UpdateWindow(s->hwnd);
    } else {
        ShowWindow(show_hwnd, IsIconic(show_hwnd) ? SW_RESTORE : SW_SHOW);
        if (!win_shell_alive(s)) return 0uLL;
        if (was_hidden) {
            UpdateWindow(s->hwnd);
            if (!win_shell_alive(s)) return 0uLL;
        }
        if (s->cloaked) {
            s->pending_activate = true;
        } else {
            (void)SetForegroundWindow(s->hwnd);
        }
    }
    return 1uLL;
}

// 4b. blood_ui_set_title
uint64_t blood_ui_set_title(uint64_t host, const uint8_t *title, uint64_t title_len) {
    BORROW_SHELL(s, host);
    if (!s || (title_len > 0uLL && !title)) return 0uLL;
    (void)win_copy_title_utf8(s->title, title, title_len);
    AcquireSRWLockShared(&s->a11y_mu);
    if (s->a11y) ui_win_a11y_set_title(s->a11y, s->title);
    ReleaseSRWLockShared(&s->a11y_mu);
    if (s->headless) return 1uLL;
    if (!s->hwnd) return 0uLL;
    wchar_t wtitle[UI_WIN_TITLE_CAP];
    ui_win_title_to_wide(s->title, wtitle, L"");
    return SetWindowTextW(s->hwnd, wtitle) ? 1uLL : 0uLL;
}

// 4c. blood_ui_set_theme
uint64_t blood_ui_set_theme(uint64_t host, uint64_t light) {
    BORROW_SHELL(s, host);
    if (!s || light > 1uLL) return 0uLL;
    s->theme_light = (light != 0uLL);
    s->glass_dark = !s->theme_light;
    ui_gpu_set_theme(s->gpu, s->theme_light);
    if (s->headless) return 1uLL;
    if (!s->hwnd) return 0uLL;
    BOOL dark = s->theme_light ? FALSE : TRUE;
    HRESULT hr = DwmSetWindowAttribute(s->hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    if (s->unified_toolbar) {
        apply_dwm_border(s);
        win_notify_caption_change(s);
    }
    return SUCCEEDED(hr) ? 1uLL : 0uLL;
}

// 5. blood_ui_set_window_level
uint64_t blood_ui_set_window_level(uint64_t host, uint64_t level) {
    BORROW_SHELL(s, host);
    if (!s || level > UI_WINDOW_LEVEL_SCREEN_SAVER) return 0uLL;
    if (s->headless || !s->hwnd) return 1uLL;
    HWND z = (level == UI_WINDOW_LEVEL_NORMAL) ? HWND_NOTOPMOST : HWND_TOPMOST;
    SetWindowPos(s->hwnd, z, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return 1uLL;
}

// 6. blood_ui_set_logical_size
void blood_ui_set_logical_size(uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    BORROW_SHELL(s, host);
    if (!s || w_pt < 10u || h_pt < 10u) return;
    if (w_pt > 16384u) w_pt = 16384u;
    if (h_pt > 16384u) h_pt = 16384u;
    uint32_t min_w_u = s->min_w_pt > 0.0f ? (uint32_t)ceilf(s->min_w_pt) : 0u;
    uint32_t min_h_u = s->min_h_pt > 0.0f ? (uint32_t)ceilf(s->min_h_pt) : 0u;
    if (w_pt < min_w_u) w_pt = min_w_u;
    if (h_pt < min_h_u) h_pt = min_h_u;
    if (w_pt > 16384u) w_pt = 16384u;
    if (h_pt > 16384u) h_pt = 16384u;

    uint32_t req_w = w_pt;
    uint32_t req_h = h_pt;
    s->w_pt = w_pt;
    s->h_pt = h_pt;

    resize_hwnd_for_shell(s);
    if (!win_shell_alive(s)) return;
    if (!s->headless && s->hwnd) {
        clamp_window_to_work(s, s->hwnd, req_w, req_h, true);
        if (!win_shell_alive(s)) return;
    }
    resize_gpu_for_shell(s);
    AcquireSRWLockExclusive(&s->mu);
    win_patch_synthetic_resize_locked(s);
    ReleaseSRWLockExclusive(&s->mu);
}

// 7. blood_ui_set_min_size
uint64_t blood_ui_set_min_size(uint64_t host, float min_w_pt, float min_h_pt) {
    BORROW_SHELL(s, host);
    if (!s || !isfinite(min_w_pt) || !isfinite(min_h_pt)) return 0uLL;
    s->min_w_pt = clamp_min_dim_pt(min_w_pt);
    s->min_h_pt = clamp_min_dim_pt(min_h_pt);
    uint32_t min_w_u = s->min_w_pt > 0.0f ? (uint32_t)ceilf(s->min_w_pt) : 0u;
    uint32_t min_h_u = s->min_h_pt > 0.0f ? (uint32_t)ceilf(s->min_h_pt) : 0u;
    if (min_w_u > s->w_pt || min_h_u > s->h_pt) {
        uint32_t nw = min_w_u > s->w_pt ? min_w_u : s->w_pt;
        uint32_t nh = min_h_u > s->h_pt ? min_h_u : s->h_pt;
        s->w_pt = nw;
        s->h_pt = nh;
        resize_hwnd_for_shell(s);
        if (!win_shell_alive(s)) return 0uLL;
        resize_gpu_for_shell(s);
        AcquireSRWLockExclusive(&s->mu);
        win_patch_synthetic_resize_locked(s);
        ReleaseSRWLockExclusive(&s->mu);
    }
    return 1uLL;
}

uint64_t blood_ui_set_cursor(uint64_t host, uint32_t kind) {
    uint32_t win_kind = UI_WIN_CURSOR_ARROW;
    switch (kind) {
        case UI_CURSOR_DEFAULT:   win_kind = UI_WIN_CURSOR_ARROW; break;
        case UI_CURSOR_POINTER:   win_kind = UI_WIN_CURSOR_HAND; break;
        case UI_CURSOR_TEXT:      win_kind = UI_WIN_CURSOR_IBEAM; break;
        case UI_CURSOR_RESIZE_EW: win_kind = UI_WIN_CURSOR_SIZE_WE; break;
        case UI_CURSOR_RESIZE_NS: win_kind = UI_WIN_CURSOR_SIZE_NS; break;
        default:                  return 0uLL;
    }
    return ui_win_set_cursor(host, win_kind);
}

uint64_t blood_ui_set_overlay_hits(uint64_t host, const ClipRect *rects, uint64_t rects_len, uint64_t blocking_len) {
    if (blocking_len > rects_len) return 0uLL;
    if (rects_len > (uint64_t)UI_OVERLAY_HIT_CAP || (rects_len > 0uLL && !rects)) return 0uLL;
    BORROW_SHELL(s, host);
    return s ? 1uLL : 0uLL;
}

// 8. blood_ui_toggle_fullscreen
uint64_t blood_ui_toggle_fullscreen(uint64_t host) {
    if (tl_win_in_live_cb) return 0uLL;
    BORROW_SHELL(s, host);
    return s ? toggle_fullscreen_shell(s) : 0uLL;
}

// 9. blood_ui_post_event
uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b) {
    BORROW_SHELL(s, host);
    if (!s) return 0uLL;
    HostEvent ev = {
        .kind = (uint32_t)kind,
        .mods = (uint32_t)mods,
        .a = (int32_t)a,
        .b = (int32_t)b,
        .t_ns = mono_ns(),
    };
    AcquireSRWLockExclusive(&s->mu);
    s->custom_headless = true;
    s->max_frames = 0;
    bool ok = push_locked(s, ev);
    if (ok && s->wake_event) (void)SetEvent(s->wake_event);
    ReleaseSRWLockExclusive(&s->mu);
    if (ok) signal_wake_post_hwnd(s);
    return ok ? 1uLL : 0uLL;
}

// 10. blood_ui_poll
static uint64_t poll_internal(uint64_t host, uint64_t wait_ms, HostEvent *ev_buf, uint64_t ev_cap) {
    BORROW_SHELL(s, host);
    if (!s || !ev_buf || ev_cap == 0uLL) return 0uLL;

    if (s->headless) {
        AcquireSRWLockExclusive(&s->mu);
        bool custom = s->custom_headless;
        bool empty = (s->head == s->tail) && !s->quit_pending;
        bool explicit_wake = s->wake_signaled;
        s->wake_signaled = false;
        if (empty && !explicit_wake && s->wake_event) (void)ResetEvent(s->wake_event);
        if (custom && !ui_shell_core_is_closing(&s->core) && empty && s->max_frames > 0) {
            bool done = s->script_step >= s->max_frames;
            if (!done) s->script_step++;
            uint64_t quit_ts = done ? mono_ns() : 0uLL;
            ReleaseSRWLockExclusive(&s->mu);
            if (!done) return 0uLL;
            ev_buf[0] = (HostEvent){ .kind = EV_QUIT, .t_ns = quit_ts };
            return 1uLL;
        }
        ReleaseSRWLockExclusive(&s->mu);
        if (!custom) return headless_next_event(s, ev_buf);
        if (ui_shell_core_is_closing(&s->core)) return 0uLL;
        if (empty && !explicit_wake && wait_ms > 0uLL) {
            DWORD timeout = wait_ms > 2000uLL ? 2000u : (DWORD)wait_ms;
            HANDLE handles[2] = { NULL, NULL };
            DWORD n_handles = 0u;
            if (s->wake_event) handles[n_handles++] = s->wake_event;
            HANDLE gw = win_global_wake_event();
            if (gw) handles[n_handles++] = gw;
            if (n_handles > 0u) {
                (void)WaitForMultipleObjects(n_handles, handles, FALSE, timeout);
            }
        }
        return drain_inbox(s, ev_buf, ev_cap);
    }

    if (ui_shell_core_is_closing(&s->core)) return 0uLL;
    pump_win_messages();
    if (ui_shell_core_is_closing(&s->core)) return 0uLL;

    uint64_t now = mono_ns();
    AcquireSRWLockExclusive(&s->mu);
    bool empty = (s->head == s->tail) && !s->quit_pending;
    bool explicit_wake = s->wake_signaled;
    s->wake_signaled = false;
    if (empty && !explicit_wake && s->wake_event) (void)ResetEvent(s->wake_event);
    ReleaseSRWLockExclusive(&s->mu);

    bool drive_ticks = s->animating || (s->live_frame_limit > 0 && !s->live_quit_sent);
    if (drive_ticks && s->next_tick_ns == 0uLL) {
        s->next_tick_ns = now;
    }
    bool frame_ready_woke = false;
    bool sibling_pending = empty && !explicit_wake && any_live_inbox_pending();
    if (empty && !explicit_wake && !sibling_pending && !ui_shell_core_is_closing(&s->core)) {
        DWORD timeout = wait_ms > 2000uLL ? 2000u : (DWORD)wait_ms;
        HANDLE frame_ev = NULL;
        if (drive_ticks) {
            if (!s->hidden && (!s->hwnd || !IsIconic(s->hwnd))) {
                frame_ev = (HANDLE)ui_gpu_frame_latency_handle(s->gpu);
            }
            if (frame_ev) {
                if (timeout > FRAME_LATENCY_POLL_CAP_MS) timeout = FRAME_LATENCY_POLL_CAP_MS;
            } else {
                DWORD t = ms_until(s->next_tick_ns, now);
                if (t < timeout) timeout = t;
            }
        }
        if (timeout > 0u) {
            // Slots: self wake + global wake + self frame + up to UI_MAX_WINDOWS-1 sibling frames + hires timer.
            HANDLE handles[UI_MAX_WINDOWS + 3u] = { 0 };
            _Static_assert(UI_MAX_WINDOWS + 3u < MAXIMUM_WAIT_OBJECTS, "wait handle count fits MsgWaitForMultipleObjectsEx");
            DWORD n_handles = 0u;
            DWORD frame_idx = 0u;
            if (s->wake_event) handles[n_handles++] = s->wake_event;
            HANDLE gw = win_global_wake_event();
            if (gw) handles[n_handles++] = gw;
            if (frame_ev) {
                frame_idx = n_handles;
                handles[n_handles++] = frame_ev;
            }

            // Include animating same-thread sibling swapchains so polling an idle/hidden window
            // still wakes on sibling VSync (120/165/240 Hz) without polling.
            WinAnimSibCtx sib_ctx = { .self = s, .tid = GetCurrentThreadId(), .count = 0u };
            (void)ui_host_table_for_each(&g_shells, collect_anim_sibling_handles, &sib_ctx);
            WinShell *sib_ptrs[UI_MAX_WINDOWS] = { 0 };
            uint64_t sib_ids[UI_MAX_WINDOWS] = { 0 };
            DWORD sib_idx[UI_MAX_WINDOWS] = { 0 };
            uint32_t n_sib = 0u;
            for (uint32_t i = 0u; i < sib_ctx.count && n_handles + 1u < UI_MAX_WINDOWS + 3u; i++) {
                uint64_t sid = sib_ctx.ids[i];
                WinShell *sib = (WinShell *)ui_host_table_borrow(&g_shells, sid);
                if (!sib) continue;
                HANDLE sev = (!sib->hidden && sib->animating && (!sib->hwnd || !IsIconic(sib->hwnd)) && sib->gpu)
                    ? (HANDLE)ui_gpu_frame_latency_handle(sib->gpu)
                    : NULL;
                if (sev) {
                    sib_ptrs[n_sib] = sib;
                    sib_ids[n_sib] = sid;
                    sib_idx[n_sib] = n_handles;
                    handles[n_handles++] = sev;
                    n_sib++;
                } else {
                    ui_host_table_end_borrow(&g_shells, sid);
                }
            }
            if (n_sib > 0u && timeout > FRAME_LATENCY_POLL_CAP_MS) {
                timeout = FRAME_LATENCY_POLL_CAP_MS;
            }

            // Avoid Windows' default 15.625 ms timer quantization for sub-16 ms waits without
            // raising the process-wide timer interrupt rate while idle.
            DWORD wait_timeout = timeout;
            bool timer_armed = false;
            DWORD timer_idx = 0u;
            if (timeout < 16u) {
                if (!s->hires_timer && !s->hires_timer_tried) {
                    s->hires_timer_tried = true;
                    s->hires_timer = CreateWaitableTimerExW(
                        NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                        TIMER_MODIFY_STATE | SYNCHRONIZE
                    );
                }
                if (s->hires_timer) {
                    LARGE_INTEGER due;
                    due.QuadPart = -(LONGLONG)timeout * 10000LL;
                    if (SetWaitableTimer(s->hires_timer, &due, 0, NULL, NULL, FALSE)) {
                        timer_idx = n_handles;
                        handles[n_handles++] = s->hires_timer;
                        timer_armed = true;
                        wait_timeout = timeout + 16u;
                    }
                }
            }

            DWORD wr = MsgWaitForMultipleObjectsEx(
                n_handles, n_handles > 0u ? handles : NULL, wait_timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE
            );
            if (timer_armed && wr != WAIT_OBJECT_0 + timer_idx) {
                (void)CancelWaitableTimer(s->hires_timer);
            }
            // Record the consumed semaphore token before pump_win_messages() so any re-entrant
            // live-resize present does not wait twice on the waitable swapchain handle.
            if (frame_ev && wr == WAIT_OBJECT_0 + frame_idx) {
                ui_gpu_note_frame_latency_ready(s->gpu);
                frame_ready_woke = true;
            } else {
                for (uint32_t k = 0u; k < n_sib; k++) {
                    if (wr == WAIT_OBJECT_0 + sib_idx[k]) {
                        ui_gpu_note_frame_latency_ready(sib_ptrs[k]->gpu);
                        // Allow the sibling's next non-blocking poll to emit EV_TICK at native VSync.
                        sib_ptrs[k]->next_tick_ns = 0uLL;
                        break;
                    }
                }
            }
            for (uint32_t k = 0u; k < n_sib; k++) {
                ui_host_table_end_borrow(&g_shells, sib_ids[k]);
            }
        }
        pump_win_messages();
        if (ui_shell_core_is_closing(&s->core)) return 0uLL;
    }

    now = mono_ns();
    if (drive_ticks && (frame_ready_woke || now >= s->next_tick_ns)) {
        (void)push_event_shell(s, (HostEvent){ .kind = EV_TICK, .t_ns = now });
        s->next_tick_ns = now + TICK_NS;
    }
    return drain_inbox(s, ev_buf, ev_cap);
}

uint64_t blood_ui_poll(uint64_t host, uint64_t wait_ms, HostEvent *ev_buf, uint64_t ev_cap) {
    if (tl_win_in_live_cb) return 0uLL;
    return poll_internal(host, wait_ms, ev_buf, ev_cap);
}

// 11. blood_ui_poll_live
uint64_t blood_ui_poll_live(
    uint64_t host, uint64_t wait_ms, HostEvent *ev_buf, uint64_t ev_cap,
    UiLiveEventFn on_live, uint64_t ctx
) {
    if (!ev_buf || ev_cap == 0uLL || tl_win_in_live_cb) return 0uLL;
    bool entered = on_live && win_live_enter(host);

    UiLiveEventFn prev_fn = tl_win_live_fn;
    uint64_t prev_ctx = tl_win_live_ctx;
    tl_win_live_fn = on_live;
    tl_win_live_ctx = ctx;
    uint64_t n = poll_internal(host, wait_ms, ev_buf, ev_cap);
    tl_win_live_fn = prev_fn;
    tl_win_live_ctx = prev_ctx;

    if (!on_live || n == 0uLL) {
        if (entered) (void)win_live_leave(host);
        return n;
    }
    uint64_t dst = 0uLL;
    for (uint64_t i = 0uLL; i < n; i++) {
        HostEvent ev = ev_buf[i];
        if (ev.kind == EV_RESIZE) {
            bool live = false;
            {
                BORROW_SHELL(s, host);
                if (s) {
                    live = true;
                    float rw = (float)ev.a / 16.0f;
                    float rh = (float)ev.b / 16.0f;
                    if (rw < 10.0f) rw = 10.0f;
                    if (rh < 10.0f) rh = 10.0f;
                    if (s->min_w_pt > rw) rw = s->min_w_pt;
                    if (s->min_h_pt > rh) rh = s->min_h_pt;
                    if (rw > 16384.0f) rw = 16384.0f;
                    if (rh > 16384.0f) rh = 16384.0f;
                    uint32_t nw = (uint32_t)lroundf(rw);
                    uint32_t nh = (uint32_t)lroundf(rh);
                    if (nw != s->w_pt || nh != s->h_pt) {
                        s->w_pt = nw;
                        s->h_pt = nh;
                        resize_gpu_for_shell(s);
                    }
                    ev.a = (int32_t)lroundf(rw * 16.0f);
                    ev.b = (int32_t)lroundf(rh * 16.0f);
                }
            }
            if (!live) {
                if (entered) (void)win_live_leave(host);
                return dst;
            }
            bool entered_here = win_live_enter(host);
            tl_win_in_live_cb = true;
            uint64_t handled = on_live(host, &ev, ctx);
            tl_win_in_live_cb = false;
            if (entered_here) (void)win_live_leave(host);
            if (handled != 0uLL) continue;
        }
        ev_buf[dst++] = ev;
    }
    if (entered) (void)win_live_leave(host);
    return dst;
}

uint64_t blood_ui_gpu_fence(uint64_t host, uint64_t token) {
    BORROW_SHELL(s, host);
    return s ? ui_gpu_pending_fence(s->gpu, token) : 0;
}

// Lower `IconRun` entries into centered DirectWrite `TextRun`s reusing per-shell scratch buffers.
// `UI_CAP_ICONS` stays unset because full-color BGRA8 icon atlasing and `blood_ui_evict_icon` are
// not implemented yet; this keeps SF Symbols, file icons, and emoji visible on Windows.
typedef struct WinIconMap {
    const char *name;
    const char *fluent; // Segoe Fluent Icons / Segoe MDL2 Assets UTF-8 (or emoji UTF-8 when !is_pua)
    const char *ascii;  // Standard Unicode fallback when icon font is absent
    bool        is_pua; // True when `fluent` lives in the icon font's PUA (U+E000..U+F8FF)
} WinIconMap;

static const WinIconMap k_win_icon_map[] = {
    { "star",                       "\xEE\x9C\xB4", "\xE2\x98\x86", true },  // E734 FavoriteStar / ☆
    { "star.fill",                  "\xEE\x9C\xB5", "\xE2\x98\x85", true },  // E735 FavoriteStarFill / ★
    { "folder",                     "\xEE\xA2\xB7", "\xE2\x96\xA1", true },  // E8B7 Folder / □
    { "folder.fill",                "\xEE\xA2\xB7", "\xE2\x96\xA0", true },  // E8B7 Folder / ■
    { "doc",                        "\xEE\xA2\xA5", "\xE2\x96\xA1", true },  // E8A5 Document / □
    { "doc.fill",                   "\xEE\xA2\xA5", "\xE2\x96\xA0", true },  // E8A5 Document / ■
    { "doc.text",                   "\xEE\xA2\xA5", "\xE2\x96\xA1", true },  // E8A5 Document / □
    { "doc.on.doc",                 "\xEE\xA3\x88", "\xE2\x96\xA1", true },  // E8C8 Copy / □
    { "arrow.up",                   "\xEE\x9D\x8A", "\xE2\x86\x91", true },  // E74A Up / ↑
    { "arrow.down",                 "\xEE\x9D\x8B", "\xE2\x86\x93", true },  // E74B Down / ↓
    { "arrow.left",                 "\xEE\x9C\xAB", "\xE2\x86\x90", true },  // E72B Back / ←
    { "arrow.right",                "\xEE\x9C\xAA", "\xE2\x86\x92", true },  // E72A Forward / →
    { "arrow.clockwise",            "\xEE\x9C\xAC", "\xE2\x86\xBB", true },  // E72C Refresh / ↻
    { "arrow.counterclockwise",     "\xEE\x9E\xA7", "\xE2\x86\xBA", true },  // E7A7 Undo / ↺
    { "arrow.up.message.fill",      "\xEE\xA2\xBD", "\xE2\x86\x91", true },  // E8BD Message / ↑
    { "arrow.down.circle",          "\xEE\xA2\x96", "\xE2\x86\x93", true },  // E896 Download / ↓
    { "chevron.up",                 "\xEE\x9C\x8E", "\xE2\x96\xB4", true },  // E70E ChevronUp / ▴
    { "chevron.down",               "\xEE\x9C\x8D", "\xE2\x96\xBE", true },  // E70D ChevronDown / ▾
    { "chevron.left",               "\xEE\x9D\xAB", "\xE2\x97\x82", true },  // E76B ChevronLeft / ◂
    { "chevron.right",              "\xEE\x9D\xAC", "\xE2\x96\xB8", true },  // E76C ChevronRight / ▸
    { "chevron.down.square.fill",   "\xEE\x9C\x8D", "\xE2\x96\xBE", true },  // E70D ChevronDown / ▾
    { "chevron.right.square.fill",  "\xEE\x9D\xAC", "\xE2\x96\xB8", true },  // E76C ChevronRight / ▸
    { "plus",                       "\xEE\x9C\x90", "+", true },               // E710 Add / +
    { "plus.circle",                "\xEE\x9C\x90", "+", true },               // E710 Add / +
    { "plus.circle.fill",           "\xEE\x9C\x90", "+", true },               // E710 Add / +
    { "minus",                      "\xEE\x9C\xB8", "-", true },               // E738 Remove / -
    { "minus.circle",               "\xEE\x9C\xB8", "-", true },               // E738 Remove / -
    { "xmark",                      "\xEE\x9C\x91", "\xC3\x97", true },      // E711 Cancel / ×
    { "xmark.circle",               "\xEE\x9C\x91", "\xC3\x97", true },      // E711 Cancel / ×
    { "xmark.circle.fill",          "\xEE\x9C\x91", "\xC3\x97", true },      // E711 Cancel / ×
    { "checkmark",                  "\xEE\x9C\xBE", "\xE2\x9C\x93", true }, // E73E CheckMark / ✓
    { "checkmark.circle",           "\xEE\x9C\xBE", "\xE2\x9C\x93", true }, // E73E CheckMark / ✓
    { "checkmark.circle.fill",      "\xEE\x9C\xBE", "\xE2\x9C\x93", true }, // E73E CheckMark / ✓
    { "magnifyingglass",            "\xEE\x9C\xA1", "?", true },               // E721 Search / ?
    { "gear",                       "\xEE\x9C\x93", "*", true },               // E713 Settings / *
    { "gearshape",                  "\xEE\x9C\x93", "*", true },               // E713 Settings / *
    { "gearshape.fill",             "\xEE\x9C\x93", "*", true },               // E713 Settings / *
    { "trash",                      "\xEE\x9D\x8D", "\xC3\x97", true },      // E74D Delete / ×
    { "trash.fill",                 "\xEE\x9D\x8D", "\xC3\x97", true },      // E74D Delete / ×
    { "pencil",                     "\xEE\x9C\x8F", "/", true },               // E70F Edit / /
    { "square.and.pencil",          "\xEE\x9C\x8F", "/", true },               // E70F Edit / /
    { "paperplane",                 "\xEE\x9C\xA4", "\xE2\x96\xB8", true }, // E724 Send / ▸
    { "paperplane.fill",            "\xEE\x9C\xA4", "\xE2\x96\xB8", true }, // E724 Send / ▸
    { "bell",                       "\xEE\xAA\x8F", "!", true },               // EA8F Ringer / !
    { "bell.fill",                  "\xEE\xAA\x8F", "!", true },               // EA8F Ringer / !
    { "sparkles",                   "\xEE\x9C\xB4", "*", true },               // E734 FavoriteStar / *
    { "bolt",                       "\xEE\xA5\x85", "!", true },               // E945 LightningBolt / !
    { "bolt.fill",                  "\xEE\xA5\x85", "!", true },               // E945 LightningBolt / !
    { "flame",                      "\xF0\x9F\x94\xA5", "*", false },         // emoji fallback / *
    { "flame.fill",                 "\xF0\x9F\x94\xA5", "*", false },         // emoji fallback / *
    { "pin",                        "\xEE\x9C\x98", "\xE2\x80\xA2", true }, // E718 Pin / •
    { "pin.fill",                   "\xEE\xA1\x80", "\xE2\x80\xA2", true }, // E840 Pinned / •
    { "slider.horizontal.3",        "\xEE\xA7\xA9", "=", true },               // E9E9 Equalizer / =
    { "rectangle.split.2x1.fill",   "\xEE\xA2\xA9", "=", true },               // E8A9 ViewAll / =
    { "text.alignleft",             "\xEE\xA3\xA4", "=", true },               // E8E4 AlignLeft / =
    { "message",                    "\xEE\xA2\xBD", "\xE2\x80\xA2", true }, // E8BD Message / •
    { "message.fill",               "\xEE\xA2\xBD", "\xE2\x80\xA2", true }, // E8BD Message / •
    { "bubble.left",                "\xEE\xA2\xBD", "\xE2\x80\xA2", true }, // E8BD Message / •
    { "bubble.left.fill",           "\xEE\xA2\xBD", "\xE2\x80\xA2", true }, // E8BD Message / •
    { "info.circle",                "\xEE\xA5\x86", "i", true },               // E946 Info / i
    { "exclamationmark.triangle",   "\xEE\x9E\xBA", "!", true },               // E7BA Warning / !
    { "play.fill",                  "\xEE\x9D\xA8", "\xE2\x96\xB8", true }, // E768 Play / ▸
    { "pause.fill",                 "\xEE\x9D\xA9", "=", true },               // E769 Pause / =
    { "stop.fill",                  "\xEE\x9C\x9A", "\xE2\x96\xA0", true }, // E71A Stop / ■
    { "ellipsis",                   "\xEE\x9C\x92", "\xE2\x80\xA6", true }, // E712 More / …
    { "line.3.horizontal",          "\xEE\x9C\x80", "=", true },               // E700 GlobalNavButton / =
    { "sidebar.left",               "\xEE\xA2\xA9", "=", true },               // E8A9 ViewAll / =
    { "terminal",                   "\xEE\x9D\x96", ">", true },               // E756 CommandPrompt / >
    { "terminal.fill",              "\xEE\x9D\x96", ">", true },               // E756 CommandPrompt / >
    { "lock",                       "\xEE\x9C\xAE", "\xE2\x80\xA2", true }, // E72E Lock / •
    { "lock.fill",                  "\xEE\x9C\xAE", "\xE2\x80\xA2", true }, // E72E Lock / •
    { "eye",                        "\xEE\xA2\x90", "o", true },               // E890 View / o
    { "eye.slash",                  "\xEE\xB4\x9A", "-", true },               // ED1A Hide / -
    { "link",                       "\xEE\x9C\x9B", "#", true },               // E71B Link / #
    { "globe",                      "\xEE\x9D\xB4", "o", true },               // E774 Globe / o
    { "clock",                      "\xEE\xA0\xA3", "o", true },               // E823 Recent / o
    { "calendar",                   "\xEE\x9E\x87", "#", true },               // E787 Calendar / #
    { "person",                     "\xEE\x9D\xBB", "o", true },               // E77B Contact / o
    { "person.fill",                "\xEE\x9D\xBB", "o", true },               // E77B Contact / o
    { "house",                      "\xEE\xA0\x8F", "^", true },               // E80F Home / ^
    { "house.fill",                 "\xEE\xA0\x8F", "^", true },               // E80F Home / ^
    { "square.and.arrow.up",        "\xEE\x9C\xAD", "^", true },               // E72D Share / ^
    { "tray",                       "\xEE\xA3\xB1", "=", true },               // E8F1 Library / =
    { "arrow.triangle.2.circlepath",              "\xEE\xA2\x95", "\xE2\x86\xBB", true }, // E895 Sync / ↻
    { "arrow.up.and.down",                        "\xEE\xA3\x8B", "\xE2\x86\x95", true }, // E8CB Sort / ↕
    { "arrow.up.right.square",                    "\xEE\xA2\xA7", "\xE2\x86\x97", true }, // E8A7 OpenInNewWindow / ↗
    { "arrow.uturn.backward",                     "\xEE\x9E\xA7", "\xE2\x86\xA9", true }, // E7A7 Undo / ↩
    { "arrow.uturn.backward.square",              "\xEE\xA5\x84", "\xE2\x86\xA9", true }, // E944 ReturnToWindow / ↩
    { "return",                                   "\xEE\x9D\x91", "\xE2\x86\xB5", true }, // E751 ReturnKey / ↵
    { "return.left",                              "\xEE\x9D\x91", "\xE2\x86\xB5", true }, // E751 ReturnKey / ↵
    { "square.and.arrow.down",                    "\xEE\xA2\x96", "\xE2\x86\x93", true }, // E896 Download / ↓
    { "tray.and.arrow.down",                      "\xEE\xA2\x96", "\xE2\x86\x93", true }, // E896 Download / ↓
    { "antenna.radiowaves.left.and.right",        "\xEE\xA2\x8A", "*",            true }, // E88A WifiHotspot / *
    { "mic",                                      "\xEE\x9C\xA0", "o",            true }, // E720 Microphone / o
    { "mic.fill",                                 "\xEE\xB1\xB1", "o",            true }, // EC71 MicOn / o
    { "mic.slash",                                "\xEF\x9E\x81", "/",            true }, // F781 MicOff2 / /
    { "speaker.slash",                            "\xEE\x9D\x8F", "x",            true }, // E74F Mute / x
    { "speaker.wave.2",                           "\xEE\xA6\x94", ")",            true }, // E994 Volume2 / )
    { "waveform",                                 "\xEE\xA4\xBE", "~",            true }, // E93E Streaming / ~
    { "waveform.badge.mic",                       "\xEF\x84\xAE", "~",            true }, // F12E MicrophoneListening / ~
    { "waveform.badge.plus",                      "\xEE\xA3\x96", "+",            true }, // E8D6 Audio / +
    { "waveform.circle",                          "\xEE\xA4\xBE", "~",            true }, // E93E Streaming / ~
    { "waveform.path.ecg",                        "\xEE\xA7\x99", "~",            true }, // E9D9 Diagnostic / ~
    { "play.circle",                              "\xEE\x9D\xA8", "\xE2\x96\xB8", true }, // E768 Play / ▸
    { "pause.circle",                             "\xEF\x8B\x99", "=",            true }, // F2D9 CirclePause (Fluent) / =
    { "stop.circle",                              "\xEE\xB8\x9B", "\xE2\x96\xA0", true }, // EE1B RecordStop (Fluent) / ■
    { "stop.circle.fill",                         "\xEE\xB8\x9B", "\xE2\x96\xA0", true }, // EE1B RecordStop (Fluent) / ■
    { "record.circle",                            "\xEE\x9F\x88", "\xE2\x97\x8F", true }, // E7C8 Record / ●
    { "recordingtape",                            "\xEE\xA5\xAA", "o",            true }, // E96A StorageTape / o
    { "video",                                    "\xEE\x9C\x94", "\xE2\x96\xB8", true }, // E714 Video / ▸
    { "video.fill",                               "\xEE\xA8\x8C", "\xE2\x96\xB8", true }, // EA0C VideoSolid / ▸
    { "camera",                                   "\xEE\x9C\xA2", "\xE2\x96\xA1", true }, // E722 Camera / □
    { "camera.viewfinder",                        "\xEE\x9C\xA2", "\xE2\x96\xA1", true }, // E722 Camera / □
    { "crop",                                     "\xEE\x9E\xA8", "#",            true }, // E7A8 Crop / #
    { "photo",                                    "\xEE\xAE\x9F", "\xE2\x96\xA1", true }, // EB9F Photo2 / □
    { "viewfinder",                               "\xEF\x86\xA2", "\xE2\x96\xA1", true }, // F1A2 FullView (Fluent) / □
    { "text.viewfinder",                          "\xEF\x9A\x83", "A",            true }, // F683 TextSelect (Fluent) / A
    { "rectangle.dashed",                         "\xEE\xBC\xA0", "\xE2\x96\xA1", true }, // EF20 Marquee / □
    { "app.dashed",                               "\xEE\xBC\xA0", "\xE2\x96\xA1", true }, // EF20 Marquee / □
    { "display",                                  "\xEE\x9F\xB4", "\xE2\x96\xA1", true }, // E7F4 TVMonitor / □
    { "macwindow",                                "\xEE\x9C\xB7", "\xE2\x96\xA1", true }, // E737 Favicon / □
    { "menubar.rectangle",                        "\xEE\xB5\xAE", "=",            true }, // ED6E Snaptop (Fluent) / =
    { "rectangle.bottomthird.inset.filled",       "\xEE\xA4\x8E", "_",            true }, // E90E DockBottom / _
    { "rectangle.stack.badge.minus",              "\xEE\xA3\xA6", "-",            true }, // E8E6 ClearSelection / -
    { "capslock",                                 "\xEE\x9D\x92", "\xE2\x87\xAA", true }, // E752 UpArrowShiftKey / ⇪
    { "command",                                  "\xEE\xB6\xA7", "^",            true }, // EDA7 KeyboardShortcut / ^
    { "computermouse",                            "\xEE\xA5\xA2", "o",            true }, // E962 Mouse / o
    { "hand.raised",                              "\xEF\x89\xB1", "*",            true }, // F271 PointerHand / *
    { "hand.tap",                                 "\xEE\xA0\x95", "*",            true }, // E815 Touch / *
    { "keyboard",                                 "\xEE\x9D\xA5", "#",            true }, // E765 KeyboardClassic / #
    { "memorychip",                               "\xEE\xBA\xA1", "#",            true }, // EEA1 CPU (Fluent) / #
    { "circle.lefthalf.filled",                   "\xEE\x9E\xA1", "\xE2\x97\x90", true }, // E7A1 Contrast (Fluent) / ◐
    { "paintpalette",                             "\xEE\x9E\x90", "*",            true }, // E790 Color / *
    { "sun.max",                                  "\xEE\x9C\x86", "\xE2\x98\x80", true }, // E706 Brightness / ☀
    { "pencil.and.outline",                       "\xEE\xA4\xA9", "/",            true }, // E929 Handwriting / /
    { "pencil.tip",                               "\xEE\xB5\xA3", "/",            true }, // ED63 Pencil / /
    { "pencil.tip.crop.circle",                   "\xEE\xB7\x86", "/",            true }, // EDC6 PenWorkspace / /
    { "signature",                                "\xEE\xBC\xBF", "~",            true }, // EF3F SignatureCapture / ~
    { "book.closed",                              "\xEE\xA0\xAD", "\xE2\x96\xA1", true }, // E82D Dictionary / □
    { "text.book.closed",                         "\xEE\xA0\xAD", "\xE2\x96\xA1", true }, // E82D Dictionary / □
    { "captions.bubble",                          "\xEE\xB4\x9E", "=",            true }, // ED1E Subtitles / =
    { "chevron.left.forwardslash.chevron.right",  "\xEE\xA5\x83", "<>",           true }, // E943 Code / <>
    { "clipboard",                                "\xEF\x83\xA3", "\xE2\x96\xA1", true }, // F0E3 ClipboardList / □
    { "doc.on.clipboard",                         "\xEE\x9D\xBF", "\xE2\x96\xA1", true }, // E77F Paste / □
    { "list.bullet",                              "\xEE\xA3\xBD", "=",            true }, // E8FD BulletedList / =
    { "number",                                   "#",            "#",            false }, // ASCII # (no standalone PUA glyph)
    { "quote.bubble",                             "\xEE\xA4\x8A", "\"",           true }, // E90A Comment / "
    { "text.append",                              "\xEE\xB3\x88", "+",            true }, // ECC8 AddTo / +
    { "text.badge.checkmark",                     "\xEE\xA7\x95", "\xE2\x9C\x93", true }, // E9D5 CheckList / ✓
    { "text.badge.minus",                         "\xEE\xB3\x89", "-",            true }, // ECC9 RemoveFrom / -
    { "text.cursor",                              "\xEE\xA4\xB3", "I",            true }, // E933 IBeam / I
    { "text.quote",                               "\xEE\xA6\xB2", "\"",           true }, // E9B2 LeftDoubleQuote / "
    { "chart.bar",                                "\xEE\xA7\x92", "#",            true }, // E9D2 AreaChart / #
    { "clock.arrow.circlepath",                   "\xEE\xA0\x9C", "\xE2\x86\xBA", true }, // E81C History / ↺
    { "exclamationmark.triangle.fill",            "\xEE\xA0\x94", "!",            true }, // E814 IncidentTriangle / !
    { "flask",                                    "\xEF\x86\x96", "*",            true }, // F196 Beaker (Fluent) / *
    { "person.2.slash",                           "\xEE\xA3\xB8", "x",            true }, // E8F8 BlockContact / x
    { "person.2.wave.2",                          "\xEE\x9C\x96", "o",            true }, // E716 People / o
    { "timer",                                    "\xEE\xA4\x96", "o",            true }, // E916 Stopwatch / o
    { "arrow.down.to.line",                       "\xEE\xA2\x96", "\xE2\x86\x93", true }, // E896 Download / down arrow
    { "arrow.up.to.line",                         "\xEE\xA2\x98", "\xE2\x86\x91", true }, // E898 Upload / up arrow
    { "arrow.left.to.line",                       "\xEE\xA9\x92", "\xE2\x86\x90", true }, // EA52 ImportMirrored / left arrow
    { "arrow.right.to.line",                      "\xEE\xA2\xB5", "\xE2\x86\x92", true }, // E8B5 Import / right arrow
    { "arrow.left.and.right",                     "\xEE\xA2\xAB", "\xE2\x86\x94", true }, // E8AB Switch / left-right arrow
    { "arrow.up.left.and.arrow.down.right",       "\xEE\x9D\x80", "\xE2\xA4\xA2", true }, // E740 FullScreen / expand
    { "equal.square",                             "\xEE\xA5\x8E", "=",            true }, // E94E CalculatorEqualTo / =
    { "info.circle.fill",                         "\xEF\x85\xA7", "i",            true }, // F167 InfoSolid (Fluent) / i
    { "macwindow.badge.plus",                     "\xEE\xA2\xA7", "+",            true }, // E8A7 OpenInNewWindow / +
    { "plus.square.on.square",                    "\xEE\xB3\x88", "+",            true }, // ECC8 AddTo / +
    { "plus.rectangle.on.rectangle",              "\xEE\xB3\x88", "+",            true }, // ECC8 AddTo / +
    { "power",                                    "\xEE\x9F\xA8", "o",            true }, // E7E8 PowerButton / o
    { "rectangle.split.1x2",                      "\xEE\xA4\x8E", "=",            true }, // E90E DockBottom / =
    { "square.split.1x2",                         "\xEE\xA4\x8E", "=",            true }, // E90E DockBottom / =
    { "rectangle.split.2x1",                      "\xEF\x95\xBC", "|",            true }, // F57C SplitVertical (Fluent) / |
    { "square.split.2x1",                         "\xEF\x95\xBC", "|",            true }, // F57C SplitVertical (Fluent) / |
    { "rectangle.stack",                          "\xEE\x9F\x84", "\xE2\x96\xA1", true }, // E7C4 TaskView / square
    { "textformat",                               "\xEE\xA3\x92", "A",            true }, // E8D2 Font / A
    { "textformat.size",                          "\xEE\xA3\xA9", "A",            true }, // E8E9 FontSize / A
    { "textformat.size.larger",                   "\xEE\xA3\xA8", "A",            true }, // E8E8 FontIncrease / A
    { "textformat.size.smaller",                  "\xEE\xA3\xA7", "A",            true }, // E8E7 FontDecrease / A
    { "xmark.square",                             "\xEE\x9C\x91", "\xC3\x97",     true }, // E711 Cancel / x
    { "xmark.rectangle",                          "\xEE\xA8\xB9", "\xC3\x97",     true }, // EA39 ErrorBadge / x
};

static void *win_ensure_buf(void *ptr, size_t *cap, size_t need, size_t elem_size) {
    if (need <= *cap) return ptr;
    if (need > SIZE_MAX / elem_size) return NULL;
    size_t next = *cap ? *cap : 16u;
    while (next < need) {
        if (next > SIZE_MAX / 2u) { next = need; break; }
        next *= 2u;
    }
    if (next > SIZE_MAX / elem_size) next = need;
    void *grown = realloc(ptr, next * elem_size);
    if (!grown) return NULL;
    *cap = next;
    return grown;
}

static bool win_icon_is_folder(const uint8_t *name, uint32_t len) {
    if (len == 6u && memcmp(name, "folder", 6u) == 0) return true;
    return len > 0u && (name[len - 1u] == '/' || name[len - 1u] == '\\');
}

static bool win_utf8_valid(const uint8_t *s, size_t len) {
    return ui_utf8_clamp(s, len, len) == len;
}

static bool win_is_ascii_keycap(const uint8_t *s, size_t len) {
    if (!s || len < 4u) return false;
    bool base = (s[0] == '#' || s[0] == '*' || (s[0] >= '0' && s[0] <= '9'));
    if (!base) return false;
    if (len == 4u) return s[1] == 0xE2u && s[2] == 0x83u && s[3] == 0xA3u; // [0-9#*] + U+20E3
    if (len == 7u) return s[1] == 0xEFu && s[2] == 0xB8u && s[3] == 0x8Fu
                       && s[4] == 0xE2u && s[5] == 0x83u && s[6] == 0xA3u; // [0-9#*] + VS16 + U+20E3
    return false;
}

static bool win_caller_run_valid(const TextRun *tr, const uint8_t *text_bytes, uint64_t text_len, uint32_t orig_cn) {
    if (tr->size_milli == 0u || tr->rgba[3] == 0u) return false;
    if (!isfinite(tr->rect[0]) || !isfinite(tr->rect[1]) || !isfinite(tr->rect[2]) || !isfinite(tr->rect[3])) return false;
    if (!(tr->rect[2] > 1.0f) || !(tr->rect[3] > 1.0f)) return false;
    if (tr->byte_len == 0u || !text_bytes || (uint64_t)tr->byte_off + (uint64_t)tr->byte_len > text_len) return false;
    if ((tr->align & UI_RUN_CLIP_INDEX) != 0u) {
        uint32_t ref_ix = 0u;
        memcpy(&ref_ix, &tr->clip, sizeof(ref_ix));
        bool banded = (tr->align & UI_RUN_BANDED) != 0u;
        if (!(banded && ref_ix == UI_NO_CLIP) && ref_ix >= orig_cn) return false;
    }
    return true;
}

static uint32_t win_decode_pua_utf8(const char *s) {
    const uint8_t *b = (const uint8_t *)s;
    if (!b || (b[0] & 0xF0u) != 0xE0u || (b[1] & 0xC0u) != 0x80u || (b[2] & 0xC0u) != 0x80u) return 0u;
    return ((uint32_t)(b[0] & 0x0Fu) << 12) | ((uint32_t)(b[1] & 0x3Fu) << 6) | (uint32_t)(b[2] & 0x3Fu);
}

static const char *win_lookup_symbol(const uint8_t *name, uint32_t len, const UiText *txt, bool has_icon_face, uint8_t *out_face) {
    size_t n = sizeof(k_win_icon_map) / sizeof(k_win_icon_map[0]);
    for (size_t i = 0u; i < n; i++) {
        size_t kl = strlen(k_win_icon_map[i].name);
        if (kl == (size_t)len && memcmp(k_win_icon_map[i].name, name, kl) == 0) {
            if (has_icon_face && k_win_icon_map[i].is_pua) {
                // Guard Fluent-only PUA codepoints when falling back to Segoe MDL2 Assets
                // (Windows 10) or an older SegoeIcons.ttf so missing glyphs never draw tofu.
                uint32_t cp = win_decode_pua_utf8(k_win_icon_map[i].fluent);
                if (cp != 0u && ui_text_has_icon_glyph(txt, cp)) {
                    *out_face = (uint8_t)UI_FACE_ICON;
                    return k_win_icon_map[i].fluent;
                }
            }
            *out_face = 0u;
            return (!k_win_icon_map[i].is_pua) ? k_win_icon_map[i].fluent : k_win_icon_map[i].ascii;
        }
    }
    *out_face = 0u;
    return "\xE2\x80\xA2"; // • neutral fallback for unmapped SF Symbols
}

static uint16_t win_pack_size_milli(float pt) {
    if (!(pt >= 1.0f)) pt = 1.0f;
    if (pt > 1023.984375f) pt = 1023.984375f;
    long sm = lroundf(pt * 64.0f);
    if (sm < 1L) sm = 1L;
    if (sm > (long)UINT16_MAX) sm = (long)UINT16_MAX;
    return (uint16_t)sm;
}

typedef struct WinOobFilter {
    QuadInst   *quads;
    TriInst    *tris;
    ImageInst  *images;
    StrokeInst *strokes;
} WinOobFilter;

static void win_oob_filter_free(WinOobFilter *f) {
    free(f->quads);
    free(f->tris);
    free(f->images);
    free(f->strokes);
}

// Only called when synthesized banded-icon clips expanded `eff_cn` past `orig_cn`.
// Zero copies on valid frames; on malformed frames with OOB clip indices in [orig_cn, eff_cn),
// drops the OOB entries into temporary buffers (or returns false on OOM to drop synthesized clips).
static bool win_filter_oob_caller_clips(
    uint32_t orig_cn,
    const QuadInst **quads, uint32_t *qn,
    const TriInst **tris, uint32_t *tn,
    const ImageInst **images, uint32_t *in_n,
    const StrokeInst **strokes, uint32_t *sn,
    WinOobFilter *owned
) {
    if (*quads && *qn > 0u) {
        uint32_t keep = 0u;
        for (uint32_t i = 0u; i < *qn; i++) if (inst_clip_ok((*quads)[i].flags, orig_cn)) keep++;
        if (keep < *qn) {
            if (keep > 0u) {
                owned->quads = (QuadInst *)malloc((size_t)keep * sizeof(QuadInst));
                if (!owned->quads) return false;
                uint32_t w = 0u;
                for (uint32_t i = 0u; i < *qn; i++) if (inst_clip_ok((*quads)[i].flags, orig_cn)) owned->quads[w++] = (*quads)[i];
                *quads = owned->quads;
            }
            *qn = keep;
        }
    }
    if (*tris && *tn > 0u) {
        uint32_t keep = 0u;
        for (uint32_t i = 0u; i < *tn; i++) if (clip_ok((*tris)[i].meta[0], orig_cn)) keep++;
        if (keep < *tn) {
            if (keep > 0u) {
                owned->tris = (TriInst *)malloc((size_t)keep * sizeof(TriInst));
                if (!owned->tris) return false;
                uint32_t w = 0u;
                for (uint32_t i = 0u; i < *tn; i++) if (clip_ok((*tris)[i].meta[0], orig_cn)) owned->tris[w++] = (*tris)[i];
                *tris = owned->tris;
            }
            *tn = keep;
        }
    }
    if (*images && *in_n > 0u) {
        uint32_t keep = 0u;
        for (uint32_t i = 0u; i < *in_n; i++) if (inst_clip_ok((*images)[i].flags, orig_cn)) keep++;
        if (keep < *in_n) {
            if (keep > 0u) {
                owned->images = (ImageInst *)malloc((size_t)keep * sizeof(ImageInst));
                if (!owned->images) return false;
                uint32_t w = 0u;
                for (uint32_t i = 0u; i < *in_n; i++) if (inst_clip_ok((*images)[i].flags, orig_cn)) owned->images[w++] = (*images)[i];
                *images = owned->images;
            }
            *in_n = keep;
        }
    }
    if (*strokes && *sn > 0u) {
        uint32_t keep = 0u;
        for (uint32_t i = 0u; i < *sn; i++) if (clip_ok((*strokes)[i].meta[0], orig_cn)) keep++;
        if (keep < *sn) {
            if (keep > 0u) {
                owned->strokes = (StrokeInst *)malloc((size_t)keep * sizeof(StrokeInst));
                if (!owned->strokes) return false;
                uint32_t w = 0u;
                for (uint32_t i = 0u; i < *sn; i++) if (clip_ok((*strokes)[i].meta[0], orig_cn)) owned->strokes[w++] = (*strokes)[i];
                *strokes = owned->strokes;
            }
            *sn = keep;
        }
    }
    return true;
}

static void win_lower_icons(
    WinShell *s,
    const IconRun *icons, uint64_t icon_count,
    const TextRun *runs, uint32_t rn,
    const uint8_t *text_bytes, uint64_t text_len,
    const ClipRect *clips, uint32_t cn,
    const QuadInst **eff_quads, uint32_t *eff_qn,
    const TriInst **eff_tris, uint32_t *eff_tn,
    const ImageInst **eff_images, uint32_t *eff_in,
    const StrokeInst **eff_strokes, uint32_t *eff_sn,
    const TextRun **eff_runs, uint32_t *eff_rn,
    const uint8_t **eff_text, uint64_t *eff_tlen,
    const ClipRect **eff_clips, uint32_t *eff_cn,
    uint32_t *out_ic_prefix,
    WinOobFilter *oob_owned
) {
    if (!s || !icons || icon_count == 0uLL) return;
    if (!text_bytes && text_len > 0uLL) text_len = 0uLL;
    if (text_len > (uint64_t)SIZE_MAX) return;
    uint32_t in_n = (uint32_t)(icon_count < (uint64_t)UINT32_MAX ? icon_count : (uint64_t)UINT32_MAX);
    const UiText *txt = ui_gpu_text(s->gpu);
    bool has_icon_face = ui_text_has_icon_face(txt);
    bool copied_text = false;
    bool copied_clips = false;
    uint32_t ic_out = 0u;
    size_t out_tlen = (size_t)text_len;
    uint32_t orig_cn = (clips && cn > 0u) ? (cn < UI_CLIP_CAP ? cn : UI_CLIP_CAP) : 0u;
    uint32_t out_cn = orig_cn;
    uint32_t caller_rn = (runs && rn > 0u) ? rn : 0u;
    uint32_t caller_res = 0u;
    for (uint32_t i = 0u; i < caller_rn && caller_res < UI_CLIP_CAP; i++) {
        if (win_caller_run_valid(&runs[i], text_bytes, text_len, orig_cn)) caller_res++;
    }

    for (uint32_t i = 0u; i < in_n; i++) {
        // Stop once even a single 0-clip lowered icon would displace a valid caller TextRun.
        if ((uint64_t)out_cn + (uint64_t)ic_out + (uint64_t)caller_res + 1uLL > (uint64_t)UI_CLIP_CAP) break;
        const IconRun *ic = &icons[i];
        uint8_t base_kind = ic->kind & UI_ICON_KIND_MASK;
        if (base_kind == UI_ICON_PREWARM || ic->rgba[3] == 0u) continue;
        if (ic->byte_len == 0u || !text_bytes || (uint64_t)ic->byte_off + (uint64_t)ic->byte_len > text_len) continue;
        if (!isfinite(ic->rect[0]) || !isfinite(ic->rect[1]) ||
            !isfinite(ic->rect[2]) || !isfinite(ic->rect[3])) continue;
        if (!(ic->rect[2] > 1.0f) || !(ic->rect[3] > 1.0f)) continue;

        TextRun tr;
        memset(&tr, 0, sizeof(tr));
        tr.rect = ic->rect;
        tr.align = 1u | UI_RUN_TRIM_CAP | (((ic->kind & UI_ICON_OVERLAY) != 0u) ? UI_RUN_OVERLAY : 0u);

        // Validate clip and draw band without committing out_cn until all allocations succeed.
        bool clip_indexed = (ic->kind & UI_ICON_CLIP_INDEX) != 0u;
        uint32_t band = ui_icon_band(ic);
        bool need_synth_clip = false;
        uint32_t reuse_synth_slot = UI_NO_CLIP;
        if (clip_indexed) {
            uint32_t ref_ix = 0u;
            memcpy(&ref_ix, &ic->clip, sizeof(ref_ix));
            // Reject every indexed icon with ref_ix >= orig_cn (including UI_NO_CLIP).
            if (ref_ix >= orig_cn) continue;
            tr.align |= (uint8_t)(UI_RUN_CLIP_INDEX | (band != 0u ? UI_RUN_BANDED : 0u));
            memcpy(&tr.clip, &ref_ix, sizeof(ref_ix));
            memcpy((uint8_t *)&tr.clip + sizeof(uint32_t), &band, sizeof(band));
        } else {
            bool has_clip = (ic->clip[0] != 0.0f || ic->clip[1] != 0.0f ||
                             ic->clip[2] != 0.0f || ic->clip[3] != 0.0f);
            if (has_clip) {
                if (!isfinite(ic->clip[0]) || !isfinite(ic->clip[1]) ||
                    !isfinite(ic->clip[2]) || !isfinite(ic->clip[3]) ||
                    !(ic->clip[2] > 0.0f) || !(ic->clip[3] > 0.0f)) continue;
            }
            if (band != 0u) {
                if (has_clip) {
                    if (copied_clips && out_cn > orig_cn) {
                        uint32_t scan_lo = (out_cn - orig_cn > 64u) ? (out_cn - 64u) : orig_cn;
                        for (uint32_t k = out_cn; k > scan_lo; k--) {
                            uint32_t idx = k - 1u;
                            if (s->icon_clips[idx].rect[0] == ic->clip[0] && s->icon_clips[idx].rect[1] == ic->clip[1] &&
                                s->icon_clips[idx].rect[2] == ic->clip[2] && s->icon_clips[idx].rect[3] == ic->clip[3]) {
                                reuse_synth_slot = idx;
                                break;
                            }
                        }
                    }
                    if (reuse_synth_slot != UI_NO_CLIP) {
                        tr.align |= (uint8_t)(UI_RUN_CLIP_INDEX | UI_RUN_BANDED);
                        memcpy(&tr.clip, &reuse_synth_slot, sizeof(reuse_synth_slot));
                        memcpy((uint8_t *)&tr.clip + sizeof(uint32_t), &band, sizeof(band));
                    } else {
                        need_synth_clip = true;
                    }
                } else {
                    uint32_t none = UI_NO_CLIP;
                    tr.align |= (uint8_t)(UI_RUN_CLIP_INDEX | UI_RUN_BANDED);
                    memcpy(&tr.clip, &none, sizeof(none));
                    memcpy((uint8_t *)&tr.clip + sizeof(uint32_t), &band, sizeof(band));
                }
            } else {
                tr.clip = ic->clip;
            }
        }

        if ((uint64_t)out_cn + (uint64_t)ic_out + (uint64_t)caller_res + (need_synth_clip ? 2uLL : 1uLL) > (uint64_t)UI_CLIP_CAP) {
            continue;
        }

        // Native-tinted file/emoji/multicolor icons encode rgb=(0,0,0) with alpha; use theme ink.
        memcpy(tr.rgba, ic->rgba, 4u);
        bool native_tint = (base_kind == UI_ICON_FILE || base_kind == UI_ICON_EMOJI ||
                            (ic->weight & UI_ICON_MULTICOLOR) != 0u);
        if (native_tint && tr.rgba[0] == 0u && tr.rgba[1] == 0u && tr.rgba[2] == 0u) {
            uint8_t ink = s->theme_light ? 28u : 235u;
            tr.rgba[0] = ink; tr.rgba[1] = ink; tr.rgba[2] = ink;
        }

        const uint8_t *name = text_bytes + ic->byte_off;
        const char *glyph = NULL;
        uint8_t face = 0u;
        bool passthrough = (base_kind == UI_ICON_EMOJI)
                        || (base_kind == UI_ICON_SYMBOL && ((name[0] & 0x80u) != 0u || win_is_ascii_keycap(name, ic->byte_len)));
        if (passthrough) {
            if (!win_utf8_valid(name, ic->byte_len)) continue;
            tr.byte_off = ic->byte_off;
            tr.byte_len = ic->byte_len;
        } else if (base_kind == UI_ICON_FILE) {
            bool is_dir = win_icon_is_folder(name, ic->byte_len);
            if (has_icon_face) {
                face = (uint8_t)UI_FACE_ICON;
                glyph = is_dir ? "\xEE\xA2\xB7" : "\xEE\xA2\xA5";
            } else {
                glyph = is_dir ? "\xE2\x96\xA0" : "\xE2\x96\xA1";
            }
        } else {
            glyph = win_lookup_symbol(name, ic->byte_len, txt, has_icon_face, &face);
        }
        tr.face = face;

        // File and emoji icons ignore size_milli (matching macOS). Symbol icons clamp explicit
        // size_milli to 0.95*side, and face==0 glyphs are fitted against actual shaped advance
        // (scale=0.0f reuses t->scale's cache) so wide emoji/VS16/ZWJ never ellipsize while
        // narrow text/VS15 symbols keep their full size.
        float side = fminf(ic->rect[2], ic->rect[3]);
        float pt;
        if (base_kind == UI_ICON_SYMBOL && ic->size_milli != 0u) {
            float cap_pt = fmaxf(side * 0.95f, 1.0f);
            float req_pt = (float)ic->size_milli / 64.0f;
            pt = req_pt < cap_pt ? req_pt : cap_pt;
        } else {
            pt = side * ((base_kind == UI_ICON_EMOJI) ? 0.65f : 0.8f);
        }
        if (face == 0u && side > 1.0f) {
            const uint8_t *gb = glyph ? (const uint8_t *)glyph : name;
            uint64_t gl_m = glyph ? (uint64_t)strlen(glyph) : (uint64_t)ic->byte_len;
            float fit_pt = pt < 1.0f ? 1.0f : (pt > 1023.984375f ? 1023.984375f : pt);
            float adv = ui_text_measure(ui_gpu_text(s->gpu), 0.0f, gb, gl_m, fit_pt, 0u, NULL, 0u);
            if (isfinite(adv) && adv > side) pt = fit_pt * (side * 0.96f) / adv;
        }
        tr.size_milli = win_pack_size_milli(pt);

        size_t gl = glyph ? strlen(glyph) : 0u;
        if (ic_out == UINT32_MAX || (gl > 0u && out_tlen > (size_t)UINT32_MAX - gl)) break;

        TextRun *nr = (TextRun *)win_ensure_buf(s->icon_runs, &s->icon_runs_cap, (size_t)ic_out + 1u, sizeof(TextRun));
        if (!nr) break;
        s->icon_runs = nr;

        if (gl > 0u) {
            uint8_t *nt = (uint8_t *)win_ensure_buf(s->icon_text, &s->icon_text_cap, out_tlen + gl, 1u);
            if (!nt) break;
            s->icon_text = nt;
        }

        if (need_synth_clip) {
            ClipRect *nc = (ClipRect *)win_ensure_buf(s->icon_clips, &s->icon_clips_cap, (size_t)out_cn + 1u, sizeof(ClipRect));
            if (!nc) break;
            s->icon_clips = nc;
            if (!copied_clips) {
                if (clips && orig_cn > 0u) memcpy(s->icon_clips, clips, (size_t)orig_cn * sizeof(ClipRect));
                copied_clips = true;
            }
            uint32_t slot = out_cn++;
            s->icon_clips[slot] = (ClipRect){ .rect = ic->clip, .radii = { 0.0f, 0.0f, 0.0f, 0.0f } };
            tr.align |= (uint8_t)(UI_RUN_CLIP_INDEX | UI_RUN_BANDED);
            memcpy(&tr.clip, &slot, sizeof(slot));
            memcpy((uint8_t *)&tr.clip + sizeof(uint32_t), &band, sizeof(band));
        }

        if (gl > 0u) {
            if (!copied_text) {
                if (text_bytes && text_len > 0uLL) memcpy(s->icon_text, text_bytes, (size_t)text_len);
                copied_text = true;
            }
            memcpy(s->icon_text + out_tlen, glyph, gl);
            tr.byte_off = (uint32_t)out_tlen;
            tr.byte_len = (uint32_t)gl;
            out_tlen += gl;
        }
        s->icon_runs[ic_out++] = tr;
    }

    if (ic_out == 0u) return;
    uint32_t lowered_count = ic_out;

    // Place lowered icon runs ahead of caller TextRuns (RANK_ICON < RANK_GLYPH) while validating
    // caller runs against the original text_len and orig_cn so OOB runs cannot alias appended data.
    if (caller_rn > UINT32_MAX - ic_out) return;
    if (caller_rn > 0u) {
        TextRun *nr = (TextRun *)win_ensure_buf(s->icon_runs, &s->icon_runs_cap, (size_t)ic_out + (size_t)caller_rn, sizeof(TextRun));
        if (!nr) return;
        s->icon_runs = nr;
        for (uint32_t i = 0u; i < caller_rn; i++) {
            if (!win_caller_run_valid(&runs[i], text_bytes, text_len, orig_cn)) continue;
            TextRun tr = runs[i];
            tr.face = (uint8_t)ui_win_sanitize_caller_face(tr.face);
            s->icon_runs[ic_out++] = tr;
        }
    }

    *eff_runs = s->icon_runs;
    *eff_rn = ic_out;
    if (out_ic_prefix) *out_ic_prefix = lowered_count;
    if (copied_text) {
        *eff_text = s->icon_text;
        *eff_tlen = (uint64_t)out_tlen;
    }
    if (copied_clips && out_cn > orig_cn) {
        const QuadInst *fq = *eff_quads; uint32_t fqn = *eff_qn;
        const TriInst *ft = *eff_tris; uint32_t ftn = *eff_tn;
        const ImageInst *fi = *eff_images; uint32_t fin = *eff_in;
        const StrokeInst *fs = *eff_strokes; uint32_t fsn = *eff_sn;
        if (win_filter_oob_caller_clips(orig_cn, &fq, &fqn, &ft, &ftn, &fi, &fin, &fs, &fsn, oob_owned)) {
            *eff_quads = fq; *eff_qn = fqn;
            *eff_tris = ft; *eff_tn = ftn;
            *eff_images = fi; *eff_in = fin;
            *eff_strokes = fs; *eff_sn = fsn;
            *eff_clips = s->icon_clips;
            *eff_cn = out_cn;
        } else {
            win_oob_filter_free(oob_owned);
            memset(oob_owned, 0, sizeof(*oob_owned));
        }
    }
}

static void win_stamp_caption_buttons(
    const WinShell *s, WinCaptionFrame *cf,
    uint32_t *out_extra_q, uint32_t *out_extra_r, size_t *out_extra_t
) {
    *out_extra_q = 0u;
    *out_extra_r = 0u;
    *out_extra_t = 0u;
    if (!s || !cf || !s->gpu || s->w_pt == 0u || s->h_pt == 0u) return;

    const UiText *txt = ui_gpu_text(s->gpu);
    bool has_icon_face = ui_text_has_icon_face(txt);
    bool zoomed = (s->hwnd != NULL && IsZoomed(s->hwnd) != FALSE);
    bool active = s->win_active || s->pending_activate;
    bool light = s->wants_glass ? !s->glass_dark : s->theme_light;
    float ww = (float)s->w_pt;

    static const int k_hts[3] = { HTMINBUTTON, HTMAXBUTTON, HTCLOSE };
    const uint32_t cps[3] = { 0xE921u, zoomed ? 0xE923u : 0xE922u, 0xE8BBu };
    // Segoe Fluent Icons: E921 ChromeMinimize, E922 ChromeMaximize, E923 ChromeRestore, E8BB ChromeClose.
    const char *fluent[3] = {
        "\xEE\xA4\xA1",
        zoomed ? "\xEE\xA4\xA3" : "\xEE\xA4\xA2",
        "\xEE\xA2\xBB",
    };
    // Fallback glyphs when no icon font is installed: U+2212 minus, U+25A1/U+25A3 square, U+00D7 multiply.
    const char *fallback[3] = {
        "\xE2\x88\x92",
        zoomed ? "\xE2\x96\xA3" : "\xE2\x96\xA1",
        "\xC3\x97",
    };

    uint32_t eq = 0u;
    uint32_t er = 0u;
    size_t et = 0u;
    const uint32_t band = UI_MAX_DRAW_BAND;
    const uint32_t no_clip = UI_NO_CLIP;

    for (uint32_t i = 0u; i < 3u; i++) {
        float bx = ww - (float)(3u - i) * WIN_CAPTION_BTN_W;
        if (bx + WIN_CAPTION_BTN_W <= 0.0f) continue;
        int ht = k_hts[i];
        bool is_close = (ht == HTCLOSE);
        bool pressed = (s->nc_pressed == ht);
        bool hovered = (s->nc_hover == ht) || pressed;

        if (hovered) {
            QuadInst q;
            memset(&q, 0, sizeof(q));
            q.rect = (blood_f32x4){ bx, 0.0f, WIN_CAPTION_BTN_W, WIN_CAPTION_BTN_H };
            q.flags = UI_FLAG_OVERLAY | (band << UI_FLAG_DRAW_BAND_SHIFT);
            if (is_close) {
                // Windows 11 close hover #C42B1C (90% alpha when pressed), linear premultiplied.
                float a = pressed ? 0.90f : 1.0f;
                q.fill = ui_f16x4(
                    ui_win_srgb_to_lin(0xC4u) * a,
                    ui_win_srgb_to_lin(0x2Bu) * a,
                    ui_win_srgb_to_lin(0x1Cu) * a,
                    a
                );
            } else if (light) {
                float a = pressed ? 0.04f : 0.06f;
                q.fill = ui_f16x4(0.0f, 0.0f, 0.0f, a);
            } else {
                // Neutral mid-dark tint keeps hover contrast consistent across both linear-blended
                // opaque sheets and gamma-premultiplied DirectComposition over transparent Mica.
                float a = pressed ? 0.13f : 0.22f;
                float g = ui_win_srgb_to_lin(80u) * a;
                q.fill = ui_f16x4(g, g, g, a);
            }
            cf->quads[cf->qn + eq++] = q;
        }

        bool use_fluent = has_icon_face && ui_text_has_icon_glyph(txt, cps[i]);
        const char *glyph = use_fluent ? fluent[i] : fallback[i];
        size_t gl = strlen(glyph);
        if (et + gl > 16u) continue;
        memcpy(cf->text + cf->tlen + et, glyph, gl);

        TextRun tr;
        memset(&tr, 0, sizeof(tr));
        // 16 pt tall box centered in the 32 pt button stays <= 2.2 * 10 pt so text_win.c uses
        // single-line emit_line centered on font ascent/descent rather than wrapping.
        tr.rect = (blood_f32x4){ bx, (WIN_CAPTION_BTN_H - 16.0f) * 0.5f, WIN_CAPTION_BTN_W, 16.0f };
        tr.byte_off = (uint32_t)(cf->tlen + et);
        tr.byte_len = (uint32_t)gl;
        tr.size_milli = win_pack_size_milli(WIN_CAPTION_GLYPH_PT);
        tr.face = use_fluent ? (uint8_t)UI_FACE_ICON : 0u;
        bool on_light = light && !(is_close && hovered);
        tr.align = (uint8_t)(1u | UI_RUN_OVERLAY | UI_RUN_CLIP_INDEX | UI_RUN_BANDED |
                             (on_light ? UI_RUN_ON_LIGHT : UI_RUN_ON_DARK));
        memcpy(&tr.clip, &no_clip, sizeof(no_clip));
        memcpy((uint8_t *)&tr.clip + sizeof(uint32_t), &band, sizeof(band));

        if (is_close && hovered) {
            tr.rgba[0] = 255u; tr.rgba[1] = 255u; tr.rgba[2] = 255u;
            tr.rgba[3] = pressed ? 190u : 255u;
        } else if (light) {
            tr.rgba[0] = 26u; tr.rgba[1] = 26u; tr.rgba[2] = 26u;
            tr.rgba[3] = pressed ? 170u : ((active || hovered) ? 255u : 110u);
        } else {
            tr.rgba[0] = 255u; tr.rgba[1] = 255u; tr.rgba[2] = 255u;
            tr.rgba[3] = pressed ? 196u : ((active || hovered) ? 255u : 110u);
        }
        cf->runs[cf->rn + er++] = tr;
        et += gl;
    }

    *out_extra_q = eq;
    *out_extra_r = er;
    *out_extra_t = et;
}

static void *win_copy_caption_slice(void *dst, size_t *cap, const void *src, uint32_t n, size_t elem, bool *ok) {
    if (!src || n == 0u) return dst;
    void *buf = win_ensure_buf(dst, cap, (size_t)n, elem);
    if (!buf) { *ok = false; return dst; }
    memcpy(buf, src, (size_t)n * elem);
    return buf;
}

static void win_prepare_caption_frame(
    WinShell *s,
    const QuadInst **eff_quads, uint32_t *eff_qn,
    const TriInst *eff_tris, uint32_t eff_tn,
    const TextRun **eff_runs, uint32_t *eff_rn,
    const uint8_t **eff_text, uint64_t *eff_tlen,
    const StrokeInst *eff_strokes, uint32_t eff_sn,
    const ImageInst *eff_images, uint32_t eff_in,
    const ClipRect *eff_clips, uint32_t eff_cn,
    uint32_t ic_prefix, float sidebar_w_pt, uint64_t flags,
    bool retain_for_replay
) {
    WinCaptionFrame *cf = &s->cap_frame;
    cf->valid = false;

    uint32_t qn = (*eff_quads && *eff_qn > 0u) ? *eff_qn : 0u;
    uint32_t rn = (*eff_runs && *eff_rn > 0u) ? *eff_rn : 0u;
    uint64_t tlen64 = (*eff_text && *eff_tlen > 0uLL) ? *eff_tlen : 0uLL;
    if (qn > UINT32_MAX - 3u || rn > UINT32_MAX - 3u || tlen64 > (uint64_t)(UINT32_MAX - 16u)) return;
    if (tlen64 > (uint64_t)(SIZE_MAX - 16u)) return;
    size_t tlen = (size_t)tlen64;

    QuadInst *nq = (QuadInst *)win_ensure_buf(cf->quads, &cf->quads_cap, (size_t)qn + 3u, sizeof(QuadInst));
    if (!nq) return;
    cf->quads = nq;
    TextRun *nr = (TextRun *)win_ensure_buf(cf->runs, &cf->runs_cap, (size_t)rn + 3u, sizeof(TextRun));
    if (!nr) return;
    cf->runs = nr;
    uint8_t *nt = (uint8_t *)win_ensure_buf(cf->text, &cf->text_cap, tlen + 16u, 1u);
    if (!nt) return;
    cf->text = nt;

    if (qn > 0u) memcpy(cf->quads, *eff_quads, (size_t)qn * sizeof(QuadInst));
    if (tlen > 0u) memcpy(cf->text, *eff_text, tlen);

    uint32_t out_rn = 0u;
    if (rn > 0u) {
        if (ic_prefix > 0u) {
            // win_lower_icons already validated caller runs against the original text/clip bounds.
            memcpy(cf->runs, *eff_runs, (size_t)rn * sizeof(TextRun));
            out_rn = rn;
        } else {
            // Filter OOB caller runs so they cannot alias the appended caption glyph bytes.
            uint32_t orig_cn = (eff_clips && eff_cn > 0u) ? (eff_cn < UI_CLIP_CAP ? eff_cn : UI_CLIP_CAP) : 0u;
            for (uint32_t i = 0u; i < rn; i++) {
                if (!win_caller_run_valid(&(*eff_runs)[i], *eff_text, tlen64, orig_cn)) continue;
                cf->runs[out_rn++] = (*eff_runs)[i];
            }
        }
    }

    cf->qn = qn;
    cf->rn = out_rn;
    cf->tlen = tlen;

    uint32_t extra_q = 0u, extra_r = 0u;
    size_t extra_t = 0u;
    win_stamp_caption_buttons(s, cf, &extra_q, &extra_r, &extra_t);
    *eff_quads = cf->quads;
    *eff_qn = cf->qn + extra_q;
    *eff_runs = cf->runs;
    *eff_rn = cf->rn + extra_r;
    *eff_text = cf->text;
    *eff_tlen = (uint64_t)(cf->tlen + extra_t);

    if (!retain_for_replay) return;
    uint32_t tn = (eff_tris && eff_tn > 0u) ? eff_tn : 0u;
    uint32_t sn = (eff_strokes && eff_sn > 0u) ? eff_sn : 0u;
    uint32_t in_n = (eff_images && eff_in > 0u) ? eff_in : 0u;
    uint32_t cn = (eff_clips && eff_cn > 0u) ? (eff_cn < UI_CLIP_CAP ? eff_cn : UI_CLIP_CAP) : 0u;
    uint64_t primary_bytes = ((uint64_t)qn + 3uLL) * sizeof(QuadInst)
                           + ((uint64_t)rn + 3uLL) * sizeof(TextRun)
                           + (tlen64 + 16uLL);
    uint64_t aux_bytes = (uint64_t)tn * sizeof(TriInst)
                       + (uint64_t)sn * sizeof(StrokeInst)
                       + (uint64_t)in_n * sizeof(ImageInst)
                       + (uint64_t)cn * sizeof(ClipRect);
    if (primary_bytes > (uint64_t)WIN_CAPTION_CACHE_MAX_BYTES ||
        aux_bytes > (uint64_t)WIN_CAPTION_CACHE_MAX_BYTES - primary_bytes) {
        return;
    }
    bool copy_ok = true;
    cf->tris = (TriInst *)win_copy_caption_slice(cf->tris, &cf->tris_cap, eff_tris, tn, sizeof(TriInst), &copy_ok);
    cf->strokes = (StrokeInst *)win_copy_caption_slice(cf->strokes, &cf->strokes_cap, eff_strokes, sn, sizeof(StrokeInst), &copy_ok);
    cf->images = (ImageInst *)win_copy_caption_slice(cf->images, &cf->images_cap, eff_images, in_n, sizeof(ImageInst), &copy_ok);
    cf->clips = (ClipRect *)win_copy_caption_slice(cf->clips, &cf->clips_cap, eff_clips, cn, sizeof(ClipRect), &copy_ok);
    if (!copy_ok) return;
    cf->tn = tn;
    cf->sn = sn;
    cf->in_n = in_n;
    cf->cn = cn;
    cf->ic_prefix = ic_prefix;
    cf->sidebar_w_pt = sidebar_w_pt;
    cf->flags = flags & ~(uint64_t)UI_PRESENT_OFFSCREEN;
    cf->w_pt = s->w_pt;
    cf->h_pt = s->h_pt;
    cf->scale = effective_scale(s);
    cf->valid = true;
}

static void win_redraw_caption(WinShell *s) {
    if (!s || !s->unified_toolbar || s->headless || !s->hwnd || !s->gpu) return;
    if (!s->has_presented || s->hidden || s->cloaked || s->fullscreen) return;
    if (s->in_present || tl_win_in_live_cb || ui_shell_core_is_closing(&s->core)) return;
    if (IsIconic(s->hwnd)) return;
    WinCaptionFrame *cf = &s->cap_frame;
    if (!cf->valid || cf->w_pt != s->w_pt || cf->h_pt != s->h_pt || cf->scale != effective_scale(s)) {
        return;
    }
    uint32_t extra_q = 0u, extra_r = 0u;
    size_t extra_t = 0u;
    if ((s->titlebar_flags & BLOOD_WIN_TITLEBAR_CUSTOM_BUTTONS) == 0u) {
        win_stamp_caption_buttons(s, cf, &extra_q, &extra_r, &extra_t);
    }
    s->in_present = true;
    ui_gpu_set_icon_run_prefix(s->gpu, cf->ic_prefix);
    (void)ui_gpu_render(
        s->gpu,
        cf->quads, cf->qn + extra_q,
        cf->tris, cf->tn,
        cf->runs, cf->rn + extra_r, cf->text, (uint64_t)(cf->tlen + extra_t),
        cf->strokes, cf->sn,
        cf->images, cf->in_n,
        cf->clips, cf->cn,
        cf->sidebar_w_pt,
        cf->flags
    );
    s->in_present = false;
    if (win_shell_alive(s) && s->uses_dcomp) {
        (void)sync_dcomp_swapchain(s);
    }
}

static void win_notify_caption_change(WinShell *s) {
    if (!s || !s->unified_toolbar || ui_shell_core_is_closing(&s->core)) return;
    win_redraw_caption(s);
    if (ui_shell_core_is_closing(&s->core)) return;
    (void)push_event_shell(s, (HostEvent){ .kind = EV_TICK, .t_ns = mono_ns() });
    signal_wake(s);
}

// 12. blood_ui_present_frame
uint64_t blood_ui_present_frame(
    uint64_t host, const QuadInst *quads, uint64_t quad_count, const TriInst *tris, uint64_t tri_count,
    const IconRun *icons, uint64_t icon_count, const TextRun *runs, uint64_t run_count,
    const uint8_t *text_bytes, uint64_t text_len, const StrokeInst *strokes, uint64_t stroke_count,
    const ImageInst *images, uint64_t image_count, const ClipRect *clips, uint64_t clip_count,
    uint64_t flags, uint64_t sidebar_w_milli
) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || s->in_present) return 0uLL;
    bool offscreen_only = (flags & UI_PRESENT_OFFSCREEN) != 0uLL;
    if (!offscreen_only) {
        bool active = (flags & 1uLL) != 0uLL;
        if (active && !s->animating) s->next_tick_ns = mono_ns() + TICK_NS;
        s->animating = active;
    }
    uint32_t qn = (uint32_t)(quad_count < UINT32_MAX ? quad_count : UINT32_MAX);
    uint32_t tn = (uint32_t)(tri_count < UINT32_MAX ? tri_count : UINT32_MAX);
    uint32_t rn = (uint32_t)(run_count < UINT32_MAX ? run_count : UINT32_MAX);
    uint32_t sn = (uint32_t)(stroke_count < UINT32_MAX ? stroke_count : UINT32_MAX);
    uint32_t in = (uint32_t)(image_count < UINT32_MAX ? image_count : UINT32_MAX);
    uint32_t cn = (uint32_t)(clip_count < UINT32_MAX ? clip_count : UINT32_MAX);
    const QuadInst *eff_quads = quads;
    uint32_t eff_qn = qn;
    const TriInst *eff_tris = tris;
    uint32_t eff_tn = tn;
    const ImageInst *eff_images = images;
    uint32_t eff_in = in;
    const StrokeInst *eff_strokes = strokes;
    uint32_t eff_sn = sn;
    const TextRun *eff_runs = runs;
    uint32_t eff_rn = rn;
    const uint8_t *eff_text = text_bytes;
    uint64_t eff_tlen = text_len;
    const ClipRect *eff_clips = clips;
    uint32_t eff_cn = cn;
    uint32_t ic_prefix = 0u;
    WinOobFilter oob_owned;
    memset(&oob_owned, 0, sizeof(oob_owned));
    if (icons && icon_count > 0uLL) {
        win_lower_icons(
            s, icons, icon_count,
            runs, rn, text_bytes, text_len, clips, cn,
            &eff_quads, &eff_qn, &eff_tris, &eff_tn,
            &eff_images, &eff_in, &eff_strokes, &eff_sn,
            &eff_runs, &eff_rn, &eff_text, &eff_tlen,
            &eff_clips, &eff_cn, &ic_prefix, &oob_owned
        );
    }
    ui_gpu_set_icon_run_prefix(s->gpu, ic_prefix);
    if (eff_runs == runs && runs && eff_rn > 0u) {
        bool dirty_face = false;
        for (uint32_t i = 0u; i < eff_rn; i++) {
            if (runs[i].face > UI_FACE_TABULAR_MONO && runs[i].face < UI_FACE_USER) { dirty_face = true; break; }
        }
        if (dirty_face) {
            TextRun *nr = (TextRun *)win_ensure_buf(s->icon_runs, &s->icon_runs_cap, (size_t)eff_rn, sizeof(TextRun));
            if (nr) {
                s->icon_runs = nr;
                for (uint32_t i = 0u; i < eff_rn; i++) {
                    TextRun tr = runs[i];
                    tr.face = (uint8_t)ui_win_sanitize_caller_face(tr.face);
                    s->icon_runs[i] = tr;
                }
                eff_runs = s->icon_runs;
            } else {
                eff_rn = 0u;
            }
        }
    }
    // Evaluate caller emptiness before injecting host caption buttons so an empty frame never
    // prematurely uncloaks a window showing only the caption controls.
    bool caller_non_empty = (
        (eff_quads ? eff_qn : 0u) |
        (eff_tris ? eff_tn : 0u) |
        (eff_runs ? eff_rn : 0u) |
        (eff_strokes ? eff_sn : 0u) |
        (eff_images ? eff_in : 0u)
    ) != 0u;
    float sidebar_w_pt = (float)sidebar_w_milli / 256.0f;
    bool want_caption = s->unified_toolbar && !s->headless && !offscreen_only && !s->fullscreen &&
                        (s->titlebar_flags & BLOOD_WIN_TITLEBAR_CUSTOM_BUTTONS) == 0u;
    if (want_caption && (caller_non_empty || s->has_presented)) {
        win_prepare_caption_frame(
            s,
            &eff_quads, &eff_qn,
            eff_tris, eff_tn,
            &eff_runs, &eff_rn,
            &eff_text, &eff_tlen,
            eff_strokes, eff_sn,
            eff_images, eff_in,
            eff_clips, eff_cn,
            ic_prefix, sidebar_w_pt, flags,
            true
        );
    } else if (!offscreen_only && !want_caption) {
        s->cap_frame.valid = false;
    }
    s->in_present = true;
    uint64_t us = ui_gpu_render(
        s->gpu,
        eff_quads, eff_qn,
        eff_tris, eff_tn,
        eff_runs, eff_rn, eff_text, eff_tlen,
        eff_strokes, eff_sn,
        eff_images, eff_in,
        eff_clips, eff_cn,
        sidebar_w_pt,
        flags
    );
    s->in_present = false;
    if (!offscreen_only) {
        if (us == 0uLL) {
            s->cap_frame.valid = false;
        }
        if (win_caption_frame_cap_bytes(&s->cap_frame) > (uint64_t)WIN_CAPTION_CACHE_MAX_BYTES) {
            win_caption_frame_free(&s->cap_frame);
        }
    }
    win_oob_filter_free(&oob_owned);
    if (!offscreen_only && win_shell_alive(s) && s->uses_dcomp) {
        (void)sync_dcomp_swapchain(s);
    }
    if (!offscreen_only && !s->headless) {
        bool reveal_ready = false;
        if (us > 0uLL) {
            s->reveal_fail_count = 0u;
            if (caller_non_empty) {
                s->has_presented = true;
                reveal_ready = true;
            }
        } else if (s->cloaked && !s->has_presented) {
            if (s->reveal_fail_count < WIN_REVEAL_MAX_RENDER_FAILS) {
                s->reveal_fail_count++;
            }
            if (s->reveal_fail_count >= WIN_REVEAL_MAX_RENDER_FAILS) {
                // Never leave a window permanently stuck invisible if ui_gpu_render keeps failing.
                reveal_ready = true;
            }
        }
        if (reveal_ready && s->cloaked && !s->hidden && s->hwnd) {
            if (!s->uses_dcomp) {
                (void)GdiFlush();
                (void)DwmFlush();
            }
            (void)DwmFlush();
            set_shell_cloaked(s, false);
            if (s->pending_activate) {
                s->pending_activate = false;
                if (!win_shell_non_activating(s) && win_shell_alive(s)) {
                    (void)SetForegroundWindow(s->hwnd);
                    if (s->unified_toolbar && !s->win_active && win_shell_alive(s)) {
                        win_redraw_caption(s);
                    }
                }
            }
        }
    }
    if (!offscreen_only && !s->headless && !s->hidden && s->live_frame_limit > 0) {
        s->live_frames_presented++;
        if (s->live_frames_presented >= (uint32_t)s->live_frame_limit && !s->live_quit_sent) {
            s->live_quit_sent = true;
            (void)push_event_shell(s, (HostEvent){ .kind = EV_QUIT, .t_ns = mono_ns() });
            signal_wake(s);
        }
    }
    if (s->headless) {
        uint64_t kind_bits = flags & 6uLL;
        s->last_quads = qn;
        s->last_runs = rn;
        s->last_strokes = sn;
        s->last_images = in;
        if (kind_bits == 2uLL) s->paint_n++;
        if (kind_bits == 4uLL) s->relayout_n++;
        if (kind_bits == 6uLL) s->rebuild_n++;
        if (s->gpu_n < BENCH_MAX) s->gpu_us[s->gpu_n++] = us;
    }
    return us;
}

// 13. blood_ui_font
uint64_t blood_ui_font(uint64_t host, uint64_t face, const uint8_t *spec, uint64_t spec_len, uint64_t weight) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || face > 255uLL) return 0uLL;
    return ui_gpu_register_face(s->gpu, (uint32_t)face, spec, spec_len, (uint32_t)(weight > 4uLL ? 4u : weight)) ? 1uLL : 0uLL;
}

// 14. blood_ui_measure_text
float blood_ui_measure_text(
    uint64_t host, const uint8_t *text, uint64_t text_len, float size_pt, uint64_t weight,
    const uint8_t *family, uint64_t family_len
) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || weight > (uint64_t)UINT32_MAX) return 0.0f;
    // Font.measure_key() packs feature bits (0x7ff00) above the 8-bit face slot.
    _Static_assert(UI_FACE_SLOTS == 256u, "8-bit face slot mask requires 256 slots");
    return ui_text_measure(
        ui_gpu_text(s->gpu), effective_scale(s), text, text_len, size_pt,
        (uint32_t)(weight & 255u), family, family_len
    );
}

// 14b. blood_ui_font_metrics
uint64_t blood_ui_font_metrics(uint64_t host, float size_pt, uint64_t face, float *out, uint64_t out_cap) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || !out || out_cap < 4uLL || face > (uint64_t)UINT32_MAX) return 0uLL;
    UiText *t = ui_gpu_text(s->gpu);
    if (!t) return 0uLL;
    float m[4] = { 0 };
    if (!ui_text_font_metrics(t, size_pt, (uint32_t)face, m)) return 0uLL;
    memcpy(out, m, sizeof m);
    return 4uLL;
}

static void win_invalidate_cap_frame_for_image(WinShell *s, uint32_t img) {
    WinCaptionFrame *cf = &s->cap_frame;
    if (!cf->valid || cf->in_n == 0u) return;
    if (!cf->images || cf->in_n > cf->images_cap) { cf->valid = false; return; }
    for (uint32_t i = 0u; i < cf->in_n; i++) {
        if (cf->images[i].image == img) { cf->valid = false; return; }
    }
}

// 15. blood_ui_image
uint64_t blood_ui_image(uint64_t host, uint64_t image, const uint8_t *rgba, uint64_t rgba_len, uint64_t w, uint64_t h) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || image > UINT32_MAX || w > UINT32_MAX || h > UINT32_MAX) return 0uLL;
    uint32_t slot = ui_gpu_upload_image(s->gpu, (uint32_t)image, rgba, rgba_len, (uint32_t)w, (uint32_t)h);
    if (slot != 0u) win_invalidate_cap_frame_for_image(s, slot);
    return (uint64_t)slot;
}

// 16. blood_ui_image_release
uint64_t blood_ui_image_release(uint64_t host, uint64_t image) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || image == 0uLL || image > UINT32_MAX) return 0uLL;
    s->cap_frame.valid = false;
    ui_gpu_release_image(s->gpu, (uint32_t)image);
    return 1uLL;
}

// 17. blood_ui_screenshot
uint64_t blood_ui_screenshot(uint64_t host, const uint8_t *path, uint64_t path_len) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || !path || path_len == 0uLL || path_len >= 4096uLL) return 0uLL;
    if (memchr(path, 0, (size_t)path_len) != NULL) return 0uLL;
    char cpath[4096];
    memcpy(cpath, path, (size_t)path_len);
    cpath[path_len] = '\0';
    return ui_gpu_save_png(s->gpu, cpath) ? 1uLL : 0uLL;
}

// 18. blood_ui_read_pixels
uint64_t blood_ui_read_pixels(uint64_t host, uint8_t *dst, uint64_t dst_cap) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu) return 0uLL;
    return ui_gpu_read_pixels(s->gpu, dst, dst_cap);
}

// 19. blood_ui_display_at_pointer
uint64_t blood_ui_display_at_pointer(uint64_t host, UiDisplayMetrics *out, uint64_t out_cap) {
    BORROW_SHELL(s, host);
    if (!s || !out || out_cap < 1uLL || s->headless) return 0uLL;
    POINT pt = { 0, 0 };
    HMONITOR mon = NULL;
    if (GetCursorPos(&pt)) {
        mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    }
    if (!mon && s->hwnd) {
        mon = MonitorFromWindow(s->hwnd, MONITOR_DEFAULTTONEAREST);
    }
    return fill_win_display_metrics(mon, s->hwnd, out) ? 1uLL : 0uLL;
}

// 20. blood_ui_window_display
uint64_t blood_ui_window_display(uint64_t host, UiDisplayMetrics *out, uint64_t out_cap) {
    BORROW_SHELL(s, host);
    if (!s || !out || out_cap < 1uLL || s->headless || !s->hwnd) return 0uLL;
    HMONITOR mon = MonitorFromWindow(s->hwnd, MONITOR_DEFAULTTONEAREST);
    return fill_win_display_metrics(mon, s->hwnd, out) ? 1uLL : 0uLL;
}

// 21. blood_ui_set_ui_scale
uint64_t blood_ui_set_ui_scale(uint64_t host, uint64_t scale_milli) {
    BORROW_SHELL(s, host);
    if (!s || scale_milli == 0uLL) return 0uLL;
    if (scale_milli < 750uLL) scale_milli = 750uLL;
    if (scale_milli > 1600uLL) scale_milli = 1600uLL;
    float next_ui = (float)scale_milli / 1000.0f;
    if (fabsf(next_ui - ui_scale_of(s)) < 0.0005f) return 1uLL;
    s->ui_scale = next_ui;
    AcquireSRWLockShared(&s->a11y_mu);
    if (s->a11y) ui_win_a11y_set_scale(s->a11y, s->scale, next_ui);
    ReleaseSRWLockShared(&s->a11y_mu);
    resize_hwnd_for_shell(s);
    if (!win_shell_alive(s)) return 0uLL;
    resize_gpu_for_shell(s);
    return 1uLL;
}

// 22. blood_ui_ui_scale
float blood_ui_ui_scale(uint64_t host) {
    BORROW_SHELL(s, host);
    return ui_scale_of(s);
}

// 23. blood_ui_register_hotkey
static uint64_t unregister_hotkey_locked_slot(WinShell *s, uint32_t id) {
    for (size_t i = 0u; i < s->hotkeys_cap; i++) {
        if (s->hotkeys[i].used && s->hotkeys[i].id == id) {
            if (!s->headless && s->hwnd) (void)UnregisterHotKey(s->hwnd, (int)id);
            s->hotkeys[i].used = false;
            s->hotkeys[i].id = 0u;
            return 1uLL;
        }
    }
    return 0uLL;
}

static ptrdiff_t reserve_hotkey_slot(WinShell *s) {
    for (size_t i = 0u; i < s->hotkeys_cap; i++) {
        if (!s->hotkeys[i].used) return (ptrdiff_t)i;
    }
    size_t old_cap = s->hotkeys_cap;
    if (old_cap >= (size_t)PTRDIFF_MAX) return -1;
    WinHotkeySlot *grown = (WinHotkeySlot *)win_ensure_buf(
        s->hotkeys, &s->hotkeys_cap, old_cap + 1u, sizeof(WinHotkeySlot));
    if (!grown) return -1;
    s->hotkeys = grown;
    memset(grown + old_cap, 0, (s->hotkeys_cap - old_cap) * sizeof(WinHotkeySlot));
    return (ptrdiff_t)old_cap;
}

uint64_t blood_ui_register_hotkey(uint64_t host, uint64_t id, uint64_t key_code, uint64_t mods) {
    BORROW_SHELL(s, host);
    if (!s || id == 0uLL || id > 0xBFFFuLL || key_code > UINT32_MAX) return 0uLL;
    (void)unregister_hotkey_locked_slot(s, (uint32_t)id);
    ptrdiff_t free_i = reserve_hotkey_slot(s);
    if (free_i < 0) return 0uLL;
    if (!s->headless && s->hwnd) {
        UINT fs = MOD_NOREPEAT;
        if ((mods & UI_MOD_CMD) != 0uLL)   fs |= MOD_CONTROL;
        if ((mods & UI_MOD_SHIFT) != 0uLL) fs |= MOD_SHIFT;
        if ((mods & UI_MOD_OPT) != 0uLL)   fs |= MOD_ALT;
        if ((mods & UI_MOD_CTRL) != 0uLL)  fs |= MOD_WIN;
        if (!RegisterHotKey(s->hwnd, (int)id, fs, (UINT)key_code)) return 0uLL;
    }
    s->hotkeys[free_i].used = true;
    s->hotkeys[free_i].id = (uint32_t)id;
    return 1uLL;
}

// 24. blood_ui_unregister_hotkey
uint64_t blood_ui_unregister_hotkey(uint64_t host, uint64_t id) {
    BORROW_SHELL(s, host);
    if (!s || id > UINT32_MAX) return 0uLL;
    return unregister_hotkey_locked_slot(s, (uint32_t)id);
}

// 25. blood_ui_set_glass (whole-window DComp Acrylic backdrop via DWMWA_SYSTEMBACKDROP_TYPE;
// per-quad QUAD_FROST blur is tracked separately by UI_CAP_QUAD_FROST and stays unset here).
// Windows 11's DWMSBT_TRANSIENTWINDOW falls back to an opaque surface when unfocused;
// tint_*, corner_radius, and style apply on macOS only.
uint64_t blood_ui_set_glass(uint64_t host, const GlassKnobs *knobs, uint64_t count) {
    BORROW_SHELL(s, host);
    if (!s || !knobs || count < 1uLL || !win_shell_alive(s)) return 0uLL;
    if (ui_win_wrong_owner_thread(s->headless, (uint32_t)s->owner_tid, (uint32_t)GetCurrentThreadId())) {
        UI_HOST_END_BORROW(s);
        SetLastError(ERROR_ACCESS_DENIED);
        return 0uLL;
    }
    if (!win_supports_system_backdrop()) return 0uLL;
    bool next_glass = (knobs[0].glass_opacity > 0.002f) || (knobs[0].frost_opacity > 0.002f);
    bool next_dark = (knobs[0].appearance != GlassAppearance_Light);
    if (next_glass && (s->is_overlay || (!s->headless && !s->uses_dcomp))) return 0uLL;
    bool prev_glass = s->wants_glass;
    bool prev_dark = s->glass_dark;
    bool changed = (prev_glass != next_glass) || (next_glass && prev_dark != next_dark);
    if (!changed) return 1uLL;
    s->wants_glass = next_glass;
    if (next_glass) s->glass_dark = next_dark;
    if (s->headless) return 1uLL;
    if (!apply_dwm_attributes(s)) {
        s->wants_glass = prev_glass;
        s->glass_dark = prev_dark;
        return 0uLL;
    }
    bool prev_eff_dark = prev_glass ? prev_dark : !s->theme_light;
    bool next_eff_dark = next_glass ? next_dark : !s->theme_light;
    if (s->unified_toolbar && prev_eff_dark != next_eff_dark && win_shell_alive(s)) {
        win_notify_caption_change(s);
    }
    return win_shell_alive(s) ? 1uLL : 0uLL;
}

// 26. blood_ui_upload_external_pixels
uint64_t blood_ui_upload_external_pixels(
    uint64_t host, uint64_t slot, const uint8_t *pixels, uint64_t pixels_len,
    uint64_t w, uint64_t h, uint64_t row_bytes, uint64_t order
) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || slot == 0uLL || slot > UI_MAX_EXTERNAL
        || w > UINT32_MAX || h > UINT32_MAX || row_bytes > UINT32_MAX || order > UINT32_MAX) {
        return 0uLL;
    }
    bool ok = ui_gpu_upload_external_pixels(
        s->gpu, (uint32_t)slot, pixels, pixels_len,
        (uint32_t)w, (uint32_t)h, (uint32_t)row_bytes, (uint32_t)order
    );
    if (ok) win_invalidate_cap_frame_for_image(s, UI_IMAGE_EXTERNAL | (uint32_t)slot);
    return ok ? 1uLL : 0uLL;
}

// 27. blood_ui_clear_external_texture
uint64_t blood_ui_clear_external_texture(uint64_t host, uint64_t slot) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || slot == 0uLL || slot > UI_MAX_EXTERNAL) return 0uLL;
    s->cap_frame.valid = false;
    return ui_gpu_clear_external_texture(s->gpu, (uint32_t)slot) ? 1uLL : 0uLL;
}

// 28. blood_ui_evict_icon (UI_CAP_ICONS unset)
uint64_t blood_ui_evict_icon(uint64_t host, const uint8_t *key, uint64_t key_len) {
    (void)host; (void)key; (void)key_len;
    return 0uLL;
}

// 29. blood_ui_haptic (UI_CAP_HAPTICS unset)
uint64_t blood_ui_haptic(uint64_t host, uint64_t kind) {
    (void)host; (void)kind;
    return 0uLL;
}

// 30. blood_ui_set_screen_share_private
uint64_t blood_ui_set_screen_share_private(uint64_t host, uint64_t hidden) {
    BORROW_SHELL(s, host);
    if (!s || hidden > 1uLL) return 0uLL;
    s->screen_share_private = (hidden != 0uLL);
    if (s->headless || !s->hwnd) return 1uLL;
    return SetWindowDisplayAffinity(s->hwnd, s->screen_share_private ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE) ? 1uLL : 0uLL;
}

// 31. blood_ui_set_dock_icon_visible (UI_CAP_DOCK_ICON unset)
uint64_t blood_ui_set_dock_icon_visible(uint64_t host, uint64_t visible) {
    (void)host; (void)visible;
    return 0uLL;
}

// 32. blood_ui_panel_has_key_focus
uint64_t blood_ui_panel_has_key_focus(uint64_t host) {
    BORROW_SHELL(s, host);
    if (!s) return 0uLL;
    if (s->headless || !s->is_panel || s->hidden || !s->hwnd) return 1uLL;
    return (GetForegroundWindow() == s->hwnd) ? 1uLL : 0uLL;
}

// 33. blood_ui_panel_origin
uint64_t blood_ui_panel_origin(uint64_t host, float *xy_out, uint64_t xy_cap) {
    BORROW_SHELL(s, host);
    if (!s || !xy_out || xy_cap < 2uLL) return 0uLL;
    if (!s->headless && s->hwnd) {
        RECT r = { 0 };
        if (GetWindowRect(s->hwnd, &r)) {
            win_phys_to_logical_origin(s->hwnd, s->scale, r.left, r.top, &xy_out[0], &xy_out[1]);
            return 1uLL;
        }
    }
    if (s->has_origin) {
        xy_out[0] = s->win_x;
        xy_out[1] = s->win_y;
        return 1uLL;
    }
    return 0uLL;
}

// 34. blood_ui_set_panel_origin
uint64_t blood_ui_set_panel_origin(uint64_t host, float x, float y) {
    BORROW_SHELL(s, host);
    if (!s || !isfinite(x) || !isfinite(y)) return 0uLL;
    if (s->headless || !s->hwnd) {
        s->has_origin = true;
        s->win_x = x;
        s->win_y = y;
        return 1uLL;
    }
    RECT cur = { 0 };
    if (!GetWindowRect(s->hwnd, &cur)) return 0uLL;
    float cur_sc = s->scale > 0.0f ? s->scale : 1.0f;
    float outer_w_pt = (float)(cur.right - cur.left) / cur_sc;
    float outer_h_pt = (float)(cur.bottom - cur.top) / cur_sc;
    if (!(outer_w_pt > 0.0f)) outer_w_pt = (float)s->w_pt * ui_scale_of(s);
    if (!(outer_h_pt > 0.0f)) outer_h_pt = (float)s->h_pt * ui_scale_of(s);

    WinMonitorList mons;
    memset(&mons, 0, sizeof(mons));
    mons.fallback_hwnd = s->hwnd;
    (void)EnumDisplayMonitors(NULL, NULL, win_enum_monitors_cb, (LPARAM)&mons);
    if (mons.count == 0u) {
        HMONITOR fb = MonitorFromWindow(s->hwnd, MONITOR_DEFAULTTONEAREST);
        if (fb) (void)win_enum_monitors_cb(fb, NULL, NULL, (LPARAM)&mons);
    }

    int32_t px = 0, py = 0;
    float target_sc = cur_sc;
    if (!ui_win_resolve_panel_origin(mons.items, mons.count, x, y, outer_w_pt, outer_h_pt, &px, &py, &target_sc)) {
        return 0uLL;
    }

    bool dpi_diff = fabsf(target_sc - cur_sc) > 0.001f;
    int tw = (int)(cur.right - cur.left);
    int th = (int)(cur.bottom - cur.top);
    uint32_t orig_w = s->w_pt;
    uint32_t orig_h = s->h_pt;
    if (dpi_diff) {
        float target_es = target_sc * ui_scale_of(s);
        if (target_es < 0.5f) target_es = 0.5f;
        RECT tr = {
            0, 0,
            (LONG)llround((double)orig_w * (double)target_es),
            (LONG)llround((double)orig_h * (double)target_es),
        };
        DWORD style = (DWORD)GetWindowLongPtrW(s->hwnd, GWL_STYLE);
        DWORD ex_style = (DWORD)GetWindowLongPtrW(s->hwnd, GWL_EXSTYLE);
        long tdpi_l = lroundf(target_sc * 96.0f);
        UINT target_dpi = tdpi_l >= 48L ? (UINT)tdpi_l : 96u;
        win_adjust_window_rect(s, &tr, style, ex_style, target_dpi);
        tw = (int)(tr.right - tr.left);
        th = (int)(tr.bottom - tr.top);
    }

    int64_t wr_r = (int64_t)px + (int64_t)tw;
    int64_t wr_b = (int64_t)py + (int64_t)th;
    if (wr_r > INT32_MAX || wr_b > INT32_MAX) return 0uLL;
    RECT want = { (LONG)px, (LONG)py, (LONG)wr_r, (LONG)wr_b };
    if (MonitorFromRect(&want, MONITOR_DEFAULTTONULL) == NULL) return 0uLL;

    if (dpi_diff) {
        // Move and resize to the target monitor's DPI in one SetWindowPos without letting
        // WM_DPICHANGED double-scale the already-scaled rect via its suggested bounds.
        bool prev_suppress = s->suppress_dpi_suggested;
        float prev_pending_scale = s->pending_dpi_scale;
        s->suppress_dpi_suggested = true;
        s->pending_dpi_scale = target_sc;
        s->resizing_programmatic_depth++;
        (void)SetWindowPos(s->hwnd, NULL, (int)px, (int)py, tw, th, SWP_NOZORDER | SWP_NOACTIVATE);
        if (s->resizing_programmatic_depth > 0u) s->resizing_programmatic_depth--;
        s->pending_dpi_scale = prev_pending_scale;
        s->suppress_dpi_suggested = prev_suppress;
        if (!win_shell_alive(s)) return 0uLL;
        UINT dpi_after = GetDpiForWindow(s->hwnd);
        if (dpi_after >= 48u) s->scale = (float)dpi_after / 96.0f;
        s->w_pt = orig_w;
        s->h_pt = orig_h;
        AcquireSRWLockShared(&s->a11y_mu);
        if (s->a11y) ui_win_a11y_set_scale(s->a11y, s->scale, ui_scale_of(s));
        ReleaseSRWLockShared(&s->a11y_mu);
        resize_gpu_for_shell(s);
        if (fabsf(s->scale - cur_sc) > 0.001f) {
            (void)push_event_shell(s, (HostEvent){
                .kind = EV_RESIZE,
                .a = (int32_t)(orig_w * 16u),
                .b = (int32_t)(orig_h * 16u),
                .t_ns = mono_ns(),
            });
        }
    } else {
        (void)SetWindowPos(s->hwnd, NULL, (int)px, (int)py, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (!win_shell_alive(s)) return 0uLL;
    }

    RECT actual = { 0 };
    s->has_origin = true;
    if (GetWindowRect(s->hwnd, &actual)) {
        win_phys_to_logical_origin(s->hwnd, s->scale, actual.left, actual.top, &s->win_x, &s->win_y);
    } else {
        s->win_x = x;
        s->win_y = y;
    }
    return 1uLL;
}

// 35. blood_ui_hide_to_app (UI_CAP_HIDE_TO_APP unset)
uint64_t blood_ui_hide_to_app(uint64_t host, int32_t target_pid) {
    (void)host; (void)target_pid;
    return 0uLL;
}

// 36. blood_ui_launch_prev_pid (UI_CAP_HIDE_TO_APP unset)
int32_t blood_ui_launch_prev_pid(uint64_t host) {
    (void)host;
    return 0;
}

static void on_shader_ready(void *ctx) {
    WinShell *s = (WinShell *)ctx;
    if (!s) return;
    HostEvent ev = { .kind = EV_TICK, .t_ns = mono_ns() };
    AcquireSRWLockExclusive(&s->mu);
    s->custom_headless = true;
    bool ok = push_locked(s, ev);
    if (!ok) s->wake_signaled = true;
    if (s->wake_event) (void)SetEvent(s->wake_event);
    ReleaseSRWLockExclusive(&s->mu);
    signal_wake_post_hwnd(s);
}

// 37. blood_ui_reload_shaders
uint64_t blood_ui_reload_shaders(uint64_t host, const uint8_t *msl_src, uint64_t msl_len) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || !msl_src || msl_len == 0uLL) return 0uLL;
    ui_gpu_set_shader_ready_cb(s->gpu, on_shader_ready, s);
    return ui_gpu_reload_shaders_async(s->gpu, msl_src, msl_len) ? 1uLL : 0uLL;
}

// 38. blood_ui_shader_reload_status
uint64_t blood_ui_shader_reload_status(uint64_t host, uint8_t *msg_out, uint64_t msg_cap) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu) return 0uLL;
    return ui_gpu_shader_reload_status(s->gpu, msg_out, msg_cap);
}

// 39. blood_ui_a11y_update
uint64_t blood_ui_a11y_update(
    uint64_t host,
    const UiA11yNode *nodes, uint64_t node_count,
    const uint64_t *removed, uint64_t removed_count,
    const uint8_t *text_bytes, uint64_t text_len,
    uint64_t focus_id, uint64_t focus_changed
) {
    BORROW_SHELL(s, host);
    if (!s) return 0uLL;
    AcquireSRWLockShared(&s->a11y_mu);
    UiWinA11y *a = s->a11y;
    uint64_t ok = 0uLL;
    if (a) {
        ok = ui_win_a11y_update(
            a, nodes, node_count, removed, removed_count,
            text_bytes, text_len, focus_id, focus_changed != 0uLL
        ) ? 1uLL : 0uLL;
    }
    ReleaseSRWLockShared(&s->a11y_mu);
    return ok;
}

// 40. blood_ui_a11y_announce
uint64_t blood_ui_a11y_announce(uint64_t host, const uint8_t *text, uint64_t text_len, uint64_t polite) {
    BORROW_SHELL(s, host);
    if (!s || !text || text_len == 0uLL) return 0uLL;
    AcquireSRWLockShared(&s->a11y_mu);
    UiWinA11y *a = s->a11y;
    uint64_t ok = (a && ui_win_a11y_announce(a, text, text_len, polite != 0uLL)) ? 1uLL : 0uLL;
    ReleaseSRWLockShared(&s->a11y_mu);
    return ok;
}

// 41. blood_ui_set_ime_cursor
uint64_t blood_ui_set_ime_cursor(uint64_t host, const UiImeCursor *cursor, uint64_t count) {
    BORROW_SHELL(s, host);
    if (!s || !cursor || count == 0uLL) return 0uLL;
    UiImeCursor next = cursor[0];
    bool windowed = (!s->headless && s->hwnd != NULL);
    bool on_owner = !windowed || (s->owner_tid == GetCurrentThreadId());
    // Skip off-thread deactivation so x/y/w/h are not zeroed while active stays 1 on the owner thread.
    if (!on_owner && next.active == 0u) return 1uLL;
    bool activated = false;
    bool deactivated = false;
    AcquireSRWLockExclusive(&s->mu);
    if (!on_owner) {
        // Keep active aligned with the owner thread's ImmAssociateContextEx state so a
        // subsequent owner-thread call still observes the activation/deactivation edge.
        next.active = s->ime_cursor.active;
    }
    activated = (s->ime_cursor.active == 0u && next.active != 0u);
    deactivated = (s->ime_cursor.active != 0u && next.active == 0u);
    s->ime_cursor = next;
    if (on_owner && next.active == 0u) {
        ui_ime_buf_clear(&s->ime_preedit);
    }
    ReleaseSRWLockExclusive(&s->mu);

    if (windowed && on_owner) {
        if (next.active == 0u) {
            if (deactivated) {
                HIMC himc = ImmGetContext(s->hwnd);
                if (himc) {
                    (void)ImmNotifyIME(himc, NI_COMPOSITIONSTR, CPS_CANCEL, 0u);
                    ImmReleaseContext(s->hwnd, himc);
                }
            }
            (void)ImmAssociateContextEx(s->hwnd, NULL, 0u);
        } else {
            if (activated) (void)ImmAssociateContextEx(s->hwnd, NULL, IACE_DEFAULT);
            sync_ime_windows(s);
        }
    }
    return 1uLL;
}

// 42. blood_ui_ime_preedit
uint64_t blood_ui_ime_preedit(uint64_t host, uint8_t *out, uint64_t out_cap) {
    BORROW_SHELL(s, host);
    if (!s || (!out && out_cap > 0uLL)) return 0uLL;
    size_t cap = out_cap > (uint64_t)SIZE_MAX ? SIZE_MAX : (size_t)out_cap;
    AcquireSRWLockShared(&s->mu);
    uint64_t n = (uint64_t)ui_ime_buf_read(&s->ime_preedit, out, cap);
    ReleaseSRWLockShared(&s->mu);
    return n;
}

// 43. blood_ui_ime_commit
uint64_t blood_ui_ime_commit(uint64_t host, uint8_t *out, uint64_t out_cap) {
    BORROW_SHELL(s, host);
    if (!s || (!out && out_cap > 0uLL)) return 0uLL;
    size_t cap = out_cap > (uint64_t)SIZE_MAX ? SIZE_MAX : (size_t)out_cap;
    AcquireSRWLockExclusive(&s->mu);
    uint64_t n = (uint64_t)ui_ime_commit_queue_pop(&s->ime_commits, out, cap);
    ReleaseSRWLockExclusive(&s->mu);
    return n;
}

// 44. blood_ui_watch_fd (unsupported on Windows; returns 0 cleanly)
uint64_t blood_ui_watch_fd(uint64_t host, int32_t fd, uint32_t event_kind) {
    (void)host; (void)fd; (void)event_kind;
    return 0uLL;
}

// 45. blood_ui_rearm_fd (unsupported on Windows; returns 0 cleanly)
uint64_t blood_ui_rearm_fd(uint64_t watch) {
    (void)watch;
    return 0uLL;
}

// 46. blood_ui_unwatch_fd (unsupported on Windows; returns 0 cleanly)
uint64_t blood_ui_unwatch_fd(uint64_t watch) {
    (void)watch;
    return 0uLL;
}

// 47. blood_ui_font_features (unsupported on Windows; returns 0 cleanly)
uint64_t blood_ui_font_features(uint64_t host, uint64_t face, const uint8_t *features, uint64_t features_len) {
    (void)host; (void)face; (void)features; (void)features_len;
    return 0uLL;
}

// blood_ui_show_alert (unsupported on Windows; returns 0 cleanly)
uint64_t blood_ui_show_alert(
    uint64_t host,
    const uint8_t *title, uint64_t title_len,
    const uint8_t *message, uint64_t message_len,
    const uint8_t *confirm, uint64_t confirm_len,
    const uint8_t *cancel, uint64_t cancel_len,
    uint64_t flags
) {
    (void)host; (void)title; (void)title_len; (void)message; (void)message_len;
    (void)confirm; (void)confirm_len; (void)cancel; (void)cancel_len; (void)flags;
    return 0uLL;
}

// 48. blood_ui_wait
void blood_ui_wait(uint64_t wait_ms) {
    if (wait_ms == 0uLL || tl_win_in_live_cb || any_live_inbox_pending() ||
        ui_host_table_for_each(&g_shells, match_scripted_headless, NULL)) {
        return;
    }
    DWORD timeout = wait_ms > 2000uLL ? 2000u : (DWORD)wait_ms;
    HANDLE gw = win_global_wake_event();
    (void)MsgWaitForMultipleObjectsEx(
        gw ? 1u : 0u, gw ? &gw : NULL, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE
    );
    pump_win_messages();
}

// Native DirectWrite caret map for LTR lines; returns 0 on RTL/bidi or over-cap
// lines so pkg/ui/field/offsets.blood falls back to UAX #9 bidi_offsets.
uint64_t blood_ui_field_offsets(uint64_t host, const uint8_t *text, uint64_t len, float size,
                                uint64_t face, const uint64_t *bytes, uint64_t count,
                                float *out, uint64_t cap) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || face > (uint64_t)UINT32_MAX) return 0uLL;
    // Font.measure_key() packs feature bits (0x7ff00) above the 8-bit face slot.
    _Static_assert(UI_FACE_SLOTS == 256u, "8-bit face slot mask requires 256 slots");
    return ui_text_field_offsets(
        ui_gpu_text(s->gpu), effective_scale(s), text, len, size,
        (uint32_t)(face & 255u), bytes, count, out, cap
    );
}

uint64_t blood_ui_clipboard_read(uint64_t host, uint8_t *out, uint64_t cap) {
    return ui_win_clipboard_get_utf8(host, out, cap);
}
uint64_t blood_ui_clipboard_write(uint64_t host, const uint8_t *text, uint64_t len) {
    return ui_win_clipboard_set_utf8(host, text, len) ? 1 : 0;
}
