// Shared HarfBuzz UTF-8 shaping for text_linux.c and wgpu_linux.c (header-only so wgpu_linux.c
// need not link text_linux.c).
#ifndef BLOOD_UI_HB_LINUX_H
#define BLOOD_UI_HB_LINUX_H

#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Clears 'buf', adds 'len' UTF-8 bytes from 's' with monotone-character clusters, guesses segment
// properties, and shapes with 'hb'.
static inline void ui_hb_shape_utf8(
    hb_font_t *hb, FT_Face ft, hb_buffer_t *buf, const uint8_t *s, uint32_t len
) {
    // Fixed-width fonts such as Nimbus Mono PS fold "fi" into a single-cell glyph under liga/clig.
    // Disable both for fixed-width faces while keeping rlig, calt, and proportional faces intact.
    static const hb_feature_t k_fixed_width_features[2] = {
        { HB_TAG('l', 'i', 'g', 'a'), 0u, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END },
        { HB_TAG('c', 'l', 'i', 'g'), 0u, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END },
    };
    hb_buffer_clear_contents(buf);
    // Keep control bytes in their own clusters so a following combining mark (including in RTL)
    // is never mistaken for the control byte when suppressing tabs, CR, and LF.
    hb_buffer_set_cluster_level(buf, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_CHARACTERS);
    // HarfBuzz's UTF-8 entry points take int lengths; a run longer than int can hold is cut there.
    int hb_len = len > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)len;
    hb_buffer_add_utf8(buf, (const char *)s, hb_len, 0, hb_len);
    hb_buffer_guess_segment_properties(buf);
    bool fixed = ft != NULL && FT_IS_FIXED_WIDTH(ft);
    hb_shape(hb, buf, fixed ? k_fixed_width_features : NULL, fixed ? 2u : 0u);
}

#endif
