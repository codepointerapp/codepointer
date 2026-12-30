// Pure C23 Windows UI Automation provider (pkg/ui/win/uia_win.c):
// Bridges UiA11yNode semantic trees submitted via blood_ui_a11y_update into COM
// IRawElementProviderSimple + IRawElementProviderFragment + IRawElementProviderFragmentRoot
// + IInvokeProvider + IValueProvider + IToggleProvider, loading uiautomationcore.dll dynamically so minimal Windows environments
// suffer zero hard import failures.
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
#include <oleauto.h>
#define __UIA_OtherConstants_MODULE_DEFINED__
#include <uiautomationcore.h>
#include <dwmapi.h>
#include <math.h>

// Standard UIA numeric IDs (avoiding <uiautomationclient.h>'s C external-linkage const definitions).
#define UI_UIA_InvokePatternId                  10000
#define UI_UIA_ValuePatternId                   10002
#define UI_UIA_TogglePatternId                  10015
#define UI_UIA_AutomationFocusChangedEventId    20005
#define UI_UIA_ControlTypePropertyId            30003
#define UI_UIA_NamePropertyId                   30005
#define UI_UIA_HasKeyboardFocusPropertyId       30008
#define UI_UIA_IsKeyboardFocusablePropertyId    30009
#define UI_UIA_IsEnabledPropertyId              30010
#define UI_UIA_HelpTextPropertyId               30013
#define UI_UIA_IsControlElementPropertyId       30016
#define UI_UIA_IsContentElementPropertyId       30017
#define UI_UIA_ValueValuePropertyId             30045
#define UI_UIA_ValueIsReadOnlyPropertyId        30046
#define UI_UIA_ToggleStatePropertyId            30086
#define UI_UIA_ProviderDescriptionPropertyId    30107
#define UI_UIA_PositionInSetPropertyId          30152
#define UI_UIA_SizeOfSetPropertyId              30153
#define UI_UIA_EditControlTypeId                50004
#define UI_UIA_ButtonControlTypeId              50000
#define UI_UIA_CheckBoxControlTypeId            50002
#define UI_UIA_ImageControlTypeId               50006
#define UI_UIA_ListItemControlTypeId            50007
#define UI_UIA_ListControlTypeId                50008
#define UI_UIA_RadioButtonControlTypeId         50013
#define UI_UIA_TextControlTypeId                50020
#define UI_UIA_GroupControlTypeId               50026
#define UI_UIA_DataGridControlTypeId            50028
#define UI_UIA_WindowControlTypeId              50032
#define UI_UIA_PaneControlTypeId                50033
#ifndef UIA_E_ELEMENTNOTENABLED
#define UIA_E_ELEMENTNOTENABLED                 ((HRESULT)0x80040200L)
#endif
#ifndef UIA_E_ELEMENTNOTAVAILABLE
#define UIA_E_ELEMENTNOTAVAILABLE               ((HRESULT)0x80040201L)
#endif
#ifndef UIA_E_NOTSUPPORTED
#define UIA_E_NOTSUPPORTED                      ((HRESULT)0x80040204L)
#endif
#ifndef UIA_E_INVALIDOPERATION
#define UIA_E_INVALIDOPERATION                  ((HRESULT)0x80131509L)
#endif
#ifndef UiaAppendRuntimeId
#define UiaAppendRuntimeId                      3
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../ui_ime.h"
#include "ui_win.h"

// Exact UIA IIDs from Windows SDK UIAutomationCore.h (no link dependency on uiautomationcore.lib).
static const GUID UIA_IID_IUnknown =
    { 0x00000000u, 0x0000u, 0x0000u, { 0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u } };
static const GUID UIA_IID_Simple =
    { 0xD6DD68D1u, 0x86FDu, 0x4332u, { 0x86u, 0x66u, 0x9Au, 0xBEu, 0xDEu, 0xA2u, 0xD2u, 0x4Cu } };
static const GUID UIA_IID_Fragment =
    { 0xF7063DA8u, 0x8359u, 0x439Cu, { 0x92u, 0x97u, 0xBBu, 0xC5u, 0x29u, 0x9Au, 0x7Du, 0x87u } };
static const GUID UIA_IID_FragmentRoot =
    { 0x620CE2A5u, 0xAB8Fu, 0x40A9u, { 0x86u, 0xCBu, 0xDEu, 0x3Cu, 0x75u, 0x59u, 0x9Bu, 0x58u } };
static const GUID UIA_IID_Invoke =
    { 0x54FCB24Bu, 0xE18Eu, 0x47A2u, { 0xB4u, 0xD3u, 0xECu, 0xCBu, 0xE7u, 0x75u, 0x99u, 0xA2u } };
static const GUID UIA_IID_Value =
    { 0xC7935180u, 0x6FB3u, 0x4201u, { 0xB1u, 0x74u, 0x7Du, 0xF7u, 0x3Au, 0xDBu, 0xF6u, 0x4Au } };
static const GUID UIA_IID_Toggle =
    { 0x56D00BD0u, 0xC4F4u, 0x433Cu, { 0xA8u, 0x36u, 0x1Au, 0x52u, 0xA5u, 0x7Eu, 0x08u, 0x92u } };

// -----------------------------------------------------------------------------
// Dynamic uiautomationcore.dll loader (zero hard import on minimal Windows)
// -----------------------------------------------------------------------------
typedef LRESULT (WINAPI *PFN_UiaReturnRawElementProvider)(HWND, WPARAM, LPARAM, IRawElementProviderSimple *);
typedef HRESULT (WINAPI *PFN_UiaHostProviderFromHwnd)(HWND, IRawElementProviderSimple **);
typedef HRESULT (WINAPI *PFN_UiaRaiseAutomationEvent)(IRawElementProviderSimple *, EVENTID);
typedef HRESULT (WINAPI *PFN_UiaRaiseAutomationPropertyChangedEvent)(IRawElementProviderSimple *, PROPERTYID, VARIANT, VARIANT);
typedef HRESULT (WINAPI *PFN_UiaRaiseStructureChangedEvent)(IRawElementProviderSimple *, enum StructureChangeType, int *, int);
typedef HRESULT (WINAPI *PFN_UiaRaiseNotificationEvent)(
    IRawElementProviderSimple *, enum NotificationKind, enum NotificationProcessing, BSTR, BSTR
);
typedef BOOL (WINAPI *PFN_UiaClientsAreListening)(void);

typedef struct UiUiaApi {
    HMODULE                        mod;
    PFN_UiaReturnRawElementProvider return_provider;
    PFN_UiaHostProviderFromHwnd     host_from_hwnd;
    PFN_UiaRaiseAutomationEvent     raise_event;
    PFN_UiaRaiseAutomationPropertyChangedEvent raise_property_changed;
    PFN_UiaRaiseStructureChangedEvent          raise_structure_changed;
    PFN_UiaRaiseNotificationEvent   raise_notification;
    PFN_UiaClientsAreListening      clients_listening;
} UiUiaApi;

static INIT_ONCE g_uia_once = INIT_ONCE_STATIC_INIT;
static UiUiaApi  g_uia_api  = { 0 };

static BOOL CALLBACK uia_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    HMODULE m = LoadLibraryExW(L"uiautomationcore.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (m) {
        g_uia_api.mod = m;
        g_uia_api.return_provider    = (PFN_UiaReturnRawElementProvider)(void *)GetProcAddress(m, "UiaReturnRawElementProvider");
        g_uia_api.host_from_hwnd     = (PFN_UiaHostProviderFromHwnd)(void *)GetProcAddress(m, "UiaHostProviderFromHwnd");
        g_uia_api.raise_event        = (PFN_UiaRaiseAutomationEvent)(void *)GetProcAddress(m, "UiaRaiseAutomationEvent");
        g_uia_api.raise_property_changed  = (PFN_UiaRaiseAutomationPropertyChangedEvent)(void *)GetProcAddress(m, "UiaRaiseAutomationPropertyChangedEvent");
        g_uia_api.raise_structure_changed = (PFN_UiaRaiseStructureChangedEvent)(void *)GetProcAddress(m, "UiaRaiseStructureChangedEvent");
        g_uia_api.raise_notification = (PFN_UiaRaiseNotificationEvent)(void *)GetProcAddress(m, "UiaRaiseNotificationEvent");
        g_uia_api.clients_listening  = (PFN_UiaClientsAreListening)(void *)GetProcAddress(m, "UiaClientsAreListening");
    }
    return TRUE;
}

static const UiUiaApi *uia_api(void) {
    InitOnceExecuteOnce(&g_uia_once, uia_init_cb, NULL, NULL);
    return &g_uia_api;
}

static const UiUiaApi *uia_api_if_loaded(void) {
    BOOL pending = FALSE;
    if (InitOnceBeginInitialize(&g_uia_once, INIT_ONCE_CHECK_ONLY, &pending, NULL) && !pending) {
        return &g_uia_api;
    }
    return NULL;
}

// -----------------------------------------------------------------------------
// Refcounted thread-safe semantic tree
// -----------------------------------------------------------------------------
typedef struct UiWinA11yEntry {
    UiA11yNode node;
    wchar_t   *label;
    wchar_t   *value;
    int32_t    parent_ix;   // -1 => direct child of window root
    int32_t    first_child; // -1 => leaf
    int32_t    last_child;  // -1 => leaf
    int32_t    prev_sib;    // -1 => first sibling
    int32_t    next_sib;    // -1 => last sibling
} UiWinA11yEntry;

struct UiWinA11y {
    SRWLOCK           mu;
    LONG              refs;
    HWND              hwnd;
    UiWinA11yActionFn on_action;
    void             *action_ctx;
    float             dpi_scale;
    float             ui_scale;
    bool              detached;
    wchar_t           title[UI_WIN_TITLE_CAP];
    UiWinA11yEntry   *entries;
    uint32_t          len;
    uint32_t          cap;
    // O(1) open-addressed id -> entry index hash table & root child pointers.
    int32_t          *id_hash;
    uint32_t          id_hash_cap;
    int32_t           root_first_child;
    int32_t           root_last_child;
    uint64_t          focus_id;
    bool              has_focus;
};

