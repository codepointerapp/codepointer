#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// Unicode fallbacks for hosts without a native symbol API.
typedef struct UiIconMap {
    const char *name;
    const char *utf8; // Standard Unicode glyph covered by system sans / DejaVu Sans
} UiIconMap;

static const UiIconMap k_ui_icon_map[] = {
    { "star",                       "\xE2\x98\x86" }, // ☆
    { "star.fill",                  "\xE2\x98\x85" }, // ★
    { "folder",                     "\xE2\x96\xA1" }, // □
    { "folder.fill",                "\xE2\x96\xA0" }, // ■
    { "doc",                        "\xE2\x96\xA1" }, // □
    { "doc.fill",                   "\xE2\x96\xA0" }, // ■
    { "doc.text",                   "\xE2\x96\xA1" }, // □
    { "doc.on.doc",                 "\xE2\x96\xA1" }, // □
    { "arrow.up",                   "\xE2\x86\x91" }, // ↑
    { "arrow.down",                 "\xE2\x86\x93" }, // ↓
    { "arrow.left",                 "\xE2\x86\x90" }, // ←
    { "arrow.right",                "\xE2\x86\x92" }, // →
    { "arrow.clockwise",            "\xE2\x86\xBB" }, // ↻
    { "arrow.counterclockwise",     "\xE2\x86\xBA" }, // ↺
    { "arrow.up.message.fill",      "\xE2\x86\x91" }, // ↑
    { "arrow.down.circle",          "\xE2\x86\x93" }, // ↓
    { "chevron.up",                 "\xE2\x96\xB4" }, // ▴
    { "chevron.down",               "\xE2\x96\xBE" }, // ▾
    { "chevron.left",               "\xE2\x97\x82" }, // ◂
    { "chevron.right",              "\xE2\x96\xB8" }, // ▸
    { "chevron.down.square.fill",   "\xE2\x96\xBE" }, // ▾
    { "chevron.right.square.fill",  "\xE2\x96\xB8" }, // ▸
    { "plus",                       "+" },
    { "plus.circle",                "+" },
    { "plus.circle.fill",           "+" },
    { "minus",                      "-" },
    { "minus.circle",               "-" },
    { "xmark",                      "\xC3\x97" },     // ×
    { "xmark.circle",               "\xC3\x97" },     // ×
    { "xmark.circle.fill",          "\xC3\x97" },     // ×
    { "checkmark",                  "\xE2\x9C\x93" }, // ✓
    { "checkmark.circle",           "\xE2\x9C\x93" }, // ✓
    { "checkmark.circle.fill",      "\xE2\x9C\x93" }, // ✓
    { "magnifyingglass",            "?" },
    { "gear",                       "\xE2\x9A\x99" }, // ⚙
    { "gearshape",                  "\xE2\x9A\x99" }, // ⚙
    { "gearshape.fill",             "\xE2\x9A\x99" }, // ⚙
    { "trash",                      "\xC3\x97" },     // ×
    { "trash.fill",                 "\xC3\x97" },     // ×
    { "pencil",                     "\xE2\x9C\x8E" }, // ✎
    { "square.and.pencil",          "\xE2\x9C\x8E" }, // ✎
    { "paperplane",                 "\xE2\x96\xB8" }, // ▸
    { "paperplane.fill",            "\xE2\x96\xB8" }, // ▸
    { "bell",                       "!" },
    { "bell.fill",                  "!" },
    { "sparkles",                   "*" },
    { "bolt",                       "\xE2\x9A\xA1" }, // ⚡
    { "bolt.fill",                  "\xE2\x9A\xA1" }, // ⚡
    { "flame",                      "*" },
    { "flame.fill",                 "*" },
    { "pin",                        "\xE2\x97\x86" }, // ◆
    { "pin.fill",                   "\xE2\x97\x86" }, // ◆
    { "slider.horizontal.3",        "\xE2\x89\xA1" }, // ≡
    { "rectangle.split.2x1.fill",   "\xE2\x97\xAB" }, // ◫
    { "text.alignleft",             "\xE2\x98\xB0" }, // ☰
    { "message",                    "\xE2\x80\xA2" }, // •
    { "message.fill",               "\xE2\x80\xA2" }, // •
    { "bubble.left",                "\xE2\x80\xA2" }, // •
    { "bubble.left.fill",           "\xE2\x80\xA2" }, // •
    { "info.circle",                "\xE2\x84\xB9" }, // ℹ
    { "exclamationmark.triangle",   "\xE2\x9A\xA0" }, // ⚠
    { "play.fill",                  "\xE2\x96\xB6" }, // ▶
    { "pause.fill",                 "=" },
    { "stop.fill",                  "\xE2\x96\xA0" }, // ■
    { "ellipsis",                   "\xE2\x80\xA6" }, // …
    { "line.3.horizontal",          "\xE2\x98\xB0" }, // ☰
    { "sidebar.left",               "\xE2\x97\xAB" }, // ◫
    { "terminal",                   ">" },
    { "terminal.fill",              ">" },
    { "lock",                       "\xE2\x80\xA2" }, // •
    { "lock.fill",                  "\xE2\x80\xA2" }, // •
    { "eye",                        "o" },
    { "eye.slash",                  "-" },
    { "link",                       "#" },
    { "globe",                      "o" },
    { "clock",                      "o" },
    { "calendar",                   "#" },
    { "person",                     "o" },
    { "person.fill",                "o" },
    { "house",                      "^" },
    { "house.fill",                 "^" },
    { "square.and.arrow.up",        "^" },
    { "tray",                       "=" },
};

static inline bool ui_icon_is_folder(const uint8_t *name, uint32_t len) {
    if (len == 6u && memcmp(name, "folder", 6u) == 0) return true;
    return len > 0u && (name[len - 1u] == '/' || name[len - 1u] == '\\');
}

static inline bool ui_is_ascii_keycap(const uint8_t *s, size_t len) {
    if (!s || len < 4u) return false;
    bool base = (s[0] == '#' || s[0] == '*' || (s[0] >= '0' && s[0] <= '9'));
    if (!base) return false;
    if (len == 4u) return s[1] == 0xE2u && s[2] == 0x83u && s[3] == 0xA3u; // [0-9#*] + U+20E3
    if (len == 7u) return s[1] == 0xEFu && s[2] == 0xB8u && s[3] == 0x8Fu
                       && s[4] == 0xE2u && s[5] == 0x83u && s[6] == 0xA3u; // [0-9#*] + VS16 + U+20E3
    return false;
}

static inline const char *ui_lookup_symbol(const uint8_t *name, uint32_t len) {
    size_t n = sizeof(k_ui_icon_map) / sizeof(k_ui_icon_map[0]);
    for (size_t i = 0u; i < n; i++) {
        size_t kl = strlen(k_ui_icon_map[i].name);
        if (kl == (size_t)len && memcmp(k_ui_icon_map[i].name, name, kl) == 0) {
            return k_ui_icon_map[i].utf8;
        }
    }
    return "\xE2\x80\xA2"; // • neutral fallback for unmapped SF Symbols
}
