/* Why this file is here: the toolkit (Blood 0.0.28) and the standard library lack these things, so Windows is asked
   itself. Each part can go when Blood can do the same. Only Windows is asked; on the other systems the calls do nothing,
   and where there is a program for it, proc.blood runs that.

   cp_window_state, cp_window_maximize
       The toolkit knows whether the window is maximized, to draw its buttons, but does not tell the app, and has no call
       to maximize it. Without this a maximized window comes back after a restart as a normal one of nearly that size.
       Upstream: https://github.com/anomalyco/blood/issues/10829 (open)
   cp_window_enable
       The file dialogs of `ui.desktop` have no owner, so Windows lets the user click in our window behind them.
       Upstream: https://github.com/anomalyco/blood/issues/3081 (open)
   cp_window_open
       `ui.desktop.open_url` takes only web and mail addresses, and `reveal_file` only selects a file in the Explorer.
       Neither opens a file with its program, or a folder.
       Upstream: https://github.com/anomalyco/blood/issues/9477 asked for folders (closed as not planned)
   cp_window_grab
       `ui.PointerCursor` has an arrow, a pointing finger, a text bar and two edges, but no hand that holds something.
       Windows has none either, so it is drawn here.
       Upstream: https://github.com/anomalyco/blood/issues/3251 (open) asks for `Grab` and `Grabbing`, among others.
   cp_window_properties, cp_window_trash, cp_window_drives
       There is no call for the properties of a file, for the Recycle Bin (`std.sys.Fs.remove` deletes for good), or for
       the letters of the drives. Upstream: no issue was found for any of these.
   cp_window_fonts
       The toolkit takes a font by its name, but does not tell which ones there are. It looks them up with DirectWrite,
       so the names come from there too. The header of DirectWrite is only for C++, hence the numbers of its methods. */

#include <stddef.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <string.h>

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

/* The path as Windows wants it. Returns 0 when it is none. */
static int widen(const unsigned char *path, size_t n, WCHAR wide[32768]) {
    if (n == 0 || n > 32000) return 0;
    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)path, (int)n, wide, 32767);
    if (len <= 0) return 0;
    wide[len] = 0;
    for (int i = 0; i < len; i++) {
        if (wide[i] == 0) return 0;
        if (wide[i] == L'/') wide[i] = L'\\';
    }
    return 1;
}

/* Opens a file or a folder as a double click in the Explorer does. Tells whether the system could. */
unsigned cp_window_open(const unsigned char *path, size_t n) {
    WCHAR wide[32768];
    if (!widen(path, n, wide)) return 0;
    return (INT_PTR)ShellExecuteW(own(), NULL, wide, NULL, NULL, SW_SHOWNORMAL) > 32;
}

/* Opens the window with the properties of a file or a folder. Tells whether the system could. */
unsigned cp_window_properties(const unsigned char *path, size_t n) {
    WCHAR wide[32768];
    SHELLEXECUTEINFOW what;
    if (!widen(path, n, wide)) return 0;
    ZeroMemory(&what, sizeof what);
    what.cbSize = sizeof what;
    what.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_FLAG_NO_UI;
    what.hwnd = own();
    what.lpVerb = L"properties";
    what.lpFile = wide;
    what.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&what) != 0;
}

/* Puts a file or a folder into the Recycle Bin. 0: it did not work, 1: done, 2: the user said no. Windows asks
   by itself when there is no bin for that drive, because then it would be gone for good. */
unsigned cp_window_trash(const unsigned char *path, size_t n) {
    WCHAR wide[32768];
    SHFILEOPSTRUCTW what;
    if (!widen(path, n, wide)) return 0;
    /* A list of names, which ends with an empty one. */
    wide[lstrlenW(wide) + 1] = 0;
    ZeroMemory(&what, sizeof what);
    what.hwnd = own();
    what.wFunc = FO_DELETE;
    what.pFrom = wide;
    what.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_NOERRORUI | FOF_SILENT;
    int code = SHFileOperationW(&what);
    if (what.fAnyOperationsAborted || code == ERROR_CANCELLED) return 2;
    return code == 0;
}

/* A closed hand: X is black, . is white. */
static const char *const HAND[16] = {
    "                ",
    "                ",
    "                ",
    "    XX XX XX    ",
    "   X..X..X..XX  ",
    "   X........X.X ",
    "    X.........X ",
    "   XX.........X ",
    "  X...........X ",
    "  X...........X ",
    "  X..........X  ",
    "   X.........X  ",
    "    X.......X   ",
    "     X......X   ",
    "     X......X   ",
    "                ",
};

/* The hand in the size that pointers have on a screen of this density, or NULL. */
static HCURSOR hand(UINT dpi) {
    static HCURSOR made = NULL;
    static UINT made_for = 0;
    static BYTE keep[128 * 16], ink[128 * 16];
    if (made && made_for == dpi) return made;
    int size = GetSystemMetricsForDpi(SM_CXCURSOR, dpi);
    if (size < 16 || size > 128) size = 32;
    /* A pointer is 32 wide, of which the hand takes the 16 in the middle. */
    int wide = size / 2, from = (size - wide) / 2, row = (size + 15) / 16 * 2;
    memset(keep, 0xff, sizeof keep);
    memset(ink, 0, sizeof ink);
    for (int y = 0; y < wide; y++) for (int x = 0; x < wide; x++) {
        char c = HAND[y * 16 / wide][x * 16 / wide];
        if (c == ' ') continue;
        int at = (from + y) * row + (from + x) / 8;
        BYTE bit = (BYTE)(0x80 >> ((from + x) % 8));
        keep[at] &= (BYTE)~bit;
        if (c == '.') ink[at] |= bit;
    }
    HCURSOR next = CreateCursor(NULL, size / 2, size / 2, size, size, keep, ink);
    if (!next) return made;
    if (made) DestroyCursor(made);
    made = next;
    made_for = dpi;
    return made;
}