static void a11y_addref(UiWinA11y *a) {
    if (a) InterlockedIncrement(&a->refs);
}

static void a11y_release(UiWinA11y *a) {
    if (!a) return;
    if (InterlockedDecrement(&a->refs) == 0) {
        for (uint32_t i = 0u; i < a->len; i++) {
            free(a->entries[i].label);
            free(a->entries[i].value);
        }
        free(a->id_hash);
        free(a->entries);
        free(a);
    }
}

static wchar_t *utf8_slice_to_wide(const uint8_t *bytes, uint64_t total, uint32_t at, uint32_t len) {
    if (!bytes || len == 0u) return NULL;
    uint64_t start = (uint64_t)at;
    uint64_t span = (uint64_t)len;
    if (start > total || span > total - start || span > (uint64_t)INT32_MAX) return NULL;
    const uint8_t *p = bytes + start;
    const uint8_t *nul = memchr(p, 0, (size_t)span);
    size_t raw = nul ? (size_t)(nul - p) : (size_t)span;
    size_t valid = ui_utf8_clamp(p, raw, raw);
    if (valid == 0u) return NULL;
    int need = MultiByteToWideChar(CP_UTF8, 0u, (const char *)p, (int)valid, NULL, 0);
    if (need <= 0) return NULL;
    wchar_t *w = calloc((size_t)need + 1u, sizeof(wchar_t));
    if (!w) return NULL;
    int written = MultiByteToWideChar(CP_UTF8, 0u, (const char *)p, (int)valid, w, need);
    if (written <= 0) {
        free(w);
        return NULL;
    }
    w[written] = L'\0';
    return w;
}

// Matches node_simple_get_prop (VT_EMPTY when NULL for non-ValuePattern roles, L"" otherwise).
static bool wstr_eq(const wchar_t *a, const wchar_t *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    return wcscmp(a, b) == 0;
}

static inline uint32_t a11y_id_slot(uint64_t id, uint32_t mask) {
    uint64_t h = (id ^ (id >> 33)) * 0xFF51AFD7ED558CCDuLL;
    h ^= h >> 33;
    return (uint32_t)h & mask;
}

static int32_t find_entry_locked(const UiWinA11y *a, uint64_t id) {
    if (!a || id == 0uLL) return -1;
    if (a->id_hash && a->id_hash_cap > 0u) {
        uint32_t mask = a->id_hash_cap - 1u;
        uint32_t slot = a11y_id_slot(id, mask);
        for (uint32_t probe = 0u; probe < a->id_hash_cap; probe++) {
            int32_t ix = a->id_hash[(slot + probe) & mask];
            if (ix < 0) return -1;
            if ((uint32_t)ix < a->len && a->entries[ix].node.id == id) return ix;
        }
        return -1;
    }
    for (uint32_t i = 0u; i < a->len; i++) {
        if (a->entries[i].node.id == id) return (int32_t)i;
    }
    return -1;
}

static bool a11y_rebuild_hash_locked(UiWinA11y *a, uint32_t min_items) {
    uint32_t need = min_items > a->len ? min_items : a->len;
    uint32_t want = 64u;
    while (want < need * 2u + 1u) {
        if (want > (UINT32_MAX / 2u)) return false;
        want *= 2u;
    }
    if (!a->id_hash || want > a->id_hash_cap) {
        int32_t *next = malloc((size_t)want * sizeof(int32_t));
        if (!next) return false;
        free(a->id_hash);
        a->id_hash = next;
        a->id_hash_cap = want;
    }
    for (uint32_t i = 0u; i < a->id_hash_cap; i++) a->id_hash[i] = -1;
    uint32_t mask = a->id_hash_cap - 1u;
    for (uint32_t i = 0u; i < a->len; i++) {
        uint64_t id = a->entries[i].node.id;
        if (id == 0uLL) continue;
        uint32_t slot = a11y_id_slot(id, mask);
        while (a->id_hash[slot] >= 0) slot = (slot + 1u) & mask;
        a->id_hash[slot] = (int32_t)i;
    }
    return true;
}

static bool a11y_insert_hash_locked(UiWinA11y *a, uint64_t id, int32_t ix) {
    if (!a->id_hash || (a->len + 1u) * 2u >= a->id_hash_cap) {
        return a11y_rebuild_hash_locked(a, a->len + 1u);
    }
    uint32_t mask = a->id_hash_cap - 1u;
    uint32_t slot = a11y_id_slot(id, mask);
    while (a->id_hash[slot] >= 0) slot = (slot + 1u) & mask;
    a->id_hash[slot] = ix;
    return true;
}

// Rebuilds the O(1) id -> ix table and {parent_ix, first_child, last_child, prev_sib, next_sib}
// sibling/child links in one O(N) pass at the end of ui_win_a11y_update.
static bool a11y_rebuild_links_locked(UiWinA11y *a) {
    if (!a11y_rebuild_hash_locked(a, a->len)) return false;
    a->root_first_child = -1;
    a->root_last_child = -1;
    for (uint32_t i = 0u; i < a->len; i++) {
        UiWinA11yEntry *e = &a->entries[i];
        e->parent_ix = -1;
        e->first_child = -1;
        e->last_child = -1;
        e->prev_sib = -1;
        e->next_sib = -1;
    }
    for (uint32_t i = 0u; i < a->len; i++) {
        UiWinA11yEntry *e = &a->entries[i];
        int32_t pix = -1;
        if (e->node.parent != 0uLL) {
            int32_t found = find_entry_locked(a, e->node.parent);
            if (found >= 0 && found != (int32_t)i) {
                // Guard against parent cycles (e.g. A -> B -> A): walk already-linked ancestors
                // with a bounded step counter so cyclic parent IDs detach to root instead of looping.
                bool cyclic = false;
                int32_t cur = found;
                for (uint32_t steps = 0u; cur >= 0 && steps < a->len; steps++) {
                    if (cur == (int32_t)i) {
                        cyclic = true;
                        break;
                    }
                    cur = a->entries[cur].parent_ix;
                }
                if (cur >= 0) cyclic = true;
                if (!cyclic) pix = found;
            }
        }
        e->parent_ix = pix;
        int32_t *p_first = (pix < 0) ? &a->root_first_child : &a->entries[pix].first_child;
        int32_t *p_last  = (pix < 0) ? &a->root_last_child  : &a->entries[pix].last_child;
        if (*p_last < 0) {
            *p_first = (int32_t)i;
            *p_last = (int32_t)i;
        } else {
            a->entries[*p_last].next_sib = (int32_t)i;
            e->prev_sib = *p_last;
            *p_last = (int32_t)i;
        }
    }
    return true;
}

static float a11y_eff_scale_locked(const UiWinA11y *a) {
    float ds = (a && a->dpi_scale > 0.0f) ? a->dpi_scale : 1.0f;
    float us = (a && a->ui_scale > 0.0f) ? a->ui_scale : 1.0f;
    return ds * us;
}

// Accumulates parent-relative UiA11yNode origins into window-logical coordinates.
// a11y_rebuild_links_locked guarantees parent_ix is acyclic; steps < a->len bounds the walk.
static void a11y_abs_origin_locked(const UiWinA11y *a, int32_t ix, double *out_x, double *out_y) {
    double ax = 0.0;
    double ay = 0.0;
    int32_t cur = ix;
    for (uint32_t steps = 0u; cur >= 0 && (uint32_t)cur < a->len && steps < a->len; steps++) {
        const UiA11yNode *n = &a->entries[cur].node;
        if (isfinite(n->x)) ax += (double)n->x;
        if (isfinite(n->y)) ay += (double)n->y;
        cur = a->entries[cur].parent_ix;
    }
    *out_x = ax;
    *out_y = ay;
}

static LONG role_to_uia_control_type(uint8_t role) {
    switch (role) {
        case UI_A11Y_ROLE_GROUP:       return UI_UIA_GroupControlTypeId;
        case UI_A11Y_ROLE_GRID:        return UI_UIA_DataGridControlTypeId;
        case UI_A11Y_ROLE_SCROLL_VIEW: return UI_UIA_PaneControlTypeId;
        case UI_A11Y_ROLE_LIST:        return UI_UIA_ListControlTypeId;
        case UI_A11Y_ROLE_LIST_ITEM:   return UI_UIA_ListItemControlTypeId;
        case UI_A11Y_ROLE_HEADING:     return UI_UIA_TextControlTypeId;
        case UI_A11Y_ROLE_LABEL:       return UI_UIA_TextControlTypeId;
        case UI_A11Y_ROLE_BUTTON:      return UI_UIA_ButtonControlTypeId;
        case UI_A11Y_ROLE_TEXT_FIELD:  return UI_UIA_EditControlTypeId;
        case UI_A11Y_ROLE_SWITCH:      return UI_UIA_CheckBoxControlTypeId;
        case UI_A11Y_ROLE_DIALOG:      return UI_UIA_WindowControlTypeId;
        case UI_A11Y_ROLE_EMBED:        return UI_UIA_PaneControlTypeId;
        case UI_A11Y_ROLE_RADIO_BUTTON: return UI_UIA_RadioButtonControlTypeId;
        case UI_A11Y_ROLE_IMAGE:        return UI_UIA_ImageControlTypeId;
        default:                        return UI_UIA_PaneControlTypeId;
    }
}

// Switches expose IToggleProvider and keep IInvokeProvider so callers that only dispatch
// InvokePattern (without a TogglePattern fallback) continue to activate them.
static bool role_is_invokable(uint8_t role) {
    return role == UI_A11Y_ROLE_BUTTON
        || role == UI_A11Y_ROLE_LIST_ITEM
        || role == UI_A11Y_ROLE_SWITCH
        || role == UI_A11Y_ROLE_RADIO_BUTTON;
}

