// Standalone Windows UIA change-event regression test (in-process mock of g_uia_api).
// Build & run on Windows:
//   clang.exe -std=c23 -O1 -Wall -Wextra -Wshadow -Werror --target=x86_64-pc-windows-msvc \
//     -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -DCOBJMACROS \
//     -Ipkg/ui -Ipkg/ui/win -Ipkg/ui/mac pkg/ui/win/smoke_uia_win.c \
//     -lole32 -loleaut32 -ldwmapi -luser32 -o smoke_uia_win.exe && ./smoke_uia_win.exe
#include <stdio.h>
#include "uia_win.c"

static uint32_t   g_struct_calls = 0u;
static uint32_t   g_prop_calls = 0u;
static uint32_t   g_name_calls = 0u;
static uint32_t   g_val_calls = 0u;
static uint32_t   g_toggle_calls = 0u;
static uint32_t   g_focus_calls = 0u;
static uint32_t   g_seen_toggle[256];
static uint32_t   g_seen_toggle_on[256];
static LONG       g_node1_toggle_val = -1;
static bool       g_saw_name_b = false;
static bool       g_saw_val_empty = false;
static uint32_t   g_root_name_calls = 0u;
static bool       g_saw_root_updated = false;
static PROPERTYID g_last_prop_id = 0;
static UiWinA11y *g_detach_target = NULL;
static uint32_t   g_detach_after = 0u;

static BOOL WINAPI mock_clients_listening(void) { return TRUE; }

static HRESULT WINAPI mock_raise_structure(
    IRawElementProviderSimple *prov, enum StructureChangeType kind, int *rid, int rid_len
) {
    (void)prov; (void)rid; (void)rid_len;
    if (kind == StructureChangeType_ChildrenInvalidated) g_struct_calls++;
    return S_OK;
}

static HRESULT WINAPI mock_raise_prop(
    IRawElementProviderSimple *prov, PROPERTYID prop_id, VARIANT old_v, VARIANT new_v
) {
    (void)old_v;
    g_prop_calls++;
    g_last_prop_id = prop_id;
    if (prov && prov->lpVtbl == &g_root_simple_vtbl) {
        if (prop_id == UI_UIA_NamePropertyId && new_v.vt == VT_BSTR && new_v.bstrVal) {
            g_root_name_calls++;
            if (wcscmp(new_v.bstrVal, L"Updated Title") == 0) g_saw_root_updated = true;
        }
        return S_OK;
    }
    UiWinUiaNode *node = (prov && prov->lpVtbl == &g_node_simple_vtbl) ? (UiWinUiaNode *)prov : NULL;
    if (node && node->node_id >= 1uLL && node->node_id <= 255uLL) {
        if (prop_id == UI_UIA_ToggleStatePropertyId && new_v.vt == VT_I4) {
            g_toggle_calls++;
            g_seen_toggle[node->node_id]++;
            if (new_v.lVal == 1) g_seen_toggle_on[node->node_id]++;
            if (node->node_id == 1uLL) g_node1_toggle_val = new_v.lVal;
        }
        if (prop_id == UI_UIA_NamePropertyId && new_v.vt == VT_BSTR && new_v.bstrVal) {
            g_name_calls++;
            if (wcscmp(new_v.bstrVal, L"B") == 0) g_saw_name_b = true;
        }
        if (prop_id == UI_UIA_ValueValuePropertyId && new_v.vt == VT_BSTR && new_v.bstrVal) {
            g_val_calls++;
            if (wcscmp(new_v.bstrVal, L"") == 0) g_saw_val_empty = true;
        }
    }
    if (g_detach_target && g_prop_calls == g_detach_after) {
        // Proves a->mu is not held during UIA callbacks and detach stops remaining props + focus.
        ui_win_a11y_set_hwnd(g_detach_target, NULL);
    }
    return S_OK;
}

static HRESULT WINAPI mock_raise_event(IRawElementProviderSimple *prov, EVENTID ev_id) {
    (void)prov;
    if (ev_id == UI_UIA_AutomationFocusChangedEventId) g_focus_calls++;
    return S_OK;
}

static void reset_counts(void) {
    g_struct_calls = 0u; g_prop_calls = 0u; g_name_calls = 0u; g_val_calls = 0u;
    g_toggle_calls = 0u; g_focus_calls = 0u; g_node1_toggle_val = -1;
    g_saw_name_b = false; g_saw_val_empty = false; g_last_prop_id = 0;
    g_root_name_calls = 0u; g_saw_root_updated = false;
    g_detach_target = NULL; g_detach_after = 0u;
    memset(g_seen_toggle, 0, sizeof(g_seen_toggle));
    memset(g_seen_toggle_on, 0, sizeof(g_seen_toggle_on));
}

static uint32_t g_act_calls = 0u;
static uint32_t g_act_last = 0u;
static uint64_t g_act_node = 0uLL;