/* Shows the hand that holds something. While a button is down Windows does not ask for the shape, so it stays until
   the toolkit sets another one. */
void cp_window_grab(void) {
    HWND window = own();
    HCURSOR shape = window && GetCapture() == window ? hand(GetDpiForWindow(window)) : NULL;
    if (shape) SetCursor(shape);
}

/* A bit for each letter that has a drive, A first. */
unsigned cp_window_drives(void) { return GetLogicalDrives(); }

HRESULT WINAPI DWriteCreateFactory(int type, const GUID *id, void **factory);

/* Method number `n` of a COM object, with this type. */
#define METHOD(object, n, type) ((type)(*(void ***)(object))[n])
typedef HRESULT(WINAPI *Get)(void *, void *);
typedef HRESULT(WINAPI *GetAt)(void *, UINT32, void *);
typedef UINT32(WINAPI *Count)(void *);

static void drop(void *object) {
    if (object) METHOD(object, 2, ULONG(WINAPI *)(void *))(object);
}

/* Whether the letters of a family all have the same width. Symbols are no letters. */
static int is_mono(void *family) {
    static const GUID font1 = {0xacd16696, 0x8c14, 0x4f5d, {0x87, 0x7e, 0xfe, 0x3f, 0xc1, 0xd3, 0x27, 0x38}};
    void *font = NULL, *more = NULL;
    BOOL letter = FALSE;
    int mono = 0;
    /* GetFirstMatchingFont: normal weight, width and style. */
    if (FAILED(METHOD(family, 7, HRESULT(WINAPI *)(void *, int, int, int, void **))(family, 400, 5, 0, &font)) || !font) return 0;
    /* IsSymbolFont, HasCharacter, and IsMonospacedFont of IDWriteFont1. */
    if (!METHOD(font, 7, BOOL(WINAPI *)(void *))(font) && SUCCEEDED(METHOD(font, 12, GetAt)(font, 'm', &letter)) && letter
        && SUCCEEDED(METHOD(font, 0, HRESULT(WINAPI *)(void *, const GUID *, void **))(font, &font1, &more)) && more)
        mono = METHOD(more, 17, BOOL(WINAPI *)(void *))(more) != 0;
    drop(more);
    drop(font);
    return mono;
}

/* The name of a family in UTF-8, in English where it has one. Returns its length without the zero. */
static int name_of(void *family, char *out, int room) {
    void *names = NULL;
    UINT32 i = 0;
    BOOL there = FALSE;
    WCHAR wide[128];
    int n = 0;
    if (FAILED(METHOD(family, 6, Get)(family, &names)) || !names) return 0;
    if (FAILED(METHOD(names, 4, HRESULT(WINAPI *)(void *, const WCHAR *, UINT32 *, BOOL *))(names, L"en-us", &i, &there)) || !there) i = 0;
    if (SUCCEEDED(METHOD(names, 8, HRESULT(WINAPI *)(void *, UINT32, WCHAR *, UINT32))(names, i, wide, 128)))
        n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, room, NULL, NULL);
    drop(names);
    return n > 0 ? n - 1 : 0;
}

/* Writes the names of the fonts whose letters all have the same width, one in each line. */
unsigned cp_window_fonts(unsigned char *out, size_t room) {
    static const GUID id = {0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};
    void *factory = NULL, *all = NULL;
    size_t used = 0;
    if (FAILED(DWriteCreateFactory(0, &id, &factory)) || !factory) return 0;
    /* GetSystemFontCollection, GetFontFamilyCount, GetFontFamily. */
    if (SUCCEEDED(METHOD(factory, 3, HRESULT(WINAPI *)(void *, void **, BOOL))(factory, &all, FALSE)) && all) {
        UINT32 count = METHOD(all, 3, Count)(all);
        for (UINT32 i = 0; i < count && used + 1 < room; i++) {
            void *family = NULL;
            if (FAILED(METHOD(all, 4, GetAt)(all, i, &family)) || !family) continue;
            if (is_mono(family)) {
                int n = name_of(family, (char *)out + used, (int)(room - used - 1));
                if (n > 0) {
                    used += (size_t)n;
                    out[used++] = '\n';
                }
            }
            drop(family);
        }
    }
    drop(all);
    drop(factory);
    return (unsigned)used;
}
#else
unsigned cp_window_state(void) { return 0; }
unsigned cp_window_maximize(void) { return 1; }
void cp_window_enable(unsigned on) { (void)on; }
unsigned cp_window_open(const unsigned char *path, size_t n) { (void)path; (void)n; return 0; }
unsigned cp_window_properties(const unsigned char *path, size_t n) { (void)path; (void)n; return 0; }
unsigned cp_window_trash(const unsigned char *path, size_t n) { (void)path; (void)n; return 0; }
void cp_window_grab(void) { }
unsigned cp_window_drives(void) { return 0; }
unsigned cp_window_fonts(unsigned char *out, size_t room) { (void)out; (void)room; return 0; }
#endif