static bool role_is_focusable(uint8_t role) {
    return role == UI_A11Y_ROLE_BUTTON
        || role == UI_A11Y_ROLE_TEXT_FIELD
        || role == UI_A11Y_ROLE_SWITCH
        || role == UI_A11Y_ROLE_LIST_ITEM
        || role == UI_A11Y_ROLE_EMBED
        || role == UI_A11Y_ROLE_RADIO_BUTTON;
}

static bool role_is_value_role(uint8_t role) {
    return role == UI_A11Y_ROLE_LABEL
        || role == UI_A11Y_ROLE_HEADING
        || role == UI_A11Y_ROLE_LIST_ITEM;
}

static bool role_supports_value(uint8_t role) {
    return role == UI_A11Y_ROLE_TEXT_FIELD;
}

static bool role_supports_toggle(uint8_t role) {
    return role == UI_A11Y_ROLE_SWITCH;
}

// UiWinA11yActionFn / WindowHost carry only (action, node_id) with no text payload, so
// ValuePattern cannot mutate values yet; switch to (flags & UI_A11Y_FLAG_READ_ONLY) != 0u
// (and emit UI_UIA_ValueIsReadOnlyPropertyId changes) once a host set-value callback lands.
static bool value_is_read_only(uint8_t flags) {
    (void)flags;
    return true;
}

// ToggleState_Off == 0, ToggleState_On == 1, ToggleState_Indeterminate == 2.
static LONG switch_toggle_state(uint8_t flags, const wchar_t *value) {
    if ((flags & UI_A11Y_FLAG_CHECKED) != 0u) return 1;
    if (value && wcscmp(value, L"mixed") == 0) return 2;
    return 0;
}

static HRESULT a11y_dispatch_action_if(UiWinA11y *a, uint32_t action, uint64_t node_id, bool (*pred)(uint8_t)) {
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    AcquireSRWLockShared(&a->mu);
    if (a->detached) {
        ReleaseSRWLockShared(&a->mu);
        return UIA_E_ELEMENTNOTAVAILABLE;
    }
    int32_t ix = find_entry_locked(a, node_id);
    if (ix < 0) {
        ReleaseSRWLockShared(&a->mu);
        return UIA_E_ELEMENTNOTAVAILABLE;
    }
    if (pred && !pred(a->entries[ix].node.role)) {
        ReleaseSRWLockShared(&a->mu);
        return UIA_E_NOTSUPPORTED;
    }
    if ((a->entries[ix].node.flags & UI_A11Y_FLAG_DISABLED) != 0u) {
        ReleaseSRWLockShared(&a->mu);
        return UIA_E_ELEMENTNOTENABLED;
    }
    if (action == UI_A11Y_ACT_PRESS && role_supports_toggle(a->entries[ix].node.role) &&
        (a->entries[ix].node.flags & UI_A11Y_FLAG_READ_ONLY) != 0u) {
        ReleaseSRWLockShared(&a->mu);
        return UIA_E_INVALIDOPERATION;
    }
    // Hold SRWLockShared(&a->mu) across on_action so ui_win_a11y_destroy's Exclusive lock
    // drains any in-flight MTA UIA callback before WinShell teardown frees action_ctx.
    if (a->on_action) {
        a->on_action(a->action_ctx, action, node_id);
    }
    ReleaseSRWLockShared(&a->mu);
    return S_OK;
}

static HRESULT a11y_dispatch_action(UiWinA11y *a, uint32_t action, uint64_t node_id) {
    return a11y_dispatch_action_if(a, action, node_id, NULL);
}

// -----------------------------------------------------------------------------
// COM provider types & factory forward declarations
// -----------------------------------------------------------------------------
typedef struct UiWinUiaRoot {
    IRawElementProviderSimple       simple;
    IRawElementProviderFragment     frag;
    IRawElementProviderFragmentRoot root;
    LONG                            refs;
    UiWinA11y                      *tree;
} UiWinUiaRoot;

typedef struct UiWinUiaNode {
    IRawElementProviderSimple   simple;
    IRawElementProviderFragment frag;
    IInvokeProvider             invoke;
    IValueProvider              value;
    IToggleProvider             toggle;
    LONG                        refs;
    UiWinA11y                  *tree;
    uint64_t                    node_id;
} UiWinUiaNode;

static UiWinUiaRoot *uia_root_create(UiWinA11y *tree);
static UiWinUiaNode *uia_node_create(UiWinA11y *tree, uint64_t node_id);

#define CONTAINER_OF(ptr, Type, member) \
    ((Type *)((uint8_t *)(ptr) - offsetof(Type, member)))

// -----------------------------------------------------------------------------
// Root COM provider: IRawElementProviderSimple + Fragment + FragmentRoot
// -----------------------------------------------------------------------------

static HRESULT root_qi_impl(UiWinUiaRoot *self, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (IsEqualIID(riid, &UIA_IID_IUnknown) || IsEqualIID(riid, &UIA_IID_Simple)) {
        *ppv = &self->simple;
    } else if (IsEqualIID(riid, &UIA_IID_Fragment)) {
        *ppv = &self->frag;
    } else if (IsEqualIID(riid, &UIA_IID_FragmentRoot)) {
        *ppv = &self->root;
    } else {
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&self->refs);
    return S_OK;
}

static ULONG root_addref_impl(UiWinUiaRoot *self) {
    return (ULONG)InterlockedIncrement(&self->refs);
}

static ULONG root_release_impl(UiWinUiaRoot *self) {
    ULONG n = (ULONG)InterlockedDecrement(&self->refs);
    if (n == 0u) {
        a11y_release(self->tree);
        free(self);
    }
    return n;
}