static void mock_action(void *ctx, uint32_t action, uint64_t node_id) {
    (void)ctx;
    g_act_calls++;
    g_act_last = action;
    g_act_node = node_id;
}

static bool test_value_and_toggle_patterns(bool *out_val_ok, bool *out_tog_ok) {
    *out_val_ok = false;
    *out_tog_ok = false;
    g_act_calls = 0u; g_act_last = 0u; g_act_node = 0uLL;

    UiWinA11y *pa = ui_win_a11y_create("UIA Pattern Test", mock_action, NULL);
    if (!pa) return false;
    ui_win_a11y_set_hwnd(pa, (void *)(uintptr_t)1u);

    // UTF-8 pool:
    //   [0..8)   "Composer" (8)
    //   [8..23)  "hello caf\xC3\xA9 \xE6\x97\xA5" (15)
    //   [23..35) "Carry spring" (12)
    //   [35..40) "mixed" (5)
    //   [40..44) "Send" (4)
    //   [44..50) "Online" (6)
    static const uint8_t pp[] =
        "Composer"
        "hello caf\xC3\xA9 \xE6\x97\xA5"
        "Carry spring"
        "mixed"
        "Send"
        "Online";
    const uint64_t pp_len = (uint64_t)(sizeof(pp) - 1u);

    UiA11yNode ns[4];
    memset(ns, 0, sizeof(ns));
    ns[0].id = 10uLL; ns[0].role = UI_A11Y_ROLE_TEXT_FIELD;
    ns[0].label_at = 0u; ns[0].label_len = 8u;
    ns[1].id = 20uLL; ns[1].role = UI_A11Y_ROLE_SWITCH;
    ns[1].label_at = 23u; ns[1].label_len = 12u;
    ns[2].id = 30uLL; ns[2].role = UI_A11Y_ROLE_BUTTON;
    ns[2].label_at = 40u; ns[2].label_len = 4u;
    ns[3].id = 40uLL; ns[3].role = UI_A11Y_ROLE_LABEL;
    ns[3].label_at = 40u; ns[3].label_len = 4u;
    ns[3].value_at = 44u; ns[3].value_len = 6u;

    reset_counts();
    if (!ui_win_a11y_update(pa, ns, 4uLL, NULL, 0uLL, pp, pp_len, 0uLL, false)) {
        ui_win_a11y_set_hwnd(pa, NULL);
        ui_win_a11y_destroy(pa);
        return false;
    }

    UiWinUiaNode *tf = uia_node_create(pa, 10uLL);
    UiWinUiaNode *sw = uia_node_create(pa, 20uLL);
    UiWinUiaNode *bt = uia_node_create(pa, 30uLL);
    UiWinUiaNode *lb = uia_node_create(pa, 40uLL);
    if (!tf || !sw || !bt || !lb) {
        if (tf) (void)node_release_impl(tf);
        if (sw) (void)node_release_impl(sw);
        if (bt) (void)node_release_impl(bt);
        if (lb) (void)node_release_impl(lb);
        ui_win_a11y_set_hwnd(pa, NULL);
        ui_win_a11y_destroy(pa);
        return false;
    }

    // --- 6. IValueProvider on AXTextField (and absence on Button/Label/Switch) ---
    bool vok = true;
    IUnknown *pat = NULL;
    vok = vok && tf->simple.lpVtbl->GetPatternProvider(&tf->simple, UI_UIA_InvokePatternId, &pat) == S_OK && pat == NULL;
    vok = vok && tf->simple.lpVtbl->GetPatternProvider(&tf->simple, UI_UIA_TogglePatternId, &pat) == S_OK && pat == NULL;
    vok = vok && bt->simple.lpVtbl->GetPatternProvider(&bt->simple, UI_UIA_ValuePatternId, &pat) == S_OK && pat == NULL;
    vok = vok && lb->simple.lpVtbl->GetPatternProvider(&lb->simple, UI_UIA_ValuePatternId, &pat) == S_OK && pat == NULL;
    vok = vok && sw->simple.lpVtbl->GetPatternProvider(&sw->simple, UI_UIA_ValuePatternId, &pat) == S_OK && pat == NULL;

    void *bad_qi = (void *)(uintptr_t)1u;
    vok = vok && tf->simple.lpVtbl->QueryInterface(&tf->simple, &UIA_IID_Invoke, &bad_qi) == E_NOINTERFACE && bad_qi == NULL;
    bad_qi = (void *)(uintptr_t)1u;
    vok = vok && tf->simple.lpVtbl->QueryInterface(&tf->simple, &UIA_IID_Toggle, &bad_qi) == E_NOINTERFACE && bad_qi == NULL;
    bad_qi = (void *)(uintptr_t)1u;
    vok = vok && bt->simple.lpVtbl->QueryInterface(&bt->simple, &UIA_IID_Value, &bad_qi) == E_NOINTERFACE && bad_qi == NULL;

    VARIANT b_vv, b_ro, b_ts, l_vv, l_ro;
    VariantInit(&b_vv); VariantInit(&b_ro); VariantInit(&b_ts); VariantInit(&l_vv); VariantInit(&l_ro);
    vok = vok && bt->simple.lpVtbl->GetPropertyValue(&bt->simple, UI_UIA_ValueValuePropertyId, &b_vv) == S_OK && b_vv.vt == VT_EMPTY;
    vok = vok && bt->simple.lpVtbl->GetPropertyValue(&bt->simple, UI_UIA_ValueIsReadOnlyPropertyId, &b_ro) == S_OK && b_ro.vt == VT_EMPTY;
    vok = vok && bt->simple.lpVtbl->GetPropertyValue(&bt->simple, UI_UIA_ToggleStatePropertyId, &b_ts) == S_OK && b_ts.vt == VT_EMPTY;
    vok = vok && lb->simple.lpVtbl->GetPropertyValue(&lb->simple, UI_UIA_ValueValuePropertyId, &l_vv) == S_OK
              && l_vv.vt == VT_BSTR && l_vv.bstrVal && wcscmp(l_vv.bstrVal, L"Online") == 0;
    vok = vok && lb->simple.lpVtbl->GetPropertyValue(&lb->simple, UI_UIA_ValueIsReadOnlyPropertyId, &l_ro) == S_OK && l_ro.vt == VT_EMPTY;
    VariantClear(&b_vv); VariantClear(&b_ro); VariantClear(&b_ts); VariantClear(&l_vv); VariantClear(&l_ro);

    IValueProvider *vp = NULL;
    if (tf->simple.lpVtbl->GetPatternProvider(&tf->simple, UI_UIA_ValuePatternId, &pat) == S_OK && pat != NULL) {
        vok = vok && pat->lpVtbl->QueryInterface(pat, &UIA_IID_Value, (void **)&vp) == S_OK && vp != NULL;
        pat->lpVtbl->Release(pat);
        pat = NULL;
    } else {
        vok = false;
    }

    if (vp) {
        IUnknown *u1 = NULL, *u2 = NULL;
        vok = vok && tf->simple.lpVtbl->QueryInterface(&tf->simple, &UIA_IID_IUnknown, (void **)&u1) == S_OK
                  && vp->lpVtbl->QueryInterface(vp, &UIA_IID_IUnknown, (void **)&u2) == S_OK
                  && u1 == u2;
        if (u1) u1->lpVtbl->Release(u1);
        if (u2) u2->lpVtbl->Release(u2);

        // Empty text field returns empty BSTR, IsReadOnly=TRUE, no HelpText, rejects SetValue.
        BSTR bv = NULL;
        BOOL ro = FALSE;
        vok = vok && vp->lpVtbl->get_Value(vp, NULL) == E_POINTER;
        vok = vok && vp->lpVtbl->get_IsReadOnly(vp, NULL) == E_POINTER;
        vok = vok && vp->lpVtbl->get_Value(vp, &bv) == S_OK && bv != NULL && SysStringLen(bv) == 0u;
        SysFreeString(bv); bv = NULL;
        vok = vok && vp->lpVtbl->get_IsReadOnly(vp, &ro) == S_OK && ro == TRUE;
        vok = vok && vp->lpVtbl->SetValue(vp, NULL) == E_INVALIDARG;
        vok = vok && vp->lpVtbl->SetValue(vp, L"hello") == UIA_E_INVALIDOPERATION && g_act_calls == 0u;

        VARIANT vv, vro, vh;
        VariantInit(&vv); VariantInit(&vro); VariantInit(&vh);
        vok = vok && tf->simple.lpVtbl->GetPropertyValue(&tf->simple, UI_UIA_ValueValuePropertyId, &vv) == S_OK
                  && vv.vt == VT_BSTR && vv.bstrVal && SysStringLen(vv.bstrVal) == 0u;
        vok = vok && tf->simple.lpVtbl->GetPropertyValue(&tf->simple, UI_UIA_ValueIsReadOnlyPropertyId, &vro) == S_OK
                  && vro.vt == VT_BOOL && vro.boolVal == VARIANT_TRUE;
        vok = vok && tf->simple.lpVtbl->GetPropertyValue(&tf->simple, UI_UIA_HelpTextPropertyId, &vh) == S_OK
                  && vh.vt == VT_EMPTY;
        VariantClear(&vv); VariantClear(&vro); VariantClear(&vh);

        // Populate UTF-8 text: Value updates and is not duplicated into HelpText.
        ns[0].value_at = 8u; ns[0].value_len = 15u;
        reset_counts();
        vok = vok && ui_win_a11y_update(pa, &ns[0], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false) && g_val_calls == 1u;
        vok = vok && vp->lpVtbl->get_Value(vp, &bv) == S_OK && bv != NULL && wcscmp(bv, L"hello caf\u00E9 \u65E5") == 0;
        SysFreeString(bv); bv = NULL;
        VariantInit(&vv); VariantInit(&vh);
        vok = vok && tf->simple.lpVtbl->GetPropertyValue(&tf->simple, UI_UIA_ValueValuePropertyId, &vv) == S_OK
                  && vv.vt == VT_BSTR && vv.bstrVal && wcscmp(vv.bstrVal, L"hello caf\u00E9 \u65E5") == 0;
        vok = vok && tf->simple.lpVtbl->GetPropertyValue(&tf->simple, UI_UIA_HelpTextPropertyId, &vh) == S_OK
                  && vh.vt == VT_EMPTY;
        VariantClear(&vv); VariantClear(&vh);

        // Clear value back to empty.
        ns[0].value_at = 0u; ns[0].value_len = 0u;
        vok = vok && ui_win_a11y_update(pa, &ns[0], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false);
        vok = vok && vp->lpVtbl->get_Value(vp, &bv) == S_OK && bv != NULL && SysStringLen(bv) == 0u;
        SysFreeString(bv); bv = NULL;

        // Read-only and disabled flags.
        ns[0].flags = UI_A11Y_FLAG_READ_ONLY;
        vok = vok && ui_win_a11y_update(pa, &ns[0], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false);
        ro = FALSE;
        vok = vok && vp->lpVtbl->get_IsReadOnly(vp, &ro) == S_OK && ro == TRUE
                  && vp->lpVtbl->SetValue(vp, L"x") == UIA_E_INVALIDOPERATION;

        ns[0].flags = UI_A11Y_FLAG_DISABLED;
        vok = vok && ui_win_a11y_update(pa, &ns[0], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false);
        vok = vok && vp->lpVtbl->SetValue(vp, L"x") == UIA_E_ELEMENTNOTENABLED;

        // Role change to Button makes held IValueProvider return UIA_E_NOTSUPPORTED.
        ns[0].role = UI_A11Y_ROLE_BUTTON; ns[0].flags = 0u;
        vok = vok && ui_win_a11y_update(pa, &ns[0], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false);
        vok = vok && vp->lpVtbl->get_Value(vp, &bv) == UIA_E_NOTSUPPORTED
                  && vp->lpVtbl->get_IsReadOnly(vp, &ro) == UIA_E_NOTSUPPORTED
                  && vp->lpVtbl->SetValue(vp, L"x") == UIA_E_NOTSUPPORTED;

        // Removal makes held IValueProvider return UIA_E_ELEMENTNOTAVAILABLE.
        uint64_t rem_tf = 10uLL;
        vok = vok && ui_win_a11y_update(pa, NULL, 0uLL, &rem_tf, 1uLL, NULL, 0uLL, 0uLL, false);
        vok = vok && vp->lpVtbl->get_Value(vp, &bv) == UIA_E_ELEMENTNOTAVAILABLE
                  && vp->lpVtbl->get_IsReadOnly(vp, &ro) == UIA_E_ELEMENTNOTAVAILABLE
                  && vp->lpVtbl->SetValue(vp, L"x") == UIA_E_ELEMENTNOTAVAILABLE;
        vp->lpVtbl->Release(vp);
    }

    // --- 7. IToggleProvider on AXCheckBox/Switch (keeping IInvokeProvider; absent on Button) ---
    bool tok = true;
    tok = tok && bt->simple.lpVtbl->GetPatternProvider(&bt->simple, UI_UIA_TogglePatternId, &pat) == S_OK && pat == NULL;
    bad_qi = (void *)(uintptr_t)1u;
    tok = tok && bt->simple.lpVtbl->QueryInterface(&bt->simple, &UIA_IID_Toggle, &bad_qi) == E_NOINTERFACE && bad_qi == NULL;

    IToggleProvider *tp = NULL;
    if (sw->simple.lpVtbl->GetPatternProvider(&sw->simple, UI_UIA_TogglePatternId, &pat) == S_OK && pat != NULL) {
        tok = tok && pat->lpVtbl->QueryInterface(pat, &UIA_IID_Toggle, (void **)&tp) == S_OK && tp != NULL;
        pat->lpVtbl->Release(pat);
        pat = NULL;
    } else {
        tok = false;
    }
    IInvokeProvider *ip = NULL;
    if (sw->simple.lpVtbl->GetPatternProvider(&sw->simple, UI_UIA_InvokePatternId, &pat) == S_OK && pat != NULL) {
        tok = tok && pat->lpVtbl->QueryInterface(pat, &UIA_IID_Invoke, (void **)&ip) == S_OK && ip != NULL;
        pat->lpVtbl->Release(pat);
        pat = NULL;
    } else {
        tok = false;
    }

    if (tp && ip) {
        IUnknown *u1 = NULL, *u2 = NULL;
        tok = tok && sw->simple.lpVtbl->QueryInterface(&sw->simple, &UIA_IID_IUnknown, (void **)&u1) == S_OK
                  && tp->lpVtbl->QueryInterface(tp, &UIA_IID_IUnknown, (void **)&u2) == S_OK
                  && u1 == u2;
        if (u1) u1->lpVtbl->Release(u1);
        if (u2) u2->lpVtbl->Release(u2);

        enum ToggleState ts = ToggleState_Indeterminate;
        tok = tok && tp->lpVtbl->get_ToggleState(tp, NULL) == E_POINTER;
        tok = tok && tp->lpVtbl->get_ToggleState(tp, &ts) == S_OK && ts == ToggleState_Off;

        VARIANT vts;
        VariantInit(&vts);
        tok = tok && sw->simple.lpVtbl->GetPropertyValue(&sw->simple, UI_UIA_ToggleStatePropertyId, &vts) == S_OK
                  && vts.vt == VT_I4 && vts.lVal == 0;
        VariantClear(&vts);

        g_act_calls = 0u; g_act_last = 0u; g_act_node = 0uLL;
        tok = tok && tp->lpVtbl->Toggle(tp) == S_OK
                  && g_act_calls == 1u && g_act_last == UI_A11Y_ACT_PRESS && g_act_node == 20uLL;
        tok = tok && ip->lpVtbl->Invoke(ip) == S_OK
                  && g_act_calls == 2u && g_act_last == UI_A11Y_ACT_PRESS && g_act_node == 20uLL;

        // Checked -> On, "mixed" -> Indeterminate.
        ns[1].flags = UI_A11Y_FLAG_CHECKED; ns[1].value_at = 0u; ns[1].value_len = 0u;
        tok = tok && ui_win_a11y_update(pa, &ns[1], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false);
        tok = tok && tp->lpVtbl->get_ToggleState(tp, &ts) == S_OK && ts == ToggleState_On;

        ns[1].flags = 0u; ns[1].value_at = 35u; ns[1].value_len = 5u;
        tok = tok && ui_win_a11y_update(pa, &ns[1], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false);
        tok = tok && tp->lpVtbl->get_ToggleState(tp, &ts) == S_OK && ts == ToggleState_Indeterminate;

        // Read-only -> Toggle and Invoke return UIA_E_INVALIDOPERATION without posting; state and focus stay available.
        ns[1].flags = UI_A11Y_FLAG_READ_ONLY | UI_A11Y_FLAG_CHECKED; ns[1].value_len = 0u;
        tok = tok && ui_win_a11y_update(pa, &ns[1], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false);
        tok = tok && tp->lpVtbl->Toggle(tp) == UIA_E_INVALIDOPERATION && g_act_calls == 2u
                  && ip->lpVtbl->Invoke(ip) == UIA_E_INVALIDOPERATION && g_act_calls == 2u
                  && tp->lpVtbl->get_ToggleState(tp, &ts) == S_OK && ts == ToggleState_On
                  && sw->frag.lpVtbl->SetFocus(&sw->frag) == S_OK
                  && g_act_calls == 3u && g_act_last == UI_A11Y_ACT_FOCUS && g_act_node == 20uLL;

        // Disabled (including with read-only) -> Toggle and Invoke return UIA_E_ELEMENTNOTENABLED; state remains readable.
        ns[1].flags = UI_A11Y_FLAG_DISABLED | UI_A11Y_FLAG_READ_ONLY | UI_A11Y_FLAG_CHECKED; ns[1].value_len = 0u;
        tok = tok && ui_win_a11y_update(pa, &ns[1], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false);
        tok = tok && tp->lpVtbl->Toggle(tp) == UIA_E_ELEMENTNOTENABLED && g_act_calls == 3u
                  && ip->lpVtbl->Invoke(ip) == UIA_E_ELEMENTNOTENABLED && g_act_calls == 3u
                  && tp->lpVtbl->get_ToggleState(tp, &ts) == S_OK && ts == ToggleState_On;

        // Role change to Button -> held IToggleProvider returns UIA_E_NOTSUPPORTED; Label -> held IInvokeProvider too.
        ns[1].role = UI_A11Y_ROLE_BUTTON; ns[1].flags = 0u;
        tok = tok && ui_win_a11y_update(pa, &ns[1], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false);
        tok = tok && tp->lpVtbl->Toggle(tp) == UIA_E_NOTSUPPORTED && g_act_calls == 3u
                  && tp->lpVtbl->get_ToggleState(tp, &ts) == UIA_E_NOTSUPPORTED;
        ns[1].role = UI_A11Y_ROLE_LABEL;
        tok = tok && ui_win_a11y_update(pa, &ns[1], 1uLL, NULL, 0uLL, pp, pp_len, 0uLL, false);
        tok = tok && ip->lpVtbl->Invoke(ip) == UIA_E_NOTSUPPORTED && g_act_calls == 3u;
    }

    // Clear sentinel HWND before destroy so UiaReturnRawElementProvider is not called on it.
    ui_win_a11y_set_hwnd(pa, NULL);
    ui_win_a11y_destroy(pa);
    if (tp) {
        enum ToggleState ts = ToggleState_On;
        tok = tok && tp->lpVtbl->Toggle(tp) == UIA_E_ELEMENTNOTAVAILABLE
                  && tp->lpVtbl->get_ToggleState(tp, &ts) == UIA_E_ELEMENTNOTAVAILABLE;
        tp->lpVtbl->Release(tp);
    }
    if (ip) ip->lpVtbl->Release(ip);

    vok = vok && tf->refs == 1 && bt->refs == 1 && lb->refs == 1;
    tok = tok && sw->refs == 1;
    (void)node_release_impl(tf);
    (void)node_release_impl(sw);
    (void)node_release_impl(bt);
    (void)node_release_impl(lb);

    *out_val_ok = vok;
    *out_tog_ok = tok;
    return vok && tok;
}

