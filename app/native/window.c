/* What the toolkit does not do with the window: tell whether it is maximized, and turn it off for a dialog. Only Windows is asked so far. */

#ifdef _WIN32
#include <windows.h>

static BOOL CALLBACK look(HWND window, LPARAM found) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    if (process != GetCurrentProcessId() || !IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return TRUE;
    *(HWND *)found = window;
    return FALSE;
}

/* The window of the app, or NULL while there is none. */
static HWND own(void) {
    static HWND window = NULL;
    if (!window || !IsWindow(window)) {
        window = NULL;
        EnumWindows(look, (LPARAM)&window);
    }
    return window;
}

/* 0: neither, 1: maximized, 2: minimized. */
unsigned cp_window_state(void) {
    HWND window = own();
    if (!window) return 0;
    return IsIconic(window) ? 2 : IsZoomed(window) ? 1 : 0;
}

/* Tells whether there was a window to maximize. */
unsigned cp_window_maximize(void) {
    HWND window = own();
    if (!window) return 0;
    ShowWindow(window, SW_MAXIMIZE);
    return 1;
}

/* Another window may have come to the front while this one was off. */
void cp_window_enable(unsigned on) {
    HWND window = own();
    if (!window) return;
    EnableWindow(window, on != 0);
    if (on) SetForegroundWindow(window);
}
#else
unsigned cp_window_state(void) { return 0; }
unsigned cp_window_maximize(void) { return 1; }
void cp_window_enable(unsigned on) { (void)on; }
#endif