// --- Root: IRawElementProviderSimple ---
static HRESULT STDMETHODCALLTYPE root_simple_qi(IRawElementProviderSimple *p, REFIID riid, void **ppv) {
    return root_qi_impl(CONTAINER_OF(p, UiWinUiaRoot, simple), riid, ppv);
}
static ULONG STDMETHODCALLTYPE root_simple_addref(IRawElementProviderSimple *p) {
    return root_addref_impl(CONTAINER_OF(p, UiWinUiaRoot, simple));
}
static ULONG STDMETHODCALLTYPE root_simple_release(IRawElementProviderSimple *p) {
    return root_release_impl(CONTAINER_OF(p, UiWinUiaRoot, simple));
}
static HRESULT STDMETHODCALLTYPE root_simple_get_opts(IRawElementProviderSimple *p, enum ProviderOptions *pRetVal) {
    (void)p;
    if (!pRetVal) return E_POINTER;
    *pRetVal = (enum ProviderOptions)(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE root_simple_get_pattern(IRawElementProviderSimple *p, PATTERNID patternId, IUnknown **pRetVal) {
    (void)p; (void)patternId;
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE root_simple_get_prop(IRawElementProviderSimple *p, PROPERTYID propId, VARIANT *pRetVal) {
    if (!pRetVal) return E_POINTER;
    VariantInit(pRetVal);
    UiWinUiaRoot *self = CONTAINER_OF(p, UiWinUiaRoot, simple);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    AcquireSRWLockShared(&a->mu);
    bool detached = a->detached;
    if (!detached) {
        switch (propId) {
            case UI_UIA_ControlTypePropertyId:
                pRetVal->vt = VT_I4;
                pRetVal->lVal = UI_UIA_WindowControlTypeId;
                break;
            case UI_UIA_NamePropertyId:
                pRetVal->vt = VT_BSTR;
                pRetVal->bstrVal = SysAllocString(a->title);
                break;
            case UI_UIA_IsContentElementPropertyId:
            case UI_UIA_IsControlElementPropertyId:
            case UI_UIA_IsEnabledPropertyId:
                pRetVal->vt = VT_BOOL;
                pRetVal->boolVal = VARIANT_TRUE;
                break;
            case UI_UIA_HasKeyboardFocusPropertyId:
                // Override the host HWND provider while a child holds focus so UIA never reports
                // both the window root and the focused control as having keyboard focus. When no
                // child is focused, leave VT_EMPTY so the host HWND provider answers normally.
                if (a->has_focus && a->focus_id != 0uLL && find_entry_locked(a, a->focus_id) >= 0) {
                    pRetVal->vt = VT_BOOL;
                    pRetVal->boolVal = VARIANT_FALSE;
                }
                break;
            case UI_UIA_ProviderDescriptionPropertyId:
                pRetVal->vt = VT_BSTR;
                pRetVal->bstrVal = SysAllocString(L"Blood UI Native UIA Provider");
                break;
            default:
                break;
        }
    }
    ReleaseSRWLockShared(&a->mu);
    return detached ? UIA_E_ELEMENTNOTAVAILABLE : S_OK;
}
static HRESULT STDMETHODCALLTYPE root_simple_get_host(IRawElementProviderSimple *p, IRawElementProviderSimple **pRetVal) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    UiWinUiaRoot *self = CONTAINER_OF(p, UiWinUiaRoot, simple);
    UiWinA11y *a = self->tree;
    if (!a) return S_OK;
    HWND hwnd = NULL;
    AcquireSRWLockShared(&a->mu);
    if (!a->detached) hwnd = a->hwnd;
    ReleaseSRWLockShared(&a->mu);
    if (!hwnd) return S_OK;
    const UiUiaApi *api = uia_api();
    if (!api->host_from_hwnd) return S_OK;
    return api->host_from_hwnd(hwnd, pRetVal);
}

// --- Root: IRawElementProviderFragment ---
static HRESULT STDMETHODCALLTYPE root_frag_qi(IRawElementProviderFragment *p, REFIID riid, void **ppv) {
    return root_qi_impl(CONTAINER_OF(p, UiWinUiaRoot, frag), riid, ppv);
}
static ULONG STDMETHODCALLTYPE root_frag_addref(IRawElementProviderFragment *p) {
    return root_addref_impl(CONTAINER_OF(p, UiWinUiaRoot, frag));
}
static ULONG STDMETHODCALLTYPE root_frag_release(IRawElementProviderFragment *p) {
    return root_release_impl(CONTAINER_OF(p, UiWinUiaRoot, frag));
}
static HRESULT STDMETHODCALLTYPE root_frag_navigate(
    IRawElementProviderFragment *p, enum NavigateDirection dir, IRawElementProviderFragment **pRetVal
) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    UiWinUiaRoot *self = CONTAINER_OF(p, UiWinUiaRoot, frag);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    uint64_t target_id = 0uLL;
    AcquireSRWLockShared(&a->mu);
    bool detached = a->detached;
    if (!detached) {
        if (dir == NavigateDirection_FirstChild && a->root_first_child >= 0) {
            target_id = a->entries[a->root_first_child].node.id;
        } else if (dir == NavigateDirection_LastChild && a->root_last_child >= 0) {
            target_id = a->entries[a->root_last_child].node.id;
        }
    }
    ReleaseSRWLockShared(&a->mu);
    if (detached) return UIA_E_ELEMENTNOTAVAILABLE;
    if (target_id != 0uLL) {
        UiWinUiaNode *child = uia_node_create(a, target_id);
        if (!child) return E_OUTOFMEMORY;
        *pRetVal = &child->frag;
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE root_frag_runtime_id(IRawElementProviderFragment *p, SAFEARRAY **pRetVal) {
    (void)p;
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL; // Host HWND provider supplies the root runtime ID.
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE root_frag_bounds(IRawElementProviderFragment *p, struct UiaRect *pRetVal) {
    if (!pRetVal) return E_POINTER;
    memset(pRetVal, 0, sizeof(*pRetVal));
    UiWinUiaRoot *self = CONTAINER_OF(p, UiWinUiaRoot, frag);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    HWND hwnd = NULL;
    AcquireSRWLockShared(&a->mu);
    bool detached = a->detached;
    hwnd = a->hwnd;
    ReleaseSRWLockShared(&a->mu);
    if (detached) return UIA_E_ELEMENTNOTAVAILABLE;
    if (hwnd) {
        RECT wr = { 0 };
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, (DWORD)sizeof(wr)))
            || GetWindowRect(hwnd, &wr)) {
            pRetVal->left = (double)wr.left;
            pRetVal->top = (double)wr.top;
            pRetVal->width = (double)(wr.right - wr.left);
            pRetVal->height = (double)(wr.bottom - wr.top);
        }
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE root_frag_embedded_roots(IRawElementProviderFragment *p, SAFEARRAY **pRetVal) {
    (void)p;
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE root_frag_set_focus(IRawElementProviderFragment *p) {
    (void)p;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE root_frag_get_root(IRawElementProviderFragment *p, IRawElementProviderFragmentRoot **pRetVal) {
    if (!pRetVal) return E_POINTER;
    UiWinUiaRoot *self = CONTAINER_OF(p, UiWinUiaRoot, frag);
    InterlockedIncrement(&self->refs);
    *pRetVal = &self->root;
    return S_OK;
}

// --- Root: IRawElementProviderFragmentRoot ---
static HRESULT STDMETHODCALLTYPE root_froot_qi(IRawElementProviderFragmentRoot *p, REFIID riid, void **ppv) {
    return root_qi_impl(CONTAINER_OF(p, UiWinUiaRoot, root), riid, ppv);
}
static ULONG STDMETHODCALLTYPE root_froot_addref(IRawElementProviderFragmentRoot *p) {
    return root_addref_impl(CONTAINER_OF(p, UiWinUiaRoot, root));
}
static ULONG STDMETHODCALLTYPE root_froot_release(IRawElementProviderFragmentRoot *p) {
    return root_release_impl(CONTAINER_OF(p, UiWinUiaRoot, root));
}
static HRESULT STDMETHODCALLTYPE root_froot_from_point(
    IRawElementProviderFragmentRoot *p, double x, double y, IRawElementProviderFragment **pRetVal
) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    UiWinUiaRoot *self = CONTAINER_OF(p, UiWinUiaRoot, root);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    uint64_t hit_id = 0uLL;
    AcquireSRWLockShared(&a->mu);
    bool detached = a->detached;
    if (!detached) {
        double lx = x;
        double ly = y;
        float es = a11y_eff_scale_locked(a);
        if (a->hwnd) {
            POINT pt = { (LONG)llround(x), (LONG)llround(y) };
            ScreenToClient(a->hwnd, &pt);
            lx = (double)pt.x / (double)es;
            ly = (double)pt.y / (double)es;
        }
        // Prefer deepest (smallest area / last painted) node containing (lx, ly).
        bool found_hit = false;
        double best_area = 0.0;
        for (uint32_t i = 0u; i < a->len; i++) {
            const UiA11yNode *n = &a->entries[i].node;
            if (!isfinite(n->w) || !isfinite(n->h) || n->w <= 0.0f || n->h <= 0.0f) continue;
            double ax = 0.0, ay = 0.0;
            a11y_abs_origin_locked(a, (int32_t)i, &ax, &ay);
            if (!isfinite(ax) || !isfinite(ay)) continue;
            if (lx >= ax && lx <= ax + (double)n->w
                && ly >= ay && ly <= ay + (double)n->h) {
                double area = (double)n->w * (double)n->h;
                if (!found_hit || area <= best_area) {
                    found_hit = true;
                    best_area = area;
                    hit_id = n->id;
                }
            }
        }
    }
    ReleaseSRWLockShared(&a->mu);
    if (detached) return UIA_E_ELEMENTNOTAVAILABLE;
    if (hit_id != 0uLL) {
        UiWinUiaNode *node = uia_node_create(a, hit_id);
        if (!node) return E_OUTOFMEMORY;
        *pRetVal = &node->frag;
    } else {
        InterlockedIncrement(&self->refs);
        *pRetVal = &self->frag;
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE root_froot_get_focus(
    IRawElementProviderFragmentRoot *p, IRawElementProviderFragment **pRetVal
) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    UiWinUiaRoot *self = CONTAINER_OF(p, UiWinUiaRoot, root);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    uint64_t fid = 0uLL;
    AcquireSRWLockShared(&a->mu);
    bool detached = a->detached;
    if (!detached && a->has_focus && a->focus_id != 0uLL && find_entry_locked(a, a->focus_id) >= 0) {
        fid = a->focus_id;
    }
    ReleaseSRWLockShared(&a->mu);
    if (detached) return UIA_E_ELEMENTNOTAVAILABLE;
    if (fid != 0uLL) {
        UiWinUiaNode *node = uia_node_create(a, fid);
        if (!node) return E_OUTOFMEMORY;
        *pRetVal = &node->frag;
    }
    return S_OK;
}

static const IRawElementProviderSimpleVtbl g_root_simple_vtbl = {
    .QueryInterface = root_simple_qi,
    .AddRef = root_simple_addref,
    .Release = root_simple_release,
    .get_ProviderOptions = root_simple_get_opts,
    .GetPatternProvider = root_simple_get_pattern,
    .GetPropertyValue = root_simple_get_prop,
    .get_HostRawElementProvider = root_simple_get_host,
};

static const IRawElementProviderFragmentVtbl g_root_frag_vtbl = {
    .QueryInterface = root_frag_qi,
    .AddRef = root_frag_addref,
    .Release = root_frag_release,
    .Navigate = root_frag_navigate,
    .GetRuntimeId = root_frag_runtime_id,
    .get_BoundingRectangle = root_frag_bounds,
    .GetEmbeddedFragmentRoots = root_frag_embedded_roots,
    .SetFocus = root_frag_set_focus,
    .get_FragmentRoot = root_frag_get_root,
};

static const IRawElementProviderFragmentRootVtbl g_root_froot_vtbl = {
    .QueryInterface = root_froot_qi,
    .AddRef = root_froot_addref,
    .Release = root_froot_release,
    .ElementProviderFromPoint = root_froot_from_point,
    .GetFocus = root_froot_get_focus,
};

static UiWinUiaRoot *uia_root_create(UiWinA11y *tree) {
    if (!tree) return NULL;
    UiWinUiaRoot *r = calloc(1u, sizeof(UiWinUiaRoot));
    if (!r) return NULL;
    r->simple.lpVtbl = (IRawElementProviderSimpleVtbl *)&g_root_simple_vtbl;
    r->frag.lpVtbl = (IRawElementProviderFragmentVtbl *)&g_root_frag_vtbl;
    r->root.lpVtbl = (IRawElementProviderFragmentRootVtbl *)&g_root_froot_vtbl;
    r->refs = 1;
    a11y_addref(tree);
    r->tree = tree;
    return r;
}

// -----------------------------------------------------------------------------
// Child Node COM provider: Simple + Fragment + Invoke + Value + Toggle
// -----------------------------------------------------------------------------

static bool node_role_matches(UiWinUiaNode *self, bool (*pred)(uint8_t)) {
    UiWinA11y *a = self->tree;
    if (!a) return false;
    bool match = false;
    AcquireSRWLockShared(&a->mu);
    if (!a->detached) {
        int32_t ix = find_entry_locked(a, self->node_id);
        if (ix >= 0) match = pred(a->entries[ix].node.role);
    }
    ReleaseSRWLockShared(&a->mu);
    return match;
}

static HRESULT node_qi_impl(UiWinUiaNode *self, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (IsEqualIID(riid, &UIA_IID_IUnknown) || IsEqualIID(riid, &UIA_IID_Simple)) {
        *ppv = &self->simple;
    } else if (IsEqualIID(riid, &UIA_IID_Fragment)) {
        *ppv = &self->frag;
    } else if (IsEqualIID(riid, &UIA_IID_Invoke) && node_role_matches(self, role_is_invokable)) {
        *ppv = &self->invoke;
    } else if (IsEqualIID(riid, &UIA_IID_Value) && node_role_matches(self, role_supports_value)) {
        *ppv = &self->value;
    } else if (IsEqualIID(riid, &UIA_IID_Toggle) && node_role_matches(self, role_supports_toggle)) {
        *ppv = &self->toggle;
    } else {
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&self->refs);
    return S_OK;
}

static ULONG node_addref_impl(UiWinUiaNode *self) {
    return (ULONG)InterlockedIncrement(&self->refs);
}

static ULONG node_release_impl(UiWinUiaNode *self) {
    ULONG n = (ULONG)InterlockedDecrement(&self->refs);
    if (n == 0u) {
        a11y_release(self->tree);
        free(self);
    }
    return n;
}

// --- Node: IRawElementProviderSimple ---
static HRESULT STDMETHODCALLTYPE node_simple_qi(IRawElementProviderSimple *p, REFIID riid, void **ppv) {
    return node_qi_impl(CONTAINER_OF(p, UiWinUiaNode, simple), riid, ppv);
}
static ULONG STDMETHODCALLTYPE node_simple_addref(IRawElementProviderSimple *p) {
    return node_addref_impl(CONTAINER_OF(p, UiWinUiaNode, simple));
}
static ULONG STDMETHODCALLTYPE node_simple_release(IRawElementProviderSimple *p) {
    return node_release_impl(CONTAINER_OF(p, UiWinUiaNode, simple));
}
static HRESULT STDMETHODCALLTYPE node_simple_get_opts(IRawElementProviderSimple *p, enum ProviderOptions *pRetVal) {
    (void)p;
    if (!pRetVal) return E_POINTER;
    *pRetVal = (enum ProviderOptions)(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE node_simple_get_pattern(IRawElementProviderSimple *p, PATTERNID patternId, IUnknown **pRetVal) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, simple);
    if (patternId == UI_UIA_InvokePatternId && node_role_matches(self, role_is_invokable)) {
        InterlockedIncrement(&self->refs);
        *pRetVal = (IUnknown *)&self->invoke;
    } else if (patternId == UI_UIA_ValuePatternId && node_role_matches(self, role_supports_value)) {
        InterlockedIncrement(&self->refs);
        *pRetVal = (IUnknown *)&self->value;
    } else if (patternId == UI_UIA_TogglePatternId && node_role_matches(self, role_supports_toggle)) {
        InterlockedIncrement(&self->refs);
        *pRetVal = (IUnknown *)&self->toggle;
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE node_simple_get_prop(IRawElementProviderSimple *p, PROPERTYID propId, VARIANT *pRetVal) {
    if (!pRetVal) return E_POINTER;
    VariantInit(pRetVal);
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, simple);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    AcquireSRWLockShared(&a->mu);
    bool ok = false;
    HRESULT hr = S_OK;
    if (!a->detached) {
        int32_t ix = find_entry_locked(a, self->node_id);
        if (ix >= 0) {
            ok = true;
            const UiWinA11yEntry *e = &a->entries[ix];
            const UiA11yNode *n = &e->node;
            bool enabled = (n->flags & UI_A11Y_FLAG_DISABLED) == 0u;
            switch (propId) {
                case UI_UIA_ControlTypePropertyId:
                    pRetVal->vt = VT_I4;
                    pRetVal->lVal = role_to_uia_control_type(n->role);
                    break;
                case UI_UIA_NamePropertyId:
                    if (e->label) {
                        pRetVal->vt = VT_BSTR;
                        pRetVal->bstrVal = SysAllocString(e->label);
                    }
                    break;
                case UI_UIA_ValueValuePropertyId:
                    if (e->value || role_supports_value(n->role)) {
                        BSTR vb = SysAllocString(e->value ? e->value : L"");
                        if (!vb) {
                            hr = E_OUTOFMEMORY;
                            break;
                        }
                        pRetVal->vt = VT_BSTR;
                        pRetVal->bstrVal = vb;
                    }
                    break;
                case UI_UIA_ValueIsReadOnlyPropertyId:
                    if (role_supports_value(n->role)) {
                        pRetVal->vt = VT_BOOL;
                        pRetVal->boolVal = value_is_read_only(n->flags) ? VARIANT_TRUE : VARIANT_FALSE;
                    }
                    break;
                case UI_UIA_ToggleStatePropertyId:
                    if (role_supports_toggle(n->role)) {
                        pRetVal->vt = VT_I4;
                        pRetVal->lVal = switch_toggle_state(n->flags, e->value);
                    }
                    break;
                case UI_UIA_HelpTextPropertyId:
                    // Do not duplicate ValueValue or a switch's "mixed" toggle state into HelpText.
                    if (e->value && !role_is_value_role(n->role) && !role_supports_value(n->role) &&
                        !(n->role == UI_A11Y_ROLE_SWITCH && wcscmp(e->value, L"mixed") == 0) &&
                        (!e->label || wcscmp(e->label, e->value) != 0)) {
                        pRetVal->vt = VT_BSTR;
                        pRetVal->bstrVal = SysAllocString(e->value);
                    }
                    break;
                case UI_UIA_IsEnabledPropertyId:
                    pRetVal->vt = VT_BOOL;
                    pRetVal->boolVal = enabled ? VARIANT_TRUE : VARIANT_FALSE;
                    break;
                case UI_UIA_HasKeyboardFocusPropertyId:
                    pRetVal->vt = VT_BOOL;
                    pRetVal->boolVal = (a->has_focus && a->focus_id == n->id) ? VARIANT_TRUE : VARIANT_FALSE;
                    break;
                case UI_UIA_IsKeyboardFocusablePropertyId: {
                    bool has_kbd_focus = a->has_focus && a->focus_id == n->id;
                    bool focusable = enabled && (role_is_focusable(n->role)
                        || (n->flags & UI_A11Y_FLAG_SELECTABLE) != 0u
                        || has_kbd_focus);
                    pRetVal->vt = VT_BOOL;
                    pRetVal->boolVal = focusable ? VARIANT_TRUE : VARIANT_FALSE;
                    break;
                }
                case UI_UIA_IsContentElementPropertyId:
                case UI_UIA_IsControlElementPropertyId:
                    pRetVal->vt = VT_BOOL;
                    pRetVal->boolVal = VARIANT_TRUE;
                    break;
                case UI_UIA_PositionInSetPropertyId:
                    if (n->set_size > 0u) {
                        pRetVal->vt = VT_I4;
                        pRetVal->lVal = (LONG)n->pos_in_set;
                    }
                    break;
                case UI_UIA_SizeOfSetPropertyId:
                    if (n->set_size > 0u) {
                        pRetVal->vt = VT_I4;
                        pRetVal->lVal = (LONG)n->set_size;
                    }
                    break;
                default:
                    break;
            }
        }
    }
    ReleaseSRWLockShared(&a->mu);
    return ok ? hr : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT STDMETHODCALLTYPE node_simple_get_host(IRawElementProviderSimple *p, IRawElementProviderSimple **pRetVal) {
    (void)p;
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    return S_OK;
}

// --- Node: IRawElementProviderFragment ---
static HRESULT STDMETHODCALLTYPE node_frag_qi(IRawElementProviderFragment *p, REFIID riid, void **ppv) {
    return node_qi_impl(CONTAINER_OF(p, UiWinUiaNode, frag), riid, ppv);
}
static ULONG STDMETHODCALLTYPE node_frag_addref(IRawElementProviderFragment *p) {
    return node_addref_impl(CONTAINER_OF(p, UiWinUiaNode, frag));
}
static ULONG STDMETHODCALLTYPE node_frag_release(IRawElementProviderFragment *p) {
    return node_release_impl(CONTAINER_OF(p, UiWinUiaNode, frag));
}
static HRESULT STDMETHODCALLTYPE node_frag_navigate(
    IRawElementProviderFragment *p, enum NavigateDirection dir, IRawElementProviderFragment **pRetVal
) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, frag);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    bool return_root = false;
    bool found_self = false;
    uint64_t target_id = 0uLL;
    AcquireSRWLockShared(&a->mu);
    if (!a->detached) {
        int32_t ix = find_entry_locked(a, self->node_id);
        if (ix >= 0) {
            found_self = true;
            const UiWinA11yEntry *e = &a->entries[ix];
            switch (dir) {
                case NavigateDirection_Parent:
                    if (e->parent_ix < 0) return_root = true;
                    else target_id = a->entries[e->parent_ix].node.id;
                    break;
                case NavigateDirection_FirstChild:
                    if (e->first_child >= 0) target_id = a->entries[e->first_child].node.id;
                    break;
                case NavigateDirection_LastChild:
                    if (e->last_child >= 0) target_id = a->entries[e->last_child].node.id;
                    break;
                case NavigateDirection_NextSibling:
                    if (e->next_sib >= 0) target_id = a->entries[e->next_sib].node.id;
                    break;
                case NavigateDirection_PreviousSibling:
                    if (e->prev_sib >= 0) target_id = a->entries[e->prev_sib].node.id;
                    break;
                default:
                    break;
            }
        }
    }
    ReleaseSRWLockShared(&a->mu);
    if (!found_self) return UIA_E_ELEMENTNOTAVAILABLE;
    if (return_root) {
        UiWinUiaRoot *r = uia_root_create(a);
        if (!r) return E_OUTOFMEMORY;
        *pRetVal = &r->frag;
    } else if (target_id != 0uLL) {
        UiWinUiaNode *n = uia_node_create(a, target_id);
        if (!n) return E_OUTOFMEMORY;
        *pRetVal = &n->frag;
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE node_frag_runtime_id(IRawElementProviderFragment *p, SAFEARRAY **pRetVal) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, frag);
    SAFEARRAY *sa = SafeArrayCreateVector(VT_I4, 0, 3u);
    if (!sa) return E_OUTOFMEMORY;
    int ids[3] = {
        UiaAppendRuntimeId,
        (int)(self->node_id & 0xFFFFFFFFuLL),
        (int)(self->node_id >> 32),
    };
    for (LONG i = 0; i < 3; i++) {
        HRESULT hr = SafeArrayPutElement(sa, &i, &ids[i]);
        if (FAILED(hr)) {
            SafeArrayDestroy(sa);
            return hr;
        }
    }
    *pRetVal = sa;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE node_frag_bounds(IRawElementProviderFragment *p, struct UiaRect *pRetVal) {
    if (!pRetVal) return E_POINTER;
    memset(pRetVal, 0, sizeof(*pRetVal));
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, frag);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    bool ok = false;
    AcquireSRWLockShared(&a->mu);
    if (!a->detached) {
        int32_t ix = find_entry_locked(a, self->node_id);
        if (ix >= 0) {
            ok = true;
            const UiA11yNode *n = &a->entries[ix].node;
            double ax = 0.0, ay = 0.0;
            a11y_abs_origin_locked(a, ix, &ax, &ay);
            float es = a11y_eff_scale_locked(a);
            double px = ax * (double)es;
            double py = ay * (double)es;
            double pw = (isfinite(n->w) && n->w > 0.0f) ? (double)n->w * (double)es : 0.0;
            double ph = (isfinite(n->h) && n->h > 0.0f) ? (double)n->h * (double)es : 0.0;
            if (a->hwnd && isfinite(px) && isfinite(py)) {
                POINT tl = { (LONG)llround(px), (LONG)llround(py) };
                ClientToScreen(a->hwnd, &tl);
                px = (double)tl.x;
                py = (double)tl.y;
            }
            pRetVal->left = px;
            pRetVal->top = py;
            pRetVal->width = pw;
            pRetVal->height = ph;
        }
    }
    ReleaseSRWLockShared(&a->mu);
    return ok ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT STDMETHODCALLTYPE node_frag_embedded_roots(IRawElementProviderFragment *p, SAFEARRAY **pRetVal) {
    (void)p;
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE node_frag_set_focus(IRawElementProviderFragment *p) {
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, frag);
    return a11y_dispatch_action(self->tree, UI_A11Y_ACT_FOCUS, self->node_id);
}
static HRESULT STDMETHODCALLTYPE node_frag_get_root(IRawElementProviderFragment *p, IRawElementProviderFragmentRoot **pRetVal) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, frag);
    UiWinUiaRoot *r = uia_root_create(self->tree);
    if (!r) return E_OUTOFMEMORY;
    *pRetVal = &r->root;
    return S_OK;
}

// --- Node: IInvokeProvider ---
static HRESULT STDMETHODCALLTYPE node_invoke_qi(IInvokeProvider *p, REFIID riid, void **ppv) {
    return node_qi_impl(CONTAINER_OF(p, UiWinUiaNode, invoke), riid, ppv);
}
static ULONG STDMETHODCALLTYPE node_invoke_addref(IInvokeProvider *p) {
    return node_addref_impl(CONTAINER_OF(p, UiWinUiaNode, invoke));
}
static ULONG STDMETHODCALLTYPE node_invoke_release(IInvokeProvider *p) {
    return node_release_impl(CONTAINER_OF(p, UiWinUiaNode, invoke));
}
static HRESULT STDMETHODCALLTYPE node_invoke_invoke(IInvokeProvider *p) {
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, invoke);
    return a11y_dispatch_action_if(self->tree, UI_A11Y_ACT_PRESS, self->node_id, role_is_invokable);
}

static const IRawElementProviderSimpleVtbl g_node_simple_vtbl = {
    .QueryInterface = node_simple_qi,
    .AddRef = node_simple_addref,
    .Release = node_simple_release,
    .get_ProviderOptions = node_simple_get_opts,
    .GetPatternProvider = node_simple_get_pattern,
    .GetPropertyValue = node_simple_get_prop,
    .get_HostRawElementProvider = node_simple_get_host,
};

static const IRawElementProviderFragmentVtbl g_node_frag_vtbl = {
    .QueryInterface = node_frag_qi,
    .AddRef = node_frag_addref,
    .Release = node_frag_release,
    .Navigate = node_frag_navigate,
    .GetRuntimeId = node_frag_runtime_id,
    .get_BoundingRectangle = node_frag_bounds,
    .GetEmbeddedFragmentRoots = node_frag_embedded_roots,
    .SetFocus = node_frag_set_focus,
    .get_FragmentRoot = node_frag_get_root,
};

// --- Node: IValueProvider ---
static HRESULT STDMETHODCALLTYPE node_value_qi(IValueProvider *p, REFIID riid, void **ppv) {
    return node_qi_impl(CONTAINER_OF(p, UiWinUiaNode, value), riid, ppv);
}
static ULONG STDMETHODCALLTYPE node_value_addref(IValueProvider *p) {
    return node_addref_impl(CONTAINER_OF(p, UiWinUiaNode, value));
}
static ULONG STDMETHODCALLTYPE node_value_release(IValueProvider *p) {
    return node_release_impl(CONTAINER_OF(p, UiWinUiaNode, value));
}
static HRESULT STDMETHODCALLTYPE node_value_set_value(IValueProvider *p, LPCWSTR val) {
    if (!val) return E_INVALIDARG;
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, value);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    HRESULT hr = UIA_E_ELEMENTNOTAVAILABLE;
    AcquireSRWLockShared(&a->mu);
    if (!a->detached) {
        int32_t ix = find_entry_locked(a, self->node_id);
        if (ix >= 0) {
            const UiA11yNode *n = &a->entries[ix].node;
            if (!role_supports_value(n->role)) {
                hr = UIA_E_NOTSUPPORTED;
            } else if ((n->flags & UI_A11Y_FLAG_DISABLED) != 0u) {
                hr = UIA_E_ELEMENTNOTENABLED;
            } else {
                // Read-only (UI_A11Y_FLAG_READ_ONLY or no host set-value callback yet).
                hr = UIA_E_INVALIDOPERATION;
            }
        }
    }
    ReleaseSRWLockShared(&a->mu);
    return hr;
}
static HRESULT STDMETHODCALLTYPE node_value_get_value(IValueProvider *p, BSTR *pRetVal) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = NULL;
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, value);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    HRESULT hr = UIA_E_ELEMENTNOTAVAILABLE;
    AcquireSRWLockShared(&a->mu);
    if (!a->detached) {
        int32_t ix = find_entry_locked(a, self->node_id);
        if (ix >= 0) {
            const UiWinA11yEntry *e = &a->entries[ix];
            if (!role_supports_value(e->node.role)) {
                hr = UIA_E_NOTSUPPORTED;
            } else {
                BSTR vb = SysAllocString(e->value ? e->value : L"");
                if (vb) {
                    *pRetVal = vb;
                    hr = S_OK;
                } else {
                    hr = E_OUTOFMEMORY;
                }
            }
        }
    }
    ReleaseSRWLockShared(&a->mu);
    return hr;
}
static HRESULT STDMETHODCALLTYPE node_value_get_is_read_only(IValueProvider *p, BOOL *pRetVal) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = TRUE;
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, value);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    HRESULT hr = UIA_E_ELEMENTNOTAVAILABLE;
    AcquireSRWLockShared(&a->mu);
    if (!a->detached) {
        int32_t ix = find_entry_locked(a, self->node_id);
        if (ix >= 0) {
            const UiA11yNode *n = &a->entries[ix].node;
            if (!role_supports_value(n->role)) {
                hr = UIA_E_NOTSUPPORTED;
            } else {
                *pRetVal = value_is_read_only(n->flags) ? TRUE : FALSE;
                hr = S_OK;
            }
        }
    }
    ReleaseSRWLockShared(&a->mu);
    return hr;
}