static bool test_title_and_new_roles(bool *out_title_ok, bool *out_roles_ok) {
    *out_title_ok = false;
    *out_roles_ok = false;

    UiWinA11y *ta = ui_win_a11y_create("Initial Title", mock_action, NULL);
    if (!ta) return false;
    ui_win_a11y_set_hwnd(ta, (void *)(uintptr_t)1u);

    IRawElementProviderSimple *root = (IRawElementProviderSimple *)ui_win_a11y_create_root_provider(ta);
    bool tok = (root != NULL);
    if (root) {
        VARIANT v;
        VariantInit(&v);
        tok = tok && SUCCEEDED(root->lpVtbl->GetPropertyValue(root, UI_UIA_NamePropertyId, &v))
                  && v.vt == VT_BSTR && v.bstrVal && wcscmp(v.bstrVal, L"Initial Title") == 0;
        (void)VariantClear(&v);

        reset_counts();
        ui_win_a11y_set_title(ta, "Initial Title"); // unchanged: no event
        tok = tok && g_root_name_calls == 0u;

        ui_win_a11y_set_title(ta, "Updated Title");
        tok = tok && g_root_name_calls == 1u && g_saw_root_updated;
        tok = tok && SUCCEEDED(root->lpVtbl->GetPropertyValue(root, UI_UIA_NamePropertyId, &v))
                  && v.vt == VT_BSTR && v.bstrVal && wcscmp(v.bstrVal, L"Updated Title") == 0;
        (void)VariantClear(&v);

        ui_win_a11y_set_title(ta, ""); // empty matches ui_win_a11y_create default
        tok = tok && g_root_name_calls == 2u;
        tok = tok && SUCCEEDED(root->lpVtbl->GetPropertyValue(root, UI_UIA_NamePropertyId, &v))
                  && v.vt == VT_BSTR && v.bstrVal && wcscmp(v.bstrVal, L"Blood UI") == 0;
        (void)VariantClear(&v);
        root->lpVtbl->Release(root);
    }

    static const uint8_t pool[] = "OptionLogo";
    UiA11yNode nodes[2];
    memset(nodes, 0, sizeof(nodes));
    nodes[0].id = 10uLL;
    nodes[0].role = UI_A11Y_ROLE_RADIO_BUTTON;
    nodes[0].flags = UI_A11Y_FLAG_CHECKED;
    nodes[0].label_at = 0u;
    nodes[0].label_len = 6u;
    nodes[1].id = 11uLL;
    nodes[1].role = UI_A11Y_ROLE_IMAGE;
    nodes[1].label_at = 6u;
    nodes[1].label_len = 4u;

    bool rok = ui_win_a11y_update(ta, nodes, 2uLL, NULL, 0uLL, pool, sizeof(pool) - 1u, 0uLL, false);
    UiWinUiaNode *rb = uia_node_create(ta, 10uLL);
    UiWinUiaNode *im = uia_node_create(ta, 11uLL);
    rok = rok && rb && im;
    if (rb && im) {
        VARIANT v;
        VariantInit(&v);
        rok = rok && SUCCEEDED(rb->simple.lpVtbl->GetPropertyValue(&rb->simple, UI_UIA_ControlTypePropertyId, &v))
                  && v.vt == VT_I4 && v.lVal == UI_UIA_RadioButtonControlTypeId;
        (void)VariantClear(&v);
        rok = rok && SUCCEEDED(rb->simple.lpVtbl->GetPropertyValue(&rb->simple, UI_UIA_IsKeyboardFocusablePropertyId, &v))
                  && v.vt == VT_BOOL && v.boolVal == VARIANT_TRUE;
        (void)VariantClear(&v);

        IInvokeProvider *ip = NULL;
        IToggleProvider *tp = NULL;
        g_act_calls = 0u; g_act_last = 0u; g_act_node = 0uLL;
        rok = rok && SUCCEEDED(rb->simple.lpVtbl->QueryInterface(&rb->simple, &UIA_IID_Invoke, (void **)&ip)) && ip != NULL;
        if (ip) {
            rok = rok && SUCCEEDED(ip->lpVtbl->Invoke(ip))
                      && g_act_calls == 1u && g_act_last == UI_A11Y_ACT_PRESS && g_act_node == 10uLL;
            ip->lpVtbl->Release(ip);
        }
        rok = rok && rb->simple.lpVtbl->QueryInterface(&rb->simple, &UIA_IID_Toggle, (void **)&tp) == E_NOINTERFACE && tp == NULL;

        rok = rok && SUCCEEDED(im->simple.lpVtbl->GetPropertyValue(&im->simple, UI_UIA_ControlTypePropertyId, &v))
                  && v.vt == VT_I4 && v.lVal == UI_UIA_ImageControlTypeId;
        (void)VariantClear(&v);
        rok = rok && SUCCEEDED(im->simple.lpVtbl->GetPropertyValue(&im->simple, UI_UIA_NamePropertyId, &v))
                  && v.vt == VT_BSTR && v.bstrVal && wcscmp(v.bstrVal, L"Logo") == 0;
        (void)VariantClear(&v);
        rok = rok && SUCCEEDED(im->simple.lpVtbl->GetPropertyValue(&im->simple, UI_UIA_IsKeyboardFocusablePropertyId, &v))
                  && v.vt == VT_BOOL && v.boolVal == VARIANT_FALSE;
        (void)VariantClear(&v);
        ip = NULL;
        rok = rok && im->simple.lpVtbl->QueryInterface(&im->simple, &UIA_IID_Invoke, (void **)&ip) == E_NOINTERFACE && ip == NULL;
    }
    if (rb) (void)node_release_impl(rb);
    if (im) (void)node_release_impl(im);

    ui_win_a11y_set_hwnd(ta, NULL);
    ui_win_a11y_destroy(ta);
    *out_title_ok = tok;
    *out_roles_ok = rok;
    return tok && rok;
}