// --- Node: IToggleProvider ---
static HRESULT STDMETHODCALLTYPE node_toggle_qi(IToggleProvider *p, REFIID riid, void **ppv) {
    return node_qi_impl(CONTAINER_OF(p, UiWinUiaNode, toggle), riid, ppv);
}
static ULONG STDMETHODCALLTYPE node_toggle_addref(IToggleProvider *p) {
    return node_addref_impl(CONTAINER_OF(p, UiWinUiaNode, toggle));
}
static ULONG STDMETHODCALLTYPE node_toggle_release(IToggleProvider *p) {
    return node_release_impl(CONTAINER_OF(p, UiWinUiaNode, toggle));
}
static HRESULT STDMETHODCALLTYPE node_toggle_toggle(IToggleProvider *p) {
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, toggle);
    return a11y_dispatch_action_if(self->tree, UI_A11Y_ACT_PRESS, self->node_id, role_supports_toggle);
}
static HRESULT STDMETHODCALLTYPE node_toggle_get_state(IToggleProvider *p, enum ToggleState *pRetVal) {
    if (!pRetVal) return E_POINTER;
    *pRetVal = ToggleState_Off;
    UiWinUiaNode *self = CONTAINER_OF(p, UiWinUiaNode, toggle);
    UiWinA11y *a = self->tree;
    if (!a) return UIA_E_ELEMENTNOTAVAILABLE;
    HRESULT hr = UIA_E_ELEMENTNOTAVAILABLE;
    AcquireSRWLockShared(&a->mu);
    if (!a->detached) {
        int32_t ix = find_entry_locked(a, self->node_id);
        if (ix >= 0) {
            const UiWinA11yEntry *e = &a->entries[ix];
            if (!role_supports_toggle(e->node.role)) {
                hr = UIA_E_NOTSUPPORTED;
            } else {
                *pRetVal = (enum ToggleState)switch_toggle_state(e->node.flags, e->value);
                hr = S_OK;
            }
        }
    }
    ReleaseSRWLockShared(&a->mu);
    return hr;
}

static const IInvokeProviderVtbl g_node_invoke_vtbl = {
    .QueryInterface = node_invoke_qi,
    .AddRef = node_invoke_addref,
    .Release = node_invoke_release,
    .Invoke = node_invoke_invoke,
};

static const IValueProviderVtbl g_node_value_vtbl = {
    .QueryInterface = node_value_qi,
    .AddRef = node_value_addref,
    .Release = node_value_release,
    .SetValue = node_value_set_value,
    .get_Value = node_value_get_value,
    .get_IsReadOnly = node_value_get_is_read_only,
};

static const IToggleProviderVtbl g_node_toggle_vtbl = {
    .QueryInterface = node_toggle_qi,
    .AddRef = node_toggle_addref,
    .Release = node_toggle_release,
    .Toggle = node_toggle_toggle,
    .get_ToggleState = node_toggle_get_state,
};

static UiWinUiaNode *uia_node_create(UiWinA11y *tree, uint64_t node_id) {
    if (!tree || node_id == 0uLL) return NULL;
    UiWinUiaNode *n = calloc(1u, sizeof(UiWinUiaNode));
    if (!n) return NULL;
    n->simple.lpVtbl = (IRawElementProviderSimpleVtbl *)&g_node_simple_vtbl;
    n->frag.lpVtbl = (IRawElementProviderFragmentVtbl *)&g_node_frag_vtbl;
    n->invoke.lpVtbl = (IInvokeProviderVtbl *)&g_node_invoke_vtbl;
    n->value.lpVtbl = (IValueProviderVtbl *)&g_node_value_vtbl;
    n->toggle.lpVtbl = (IToggleProviderVtbl *)&g_node_toggle_vtbl;
    n->refs = 1;
    a11y_addref(tree);
    n->tree = tree;
    n->node_id = node_id;
    return n;
}