int main(void) {
    // 0. Destroying an a11y tree (and updating its title) before UIA is ever queried
    //    must not load uiautomationcore.dll or call UiaReturnRawElementProvider.
    bool ok_lazy = (GetModuleHandleW(L"uiautomationcore.dll") == NULL) && (uia_api_if_loaded() == NULL);
    UiWinA11y *lazy = ui_win_a11y_create("Lazy", NULL, NULL);
    if (lazy) {
        ui_win_a11y_set_hwnd(lazy, (void *)(uintptr_t)1u);
        ui_win_a11y_set_title(lazy, "Lazy Renamed");
        ui_win_a11y_destroy(lazy);
    } else {
        ok_lazy = false;
    }
    ok_lazy = ok_lazy && (uia_api_if_loaded() == NULL) && (g_uia_api.mod == NULL)
           && (GetModuleHandleW(L"uiautomationcore.dll") == NULL);

    const UiUiaApi *real_api = uia_api();
    bool loaded_ok = real_api && real_api->raise_structure_changed != NULL
                  && real_api->raise_property_changed != NULL
                  && real_api->clients_listening != NULL;

    g_uia_api.clients_listening = mock_clients_listening;
    g_uia_api.raise_structure_changed = mock_raise_structure;
    g_uia_api.raise_property_changed = mock_raise_prop;
    g_uia_api.raise_event = mock_raise_event;

    UiWinA11y *a = ui_win_a11y_create("UIA Spill Test", NULL, NULL);
    if (!a) return 1;
    ui_win_a11y_set_hwnd(a, (void *)(uintptr_t)1u);

    // 1. Insert 130 switches -> structure event only, no property events.
    static const uint8_t pool[] = "AB";
    UiA11yNode batch[135];
    memset(batch, 0, sizeof(batch));
    for (uint32_t i = 0u; i < 130u; i++) {
        batch[i].id = (uint64_t)(i + 1u);
        batch[i].role = UI_A11Y_ROLE_SWITCH;
        batch[i].label_at = 0u; batch[i].label_len = 1u;
        batch[i].value_at = 0u; batch[i].value_len = 1u;
    }
    reset_counts();
    bool ok1 = ui_win_a11y_update(a, batch, 130uLL, NULL, 0uLL, pool, 2uLL, 0uLL, false)
            && g_struct_calls == 1u && g_prop_calls == 0u;

    // 2. Toggle 65 switches, then append 5 mutated duplicates after the 64-entry spill boundary
    //    (renaming nodes 1..5 to "B" and flipping node 1 back to unchecked) to verify coalescing
    //    and flag OR-ing on the heap-spilled buffer without duplicate toggle emissions.
    for (uint32_t i = 0u; i < 65u; i++) batch[i].flags = UI_A11Y_FLAG_CHECKED;
    for (uint32_t i = 0u; i < 5u; i++) {
        batch[65u + i] = batch[i];
        batch[65u + i].label_at = 1u;
    }
    batch[65u].flags = 0u;
    reset_counts();
    bool ok65 = ui_win_a11y_update(a, batch, 70uLL, NULL, 0uLL, pool, 2uLL, 0uLL, false)
             && g_struct_calls == 0u && g_prop_calls == 70u
             && g_toggle_calls == 65u && g_name_calls == 5u && g_node1_toggle_val == 0;
    for (uint32_t i = 1u; i <= 65u; i++) ok65 = ok65 && (g_seen_toggle[i] == 1u);
    for (uint32_t i = 2u; i <= 65u; i++) ok65 = ok65 && (g_seen_toggle_on[i] == 1u);

    // 3. Update all 130 switches (spills 64 -> 128 -> 256 via realloc):
    //    nodes 2..65 toggle 1->0 (64), nodes 66..130 toggle 0->1 (65) => 129 toggles;
    //    nodes 1..5 rename "B"->"A" (5), node 6 renames "A"->"B" (1) => 6 names;
    //    node 6 clears value "A"->"" => 1 value (total 136 prop calls) + 1 focus.
    for (uint32_t i = 0u; i < 130u; i++) {
        batch[i].id = (uint64_t)(i + 1u);
        batch[i].flags = (i < 65u) ? 0u : UI_A11Y_FLAG_CHECKED;
        batch[i].label_at = 0u; batch[i].label_len = 1u;
        batch[i].value_at = 0u; batch[i].value_len = 1u;
    }
    batch[5].label_at = 1u; batch[5].label_len = 1u;
    batch[5].value_len = 0u;
    reset_counts();
    bool ok130 = ui_win_a11y_update(a, batch, 130uLL, NULL, 0uLL, pool, 2uLL, 5uLL, true)
              && g_struct_calls == 0u && g_prop_calls == 136u
              && g_toggle_calls == 129u && g_name_calls == 6u && g_val_calls == 1u
              && g_saw_name_b && g_saw_val_empty && g_focus_calls == 1u;
    for (uint32_t i = 66u; i <= 130u; i++) ok130 = ok130 && (g_seen_toggle_on[i] == 1u);

    // 4. Clearing hwnd during the first property (Name) of a multi-property node inside a spilled
    //    65-node batch stops Value, ToggleState, remaining nodes, and trailing focus without deadlock.
    for (uint32_t i = 0u; i < 65u; i++) batch[i].flags ^= UI_A11Y_FLAG_CHECKED;
    batch[0].label_at = 1u; batch[0].value_at = 1u;
    reset_counts();
    g_detach_target = a;
    g_detach_after = 1u;
    bool ok_det = ui_win_a11y_update(a, batch, 65uLL, NULL, 0uLL, pool, 2uLL, 9uLL, true)
               && g_prop_calls == 1u && g_last_prop_id == UI_UIA_NamePropertyId
               && g_val_calls == 0u && g_toggle_calls == 0u && g_focus_calls == 0u;

    // 4b. Clearing hwnd during Value (second prop of a multi-property node) stops ToggleState too.
    ui_win_a11y_set_hwnd(a, (void *)(uintptr_t)1u);
    batch[0].label_at = 0u; batch[0].value_at = 0u; batch[0].flags ^= UI_A11Y_FLAG_CHECKED;
    reset_counts();
    g_detach_target = a;
    g_detach_after = 2u;
    ok_det = ok_det && ui_win_a11y_update(a, batch, 1uLL, NULL, 0uLL, pool, 2uLL, 11uLL, true)
          && g_prop_calls == 2u && g_last_prop_id == UI_UIA_ValueValuePropertyId
          && g_toggle_calls == 0u && g_focus_calls == 0u;

    ui_win_a11y_set_hwnd(a, NULL);
    ui_win_a11y_destroy(a);

    // 5. OOM state coalesces already-recorded IDs and refuses new growth.
    UiUiaPropBuf pb;
    uia_prop_buf_init(&pb);
    bool sc = false;
    uia_record_prop_change(&pb, &sc, 42uLL, true, false, false);
    pb.oom = true;
    uia_record_prop_change(&pb, &sc, 42uLL, false, true, false);
    uia_record_prop_change(&pb, &sc, 99uLL, true, false, false);
    bool ok_oom = pb.len == 1u && pb.items[0].name && pb.items[0].value && !pb.items[0].toggle;
    uia_prop_buf_free(&pb);

    bool ok_val = false, ok_tog = false;
    (void)test_value_and_toggle_patterns(&ok_val, &ok_tog);

    bool ok_title = false, ok_roles = false;
    (void)test_title_and_new_roles(&ok_title, &ok_roles);

    bool ok_polish = ok_lazy && ok_title && ok_roles;
    bool ok = loaded_ok && ok1 && ok65 && ok130 && ok_det && ok_oom && ok_val && ok_tog && ok_polish;
    printf("smoke_uia_win: loaded=%d insert=%d spill65=%d spill130=%d detach=%d oom=%d value=%d toggle=%d -> %s\n",
           loaded_ok, ok1, ok65, ok130, ok_det, ok_oom, ok_val, ok_tog, ok ? "ok" : "FAILED");
    printf("smoke_uia_win[polish]: lazy=%d title=%d roles=%d -> %s\n",
           ok_lazy, ok_title, ok_roles, ok_polish ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