// -----------------------------------------------------------------------------
// Public internal API (declared in ui_win.h)
// -----------------------------------------------------------------------------
void ui_win_title_to_wide(const char *title_utf8, wchar_t dst[UI_WIN_TITLE_CAP], const wchar_t *fallback) {
    if (title_utf8 && title_utf8[0] != '\0') {
        // With cbMultiByte = -1, cchWideChar must include the trailing NUL.
        int n = MultiByteToWideChar(CP_UTF8, 0u, title_utf8, -1, dst, UI_WIN_TITLE_CAP);
        if (n > 0) {
            dst[UI_WIN_TITLE_CAP - 1] = L'\0';
            return;
        }
    }
    wcscpy_s(dst, (size_t)UI_WIN_TITLE_CAP, fallback);
}

UiWinA11y *ui_win_a11y_create(const char *title_utf8, UiWinA11yActionFn on_action, void *action_ctx) {
    UiWinA11y *a = calloc(1u, sizeof(UiWinA11y));
    if (!a) return NULL;
    InitializeSRWLock(&a->mu);
    a->refs = 1;
    a->on_action = on_action;
    a->action_ctx = action_ctx;
    a->dpi_scale = 1.0f;
    a->ui_scale = 1.0f;
    a->root_first_child = -1;
    a->root_last_child = -1;
    ui_win_title_to_wide(title_utf8, a->title, L"Blood UI");
    return a;
}

void ui_win_a11y_set_hwnd(UiWinA11y *a, void *hwnd) {
    if (!a) return;
    AcquireSRWLockExclusive(&a->mu);
    a->hwnd = (HWND)hwnd;
    ReleaseSRWLockExclusive(&a->mu);
}

void ui_win_a11y_set_scale(UiWinA11y *a, float dpi_scale, float ui_scale) {
    if (!a) return;
    AcquireSRWLockExclusive(&a->mu);
    if (isfinite(dpi_scale) && dpi_scale > 0.0f) a->dpi_scale = dpi_scale;
    if (isfinite(ui_scale) && ui_scale > 0.0f) a->ui_scale = ui_scale;
    ReleaseSRWLockExclusive(&a->mu);
}

enum { UIA_PROP_CHANGE_INLINE = 64 };

typedef struct UiUiaPropChange { uint64_t id; bool name; bool value; bool toggle; } UiUiaPropChange;

typedef struct UiUiaPropBuf {
    UiUiaPropChange  inline_items[UIA_PROP_CHANGE_INLINE];
    UiUiaPropChange *items;
    uint32_t         len;
    uint32_t         cap;
    bool             oom;
} UiUiaPropBuf;

static void uia_prop_buf_init(UiUiaPropBuf *b) {
    b->items = b->inline_items; b->len = 0u; b->cap = (uint32_t)UIA_PROP_CHANGE_INLINE; b->oom = false;
}

static void uia_prop_buf_free(UiUiaPropBuf *b) {
    if (b->items && b->items != b->inline_items) free(b->items);
    b->items = b->inline_items; b->len = 0u; b->cap = (uint32_t)UIA_PROP_CHANGE_INLINE;
}

static void uia_record_prop_change(
    UiUiaPropBuf *b, bool *structure_changed, uint64_t id, bool name_chg, bool val_chg, bool tog_chg
) {
    for (uint32_t i = 0u; i < b->len; i++) {
        if (b->items[i].id == id) {
            b->items[i].name = b->items[i].name || name_chg;
            b->items[i].value = b->items[i].value || val_chg;
            b->items[i].toggle = b->items[i].toggle || tog_chg;
            return;
        }
    }
    if (b->oom) return;
    if (b->len == b->cap) {
        if (b->cap > (uint32_t)INT32_MAX / 2u || (size_t)(b->cap * 2u) > SIZE_MAX / sizeof(UiUiaPropChange)) {
            b->oom = true; *structure_changed = true; return;
        }
        uint32_t next_cap = b->cap * 2u;
        size_t bytes = (size_t)next_cap * sizeof(UiUiaPropChange);
        bool on_stack = (b->items == b->inline_items);
        UiUiaPropChange *grown = (UiUiaPropChange *)(on_stack ? malloc(bytes) : realloc(b->items, bytes));
        if (!grown) { b->oom = true; *structure_changed = true; return; }
        if (on_stack) memcpy(grown, b->inline_items, (size_t)b->len * sizeof(UiUiaPropChange));
        b->items = grown; b->cap = next_cap;
    }
    b->items[b->len++] = (UiUiaPropChange){ id, name_chg, val_chg, tog_chg };
}

static bool uia_is_attached(UiWinA11y *a) {
    AcquireSRWLockShared(&a->mu);
    bool ok = !a->detached && a->hwnd != NULL;
    ReleaseSRWLockShared(&a->mu);
    return ok;
}

// Emits a property-changed event with VT_EMPTY oldValue; takes ownership of new_v via VariantClear.
static void uia_raise_prop(PFN_UiaRaiseAutomationPropertyChangedEvent fn, IRawElementProviderSimple *prov, PROPERTYID id, VARIANT new_v) {
    VARIANT empty_v;
    VariantInit(&empty_v);
    (void)fn(prov, id, empty_v, new_v);
    (void)VariantClear(&new_v);
}

void ui_win_a11y_set_title(UiWinA11y *a, const char *title_utf8) {
    if (!a) return;
    wchar_t next[UI_WIN_TITLE_CAP];
    ui_win_title_to_wide(title_utf8, next, L"Blood UI");

    AcquireSRWLockExclusive(&a->mu);
    bool changed = (wcscmp(a->title, next) != 0);
    if (changed) wcscpy_s(a->title, (size_t)UI_WIN_TITLE_CAP, next);
    bool notify = changed && !a->detached && a->hwnd != NULL;
    ReleaseSRWLockExclusive(&a->mu);

    if (!notify) return;
    // Never load uiautomationcore.dll solely to report a title change.
    const UiUiaApi *api = uia_api_if_loaded();
    if (api && api->clients_listening && api->raise_property_changed && api->clients_listening()) {
        UiWinUiaRoot *rt = uia_root_create(a);
        if (rt) {
            BSTR nb = SysAllocString(next);
            if (nb) {
                VARIANT v;
                VariantInit(&v);
                v.vt = VT_BSTR;
                v.bstrVal = nb;
                uia_raise_prop(api->raise_property_changed, &rt->simple, UI_UIA_NamePropertyId, v);
            }
            (void)root_release_impl(rt);
        }
    }
}

bool ui_win_a11y_update(
    UiWinA11y *a,
    const UiA11yNode *nodes, uint64_t node_count,
    const uint64_t *removed, uint64_t removed_count,
    const uint8_t *text_bytes, uint64_t text_len,
    uint64_t focus_id, bool focus_changed
) {
    if (!a) return false;
    if (node_count > 0uLL && !nodes) return false;
    if (removed_count > 0uLL && !removed) return false;

    bool emit_focus_event = false;
    uint64_t new_focus_id = 0uLL;
    bool has_hwnd = false;
    bool structure_changed = false;
    UiUiaPropBuf pb;
    uia_prop_buf_init(&pb);

    AcquireSRWLockExclusive(&a->mu);
    if (a->detached) {
        ReleaseSRWLockExclusive(&a->mu);
        return false;
    }
    if (removed_count > 0uLL && a->len > 0u) {
        bool any_removed = false;
        for (uint64_t i = 0uLL; i < removed_count; i++) {
            int32_t ix = find_entry_locked(a, removed[i]);
            if (ix >= 0) {
                free(a->entries[ix].label);
                free(a->entries[ix].value);
                a->entries[ix].label = NULL;
                a->entries[ix].value = NULL;
                a->entries[ix].node.id = 0uLL;
                any_removed = true;
            }
            if (a->focus_id == removed[i]) {
                a->focus_id = 0uLL;
                a->has_focus = false;
            }
        }
        if (any_removed) {
            structure_changed = true;
            // Compact in one O(N) pass preserving sibling declaration order.
            uint32_t w = 0u;
            for (uint32_t r = 0u; r < a->len; r++) {
                if (a->entries[r].node.id != 0uLL) {
                    if (w != r) a->entries[w] = a->entries[r];
                    w++;
                }
            }
            a->len = w;
            (void)a11y_rebuild_hash_locked(a, a->len);
        }
    }
    for (uint64_t i = 0uLL; i < node_count; i++) {
        const UiA11yNode *n = &nodes[i];
        if (n->id == 0uLL) continue;
        int32_t ix = find_entry_locked(a, n->id);
        bool is_new = (ix < 0);
        if (is_new) {
            if (a->len == a->cap) {
                if (a->cap > (uint32_t)INT32_MAX / 2u) {
                    (void)a11y_rebuild_links_locked(a);
                    ReleaseSRWLockExclusive(&a->mu);
                    uia_prop_buf_free(&pb);
                    return false;
                }
                uint32_t next_cap = a->cap ? a->cap * 2u : 32u;
                UiWinA11yEntry *grown = realloc(a->entries, (size_t)next_cap * sizeof(UiWinA11yEntry));
                if (!grown) {
                    (void)a11y_rebuild_links_locked(a);
                    ReleaseSRWLockExclusive(&a->mu);
                    uia_prop_buf_free(&pb);
                    return false;
                }
                a->entries = grown;
                a->cap = next_cap;
            }
            ix = (int32_t)a->len++;
            memset(&a->entries[ix], 0, sizeof(UiWinA11yEntry));
            structure_changed = true;
        }
        UiWinA11yEntry *e = &a->entries[ix];
        wchar_t *new_label = utf8_slice_to_wide(text_bytes, text_len, n->label_at, n->label_len);
        wchar_t *new_value = utf8_slice_to_wide(text_bytes, text_len, n->value_at, n->value_len);
        if (!is_new) {
            uint8_t old_role = e->node.role;
            uint8_t old_flags = e->node.flags;
            if (e->node.parent != n->parent || old_role != n->role) {
                structure_changed = true;
            }
            bool name_chg = !wstr_eq(e->label, new_label);
            // node_simple_get_prop exposes ValueValuePropertyId when e->value != NULL (or L"" for ValuePattern roles).
            bool val_chg = !wstr_eq(e->value, new_value);
            bool tog_chg = (n->role == UI_A11Y_ROLE_SWITCH && old_role == UI_A11Y_ROLE_SWITCH)
                && (switch_toggle_state(old_flags, e->value) != switch_toggle_state(n->flags, new_value));
            if (a->hwnd != NULL && (name_chg || val_chg || tog_chg)) {
                uia_record_prop_change(&pb, &structure_changed, n->id, name_chg, val_chg, tog_chg);
            }
        }
        free(e->label);
        free(e->value);
        e->node = *n;
        e->label = new_label;
        e->value = new_value;
        if (is_new) {
            (void)a11y_insert_hash_locked(a, n->id, ix);
        }
    }
    if (!a11y_rebuild_links_locked(a)) {
        ReleaseSRWLockExclusive(&a->mu);
        uia_prop_buf_free(&pb);
        return false;
    }
    if (focus_changed) {
        uint64_t next_focus = (focus_id != 0uLL && find_entry_locked(a, focus_id) >= 0) ? focus_id : 0uLL;
        bool next_has = (next_focus != 0uLL);
        if (a->has_focus != next_has || a->focus_id != next_focus) {
            a->has_focus = next_has;
            a->focus_id = next_focus;
            emit_focus_event = next_has;
            new_focus_id = next_focus;
        }
    }
    has_hwnd = (a->hwnd != NULL);
    ReleaseSRWLockExclusive(&a->mu);

    if (has_hwnd && (structure_changed || pb.len > 0u || emit_focus_event)) {
        const UiUiaApi *api = uia_api();
        if (api->clients_listening && api->clients_listening()) {
            if (structure_changed && api->raise_structure_changed) {
                UiWinUiaRoot *rt = uia_root_create(a);
                if (rt) {
                    (void)api->raise_structure_changed(
                        &rt->simple, StructureChangeType_ChildrenInvalidated, NULL, 0
                    );
                    (void)root_release_impl(rt);
                }
            }
            if (pb.len > 0u && api->raise_property_changed) {
                for (uint32_t ci = 0u; ci < pb.len; ci++) {
                    const UiUiaPropChange *ch = &pb.items[ci];
                    BSTR nb = NULL;
                    BSTR vb = NULL;
                    LONG ts = 0;
                    bool detached = false;
                    bool emit_name = false;
                    bool emit_value = false;
                    bool emit_toggle = false;

                    AcquireSRWLockShared(&a->mu);
                    detached = a->detached || (a->hwnd == NULL);
                    if (!detached) {
                        int32_t cix = find_entry_locked(a, ch->id);
                        if (cix >= 0) {
                            const UiWinA11yEntry *ce = &a->entries[cix];
                            // Emit VT_BSTR(L"") when cleared to NULL (rather than VT_EMPTY, VT_EMPTY).
                            if (ch->name) { nb = SysAllocString(ce->label ? ce->label : L""); emit_name = (nb != NULL); }
                            if (ch->value) { vb = SysAllocString(ce->value ? ce->value : L""); emit_value = (vb != NULL); }
                            if (ch->toggle && ce->node.role == UI_A11Y_ROLE_SWITCH) {
                                ts = switch_toggle_state(ce->node.flags, ce->value);
                                emit_toggle = true;
                            }
                        }
                    }
                    ReleaseSRWLockShared(&a->mu);

                    if (detached) { uia_prop_buf_free(&pb); return true; }
                    if (emit_name || emit_value || emit_toggle) {
                        UiWinUiaNode *pn = uia_node_create(a, ch->id);
                        if (pn) {
                            bool sent = false;
                            if (emit_name) {
                                VARIANT v; VariantInit(&v); v.vt = VT_BSTR; v.bstrVal = nb; nb = NULL;
                                uia_raise_prop(api->raise_property_changed, &pn->simple, UI_UIA_NamePropertyId, v);
                                sent = true;
                            }
                            if (emit_value) {
                                if (sent && !uia_is_attached(a)) {
                                    (void)node_release_impl(pn); SysFreeString(vb); uia_prop_buf_free(&pb); return true;
                                }
                                VARIANT v; VariantInit(&v); v.vt = VT_BSTR; v.bstrVal = vb; vb = NULL;
                                uia_raise_prop(api->raise_property_changed, &pn->simple, UI_UIA_ValueValuePropertyId, v);
                                sent = true;
                            }
                            if (emit_toggle) {
                                if (sent && !uia_is_attached(a)) {
                                    (void)node_release_impl(pn); uia_prop_buf_free(&pb); return true;
                                }
                                VARIANT v; VariantInit(&v); v.vt = VT_I4; v.lVal = ts;
                                uia_raise_prop(api->raise_property_changed, &pn->simple, UI_UIA_ToggleStatePropertyId, v);
                            }
                            (void)node_release_impl(pn);
                        }
                    }
                    if (nb) SysFreeString(nb);
                    if (vb) SysFreeString(vb);
                }
            }
            if (emit_focus_event && api->raise_event) {
                AcquireSRWLockShared(&a->mu);
                bool still_focused = !a->detached && a->hwnd != NULL && a->has_focus && a->focus_id == new_focus_id;
                ReleaseSRWLockShared(&a->mu);
                if (still_focused) {
                    UiWinUiaNode *fn = uia_node_create(a, new_focus_id);
                    if (fn) {
                        (void)api->raise_event(&fn->simple, UI_UIA_AutomationFocusChangedEventId);
                        (void)node_release_impl(fn);
                    }
                }
            }
        }
    }
    uia_prop_buf_free(&pb);
    return true;
}

bool ui_win_a11y_announce(UiWinA11y *a, const uint8_t *text, uint64_t text_len, bool polite) {
    if (!a || !text || text_len == 0uLL) return false;
    size_t max_len = text_len > 4096uLL ? 4096u : (size_t)text_len;
    const uint8_t *nul = memchr(text, 0, max_len);
    if (nul) max_len = (size_t)(nul - text);
    size_t clamped = ui_utf8_clamp(text, max_len, max_len);
    if (clamped == 0u) return false;

    wchar_t *wmsg = utf8_slice_to_wide(text, (uint64_t)clamped, 0u, (uint32_t)clamped);
    if (!wmsg) return false;

    HWND hwnd = NULL;
    AcquireSRWLockShared(&a->mu);
    bool detached = a->detached;
    hwnd = a->hwnd;
    ReleaseSRWLockShared(&a->mu);

    bool sent = false;
    if (!detached && hwnd) {
        const UiUiaApi *api = uia_api();
        if (api->clients_listening && api->raise_notification && api->clients_listening()) {
            UiWinUiaRoot *root = uia_root_create(a);
            if (root) {
                BSTR b_msg = SysAllocString(wmsg);
                BSTR b_act = SysAllocString(L"BloodUiAnnounce");
                if (b_msg && b_act) {
                    HRESULT nhr = api->raise_notification(
                        &root->simple,
                        NotificationKind_Other,
                        polite ? NotificationProcessing_All : NotificationProcessing_ImportantMostRecent,
                        b_msg,
                        b_act
                    );
                    sent = SUCCEEDED(nhr);
                }
                if (b_msg) SysFreeString(b_msg);
                if (b_act) SysFreeString(b_act);
                (void)root_release_impl(root);
            }
        }
    }
    free(wmsg);
    return sent;
}

intptr_t ui_win_a11y_handle_get_object(UiWinA11y *a, void *hwnd, uintptr_t wparam, intptr_t lparam) {
    if (!a || !hwnd) return 0;
    const UiUiaApi *api = uia_api();
    if (!api->return_provider) return 0;
    UiWinUiaRoot *root = uia_root_create(a);
    if (!root) return 0;
    LRESULT lr = api->return_provider((HWND)hwnd, (WPARAM)wparam, (LPARAM)lparam, &root->simple);
    (void)root_release_impl(root);
    return (intptr_t)lr;
}

void *ui_win_a11y_create_root_provider(UiWinA11y *a) {
    UiWinUiaRoot *root = uia_root_create(a);
    return root ? (void *)&root->simple : NULL;
}

void ui_win_a11y_destroy(UiWinA11y *a) {
    if (!a) return;
    AcquireSRWLockExclusive(&a->mu);
    HWND old_hwnd = a->hwnd;
    a->detached = true;
    a->hwnd = NULL;
    a->on_action = NULL;
    a->action_ctx = NULL;
    ReleaseSRWLockExclusive(&a->mu);
    if (old_hwnd) {
        // Skip loading uiautomationcore.dll on teardown if UIA was never initialized.
        const UiUiaApi *api = uia_api_if_loaded();
        if (api && api->return_provider) {
            (void)api->return_provider(old_hwnd, 0u, 0, NULL);
        }
    }
    a11y_release(a);
}