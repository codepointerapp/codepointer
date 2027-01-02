// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 Diego Iastrubni <diegoiast@gmail.com>

// litehtml without a window. The app gives it a page and a width, and takes back a list of what to draw.
//
// litehtml asks for the width of every word while it lays them out, and the toolkit of the app can only measure while
// it draws. So the app is told which letters there are, and the page is laid out again when their widths are others
// than what was taken before. It is letters and not words because the toolkit (Blood 0.0.28) measures up to 256 new
// texts in one pass, and keeps 1024: a long page has more words than that. What is lost is the kerning inside a word.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <algorithm>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "litehtml.h"
#include "el_text.h"
#include "render_item.h"

// A style for Markdown that looks like the one of GitHub. build.sh makes it.
extern const char github_like[];

namespace {

// These two are in litehtml.blood too.
struct Op {
    uint32_t kind = 0;
    float x = 0, y = 0, w = 0, h = 0;
    uint32_t color = 0;
    uint32_t from = 0, len = 0;
    uint32_t face = 0;
    float size = 0;
};
struct Letter {
    uint32_t from = 0, len = 0;
    uint32_t face = 0;
    float size = 0;
};

enum Kind : uint32_t { Box, Text, Frame, Picture };
enum Mouse : uint32_t { Move, Down, Up, Twice, Cancel, Leave };
enum Face : uint32_t { Bold = 1, Italic = 2, Mono = 4 };

// More pages than are seen at once. One that fell out is made again from its text.
constexpr size_t most_pages = 8;
struct Font {
    uint32_t face;
    float size;
    int lines;
    // The first font with the same letters, whatever its lines.
    uint64_t letters = 0;
};

uint32_t packed(const litehtml::web_color &c) {
    return uint32_t(c.alpha) << 24 | uint32_t(c.blue) << 16 | uint32_t(c.green) << 8 | c.red;
}

std::string upper(std::string text) {
    for (char &c : text) {
        if (c >= 'a' && c <= 'z') {
            c -= 'a' - 'A';
        }
    }
    return text;
}

class Page : public litehtml::document_container {
public:
    uint64_t id = 0;
    uint64_t rev = 0;

    void load(uint64_t new_rev, uint32_t look, std::string_view new_css, std::string_view new_html) {
        rev = new_rev;
        css = look == 1 ? github_like : "";
        css += new_css;
        html = new_html;
        doc = nullptr;
    }

    void picture(std::string_view src, float w, float h) {
        auto &size = pictures[std::string(src)];
        if (size.width != litehtml::pixel_t(w) || size.height != litehtml::pixel_t(h)) {
            size = {w, h};
            doc = nullptr;
        }
    }

    // Tells how high the page is.
    float layout(float w) {
        if (!doc || w != width) {
            width = w;
            if (!doc) {
                // Of texts that were here before.
                if (widths.size() > 600) {
                    widths.clear();
                }
                doc = litehtml::document::createFromString(html.c_str(), this, litehtml::master_css, css);
            }
            doc->render(width);
            redraw();
        }
        return doc->height();
    }

    void measured(const float *all, size_t n) {
        bool other = false;
        for (size_t i = 0; i < std::min(n, order.size()); i++) {
            if (*order[i] != all[i]) {
                *order[i] = all[i];
                other = true;
            }
        }
        if (other) {
            doc = nullptr;
        }
    }

    // Tells what the mouse is over: 0 for nothing, 1 for text, 2 for a link.
    uint32_t mouse(uint32_t what, float x, float y, bool extend) {
        clicked.clear();
        if (!doc || !doc->root_render()) {
            return 0;
        }
        const auto keys = extend ? litehtml::mouse_modifier_shift : litehtml::mouse_modifier_none;
        bool other = false;
        switch (what) {
        case Move: other = doc->on_mouse_over(x, y, x, y, keys, nullptr); break;
        case Down: other = doc->on_lbutton_down(x, y, x, y, keys, nullptr); break;
        case Up: other = doc->on_lbutton_up(x, y, x, y, keys, nullptr); break;
        case Twice: other = doc->on_lbutton_double_click(x, y, x, y, keys, nullptr); break;
        case Cancel: other = doc->on_button_cancel(nullptr); break;
        default: other = doc->on_mouse_leave(nullptr); cursor.clear();
        }
        over.clear();
        if (what < Cancel) {
            for (auto el = doc->root_render()->get_element_by_point(x, y, x, y, x, y, nullptr); el; el = el->parent()) {
                if (const char *to = el->get_attr("href")) {
                    over = to;
                    break;
                }
            }
        }
        if (other) {
            redraw();
        }
        return cursor == "pointer" ? 2 : cursor == "text" ? 1 : 0;
    }
    void select_all() {
        if (doc && doc->select_all_text()) {
            redraw();
        }
    }
    std::string selected() {
        if (!doc || doc->get_selection().empty()) {
            return {};
        }
        // `get_selection` leaves out a space where a line ends, so there are no such lines meanwhile.
        doc->render(1e6f);
        const std::string text = doc->get_selection();
        doc->render(width);
        return text;
    }

    // The link under the mouse, and the one that the last mouse event clicked.
    std::string over, clicked;

    std::vector<Op> ops;
    std::string written;
    std::vector<Letter> letters;
    std::string letter_text;
    // The colour behind all of it, or 0.
    uint32_t ground = 0;
    // How often it was laid out.
    uint64_t count = 0;

    // What litehtml asks for

    litehtml::uint_ptr create_font(const litehtml::font_description &d, const litehtml::document *, litehtml::font_metrics *fm) override {
        const bool mono = d.family.find("mono") != std::string::npos;
        Font f{(d.weight >= 600 ? Bold : 0u) | (d.style == litehtml::font_style_italic ? Italic : 0u) | (mono ? Mono : 0u), d.size, d.decoration_line};
        if (fm) {
            // The line of the toolkit, whose text starts at the top of it.
            fm->font_size = d.size;
            fm->ascent = d.size * 1.08f;
            fm->descent = d.size * 0.25f;
            fm->height = fm->ascent + fm->descent;
            fm->x_height = d.size * 0.5f;
            fm->ch_width = d.size * 0.54f;
            fm->sub_shift = d.size * 0.2f;
            fm->super_shift = d.size * 0.33f;
            // Only a line goes on below a space.
            fm->draw_spaces = d.decoration_line != 0;
        }
        const auto at = std::find_if(fonts.begin(), fonts.end(), [&](const Font &o) { return o.face == f.face && o.size == f.size && o.lines == f.lines; });
        if (at != fonts.end()) {
            return at - fonts.begin() + 1;
        }
        const auto same = std::find_if(fonts.begin(), fonts.end(), [&](const Font &o) { return o.face == f.face && o.size == f.size; });
        f.letters = same - fonts.begin() + 1;
        fonts.push_back(f);
        return fonts.size();
    }
    void delete_font(litehtml::uint_ptr) override {}

    litehtml::pixel_t text_width(const char *text, litehtml::uint_ptr font) override {
        const Font &f = fonts[font - 1];
        float w = 0;
        while (*text) {
            // All bytes of one letter, as a number.
            uint32_t letter = static_cast<unsigned char>(*text++);
            while ((static_cast<unsigned char>(*text) & 0xC0) == 0x80) {
                letter = letter << 8 | static_cast<unsigned char>(*text++);
            }
            // Before it is measured, about half of its height.
            w += widths.try_emplace(f.letters << 32 | letter, f.size * 0.5f).first->second;
        }
        return w;
    }

    void draw_text(litehtml::uint_ptr, const char *text, const litehtml::draw_text_opt &how) override {
        const Font &f = fonts[how.font - 1];
        const auto &at = how.pos;
        const auto &color = how.color;
        if (text[std::strspn(text, " ")] != '\0') {
            add(Text, at, packed(color), text);
            ops.back().face = f.face;
            ops.back().size = f.size;
        }
        const float thick = std::max(std::floor(f.size / 14), 1.0f);
        if (f.lines & litehtml::text_decoration_line_underline) {
            add(Box, {at.x, at.y + std::round(f.size * 1.2f), at.width, thick}, packed(color));
        }
        if (f.lines & litehtml::text_decoration_line_line_through) {
            add(Box, {at.x, at.y + std::round(f.size * 0.78f), at.width, thick}, packed(color));
        }
    }

    litehtml::pixel_t pt_to_px(float pt) const override { return pt * 96 / 72; }
    litehtml::pixel_t get_default_font_size() const override { return 15; }
    const char *get_default_font_name() const override { return "sans"; }

    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker &m, const litehtml::clipping *) override {
        const uint32_t color = packed(m.color);
        switch (m.marker_type) {
        case litehtml::list_style_type_none: return;
        case litehtml::list_style_type_circle:
            add(Frame, {m.pos.x, m.pos.y, m.pos.width, m.pos.height}, color);
            ops.back().size = m.pos.width / 2;
            return;
        case litehtml::list_style_type_disc:
            add(Box, {m.pos.x, m.pos.y, m.pos.width, m.pos.height}, color);
            ops.back().size = m.pos.width / 2;
            return;
        case litehtml::list_style_type_square: add(Box, {m.pos.x, m.pos.y, m.pos.width, m.pos.height}, color); return;
        // litehtml writes numbers and letters itself.
        default: return;
        }
    }

    // The app reads the pictures, and tells their sizes.
    litehtml::uint_ptr load_image(const std::string &src, const std::string &, bool) override {
        const auto at = std::find(sources.begin(), sources.end(), src);
        if (at != sources.end()) {
            return at - sources.begin() + 1;
        }
        sources.push_back(src);
        return sources.size();
    }
    void get_image_size(litehtml::uint_ptr image, litehtml::size &size) override {
        const auto at = image ? pictures.find(sources[image - 1]) : pictures.end();
        size = at == pictures.end() ? litehtml::size() : at->second;
    }
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer &layer, litehtml::uint_ptr image, const litehtml::clipping *) override {
        if (image) {
            add(Picture, layer.origin_box, 0, sources[image - 1]);
        }
    }

    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer &layer, const litehtml::web_color &color, const litehtml::clipping *) override {
        if (layer.is_root) {
            ground = packed(color);
            return;
        }
        add(Box, layer.border_box, packed(color));
        ops.back().size = layer.border_radius.top_left_x;
    }
    // A page of Markdown has none. Their first colour is better than nothing.
    void draw_linear_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer &l, const litehtml::background_layer::linear_gradient &g, const litehtml::clipping *) override { first(hdc, l, g); }
    void draw_radial_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer &l, const litehtml::background_layer::radial_gradient &g, const litehtml::clipping *) override { first(hdc, l, g); }
    void draw_conic_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer &l, const litehtml::background_layer::conic_gradient &g, const litehtml::clipping *) override { first(hdc, l, g); }

    void draw_borders(litehtml::uint_ptr, const litehtml::borders &b, const litehtml::position &at, bool, const litehtml::clipping *) override {
        const auto there = [](const litehtml::border &one) { return one.width > litehtml::pixel_t(0) && one.style > litehtml::border_style_hidden; };
        const bool same = there(b.left) && there(b.top) && there(b.right) && there(b.bottom) && b.left.width == b.right.width && b.left.width == b.top.width && b.left.width == b.bottom.width && packed(b.left.color) == packed(b.top.color) && packed(b.left.color) == packed(b.right.color) && packed(b.left.color) == packed(b.bottom.color);
        if (same && b.left.width == litehtml::pixel_t(1)) {
            add(Frame, at, packed(b.left.color));
            ops.back().size = b.radius.top_left_x;
            return;
        }
        if (there(b.left)) { add(Box, {at.x, at.y, b.left.width, at.height}, packed(b.left.color)); }
        if (there(b.top)) { add(Box, {at.x, at.y, at.width, b.top.width}, packed(b.top.color)); }
        if (there(b.right)) { add(Box, {at.x + at.width - b.right.width, at.y, b.right.width, at.height}, packed(b.right.color)); }
        if (there(b.bottom)) { add(Box, {at.x, at.y + at.height - b.bottom.width, at.width, b.bottom.width}, packed(b.bottom.color)); }
    }

    void draw_checkbox(litehtml::uint_ptr, const litehtml::position &at, bool checked, bool, const litehtml::clipping *) override {
        add(checked ? Box : Frame, at, checked ? 0xFFD66603 : 0xFF999188);
        ops.back().size = 3;
        if (checked) {
            add(Text, {at.x + at.width * 0.14f, at.y - at.height * 0.1f, at.width, at.height}, 0xFFFFFFFF, "✓");
            ops.back().face = Bold;
            ops.back().size = at.height * 0.9f;
        }
    }
    // Markdown has none of these.
    void draw_radio(litehtml::uint_ptr, const litehtml::position &at, bool, bool, const litehtml::clipping *) override {
        add(Frame, at, 0xFF999188);
        ops.back().size = at.width / 2;
    }
    void draw_combobox_marker(litehtml::uint_ptr, const litehtml::position &, const litehtml::web_color &, const litehtml::clipping *) override {}

    void set_caption(const char *) override {}
    void set_base_url(const char *) override {}
    void link(const std::shared_ptr<litehtml::document> &, const litehtml::element::ptr &) override {}
    void on_anchor_click(const char *url, const litehtml::element::ptr &) override { clicked = url; }
    void on_mouse_event(const litehtml::element::ptr &, litehtml::mouse_event) override {}
    void set_cursor(const char *shape) override { cursor = shape; }
    void transform_text(std::string &text, litehtml::text_transform t) override {
        if (t == litehtml::text_transform_uppercase) {
            text = upper(text);
        }
    }
    void import_css(std::string &, const std::string &, std::string &) override {}
    void get_viewport(litehtml::position &v) const override { v = {0, 0, width, 800}; }

    litehtml::element::ptr create_element(const char *tag, const litehtml::string_map &attributes, const std::shared_ptr<litehtml::document> &d) override {
        // What a picture is about, when there is no picture.
        if (std::strcmp(tag, "img") == 0) {
            const auto src = attributes.find("src");
            const auto alt = attributes.find("alt");
            if (alt != attributes.end() && (src == attributes.end() || !pictures.contains(src->second))) {
                auto out = std::make_shared<litehtml::html_tag>(d);
                split_text(
                    alt->second.c_str(), [&](const char *word) { out->appendChild(std::make_shared<litehtml::el_text>(word, d)); },
                    [&](const char *) { out->appendChild(std::make_shared<litehtml::el_text>(" ", d)); });
                return out;
            }
        }
        return nullptr;
    }

    void get_media_features(litehtml::media_features &m) const override {
        m.type = litehtml::media_type_screen;
        m.width = m.device_width = width;
        m.height = m.device_height = 800;
        m.color = 8;
        m.resolution = 96;
    }
    void get_language(std::string &language, std::string &) const override { language = "en"; }

private:
    std::string css, html, cursor;
    std::shared_ptr<litehtml::document> doc;
    float width = 0;
    std::vector<Font> fonts;
    std::map<std::string, litehtml::size> pictures;
    // Of the pictures on the page. The number of one is its place here, from 1.
    std::vector<std::string> sources;
    // By the number of the font and the letter.
    std::unordered_map<uint64_t, float> widths;
    std::vector<float *> order;

    void add(Kind kind, const litehtml::position &at, uint32_t color, std::string_view text = {}) {
        ops.push_back({kind, at.x, at.y, at.width, at.height, color, uint32_t(written.size()), uint32_t(text.size())});
        written += text;
    }

    template <class G> void first(litehtml::uint_ptr hdc, const litehtml::background_layer &l, const G &g) {
        if (!g.color_points.empty()) {
            draw_solid_fill(hdc, l, g.color_points[0].color, nullptr);
        }
    }

    void redraw() {
        ops.clear();
        written.clear();
        ground = 0;
        doc->draw(reinterpret_cast<litehtml::uint_ptr>(this), 0, 0, nullptr);
        list_letters();
        count++;
    }

    void list_letters() {
        letters.clear();
        letter_text.clear();
        order.clear();
        for (auto &[key, w] : widths) {
            const Font &f = fonts[(key >> 32) - 1];
            const size_t from = letter_text.size();
            for (int shift = 24; shift >= 0; shift -= 8) {
                if (const char byte = char(key >> shift); byte != 0) {
                    letter_text += byte;
                }
            }
            letters.push_back({uint32_t(from), uint32_t(letter_text.size() - from), f.face, f.size});
            order.push_back(&w);
        }
    }
};

// The newest first. Everything of a window is drawn by one thread.
thread_local std::list<Page> pages;

Page *find(uint64_t id) {
    for (auto at = pages.begin(); at != pages.end(); ++at) {
        if (at->id == id) {
            pages.splice(pages.begin(), pages, at);
            return &pages.front();
        }
    }
    return nullptr;
}

Page &page(uint64_t id) {
    if (Page *p = find(id)) {
        return *p;
    }
    pages.emplace_front().id = id;
    if (pages.size() > most_pages) {
        pages.pop_back();
    }
    return pages.front();
}

std::string_view view(const uint8_t *text, size_t n) { return {reinterpret_cast<const char *>(text), n}; }

void give(const std::string &text, uint8_t *to, size_t room) { std::memcpy(to, text.data(), std::min(room, text.size())); }

template <class T> void give(const std::vector<T> &all, T *to, size_t room) { std::copy_n(all.begin(), std::min(room, all.size()), to); }

} // namespace

// No exception may leave C++.
#define SAFE(code) \
    try { \
        code \
    } catch (...) { \
    }

extern "C" {
// Whether this revision of a page is here.
uint32_t cp_html_has(uint64_t id, uint64_t rev) {
    const Page *p = find(id);
    return p && p->rev == rev;
}
void cp_html_load(uint64_t id, uint64_t rev, uint32_t look, const uint8_t *css, size_t css_n, const uint8_t *html, size_t n) { SAFE(page(id).load(rev, look, view(css, css_n), view(html, n));) }
void cp_html_picture(uint64_t id, const uint8_t *src, size_t n, float w, float h) { SAFE(page(id).picture(view(src, n), w, h);) }
float cp_html_layout(uint64_t id, float w) {
    SAFE(return page(id).layout(w);)
    return 0;
}
void cp_html_widths(uint64_t id, const float *all, size_t n) { SAFE(page(id).measured(all, n);) }
// Tells what is under the mouse: nothing, text or a link.
uint32_t cp_html_mouse(uint64_t id, uint32_t what, float x, float y, uint32_t extend) {
    SAFE(return page(id).mouse(what, x, y, extend != 0);)
    return 0;
}
void cp_html_select_all(uint64_t id) { SAFE(page(id).select_all();) }
// One of three texts: the link under the mouse, the one that was clicked, and what is selected.
size_t cp_html_told(uint64_t id, uint32_t which, uint8_t *to, size_t room) {
    SAFE(Page &p = page(id); const std::string text = which == 0 ? p.over : which == 1 ? p.clicked : p.selected(); give(text, to, room); return text.size();)
    return 0;
}

uint32_t cp_html_ground(uint64_t id) { return page(id).ground; }
uint64_t cp_html_count(uint64_t id) { return page(id).count; }

size_t cp_html_letters(uint64_t id) { return page(id).letters.size(); }
void cp_html_letter_list(uint64_t id, Letter *to, size_t room) { give(page(id).letters, to, room); }
size_t cp_html_letter_size(uint64_t id) { return page(id).letter_text.size(); }
void cp_html_letter_text(uint64_t id, uint8_t *to, size_t room) { give(page(id).letter_text, to, room); }

size_t cp_html_ops(uint64_t id) { return page(id).ops.size(); }
void cp_html_op_list(uint64_t id, Op *to, size_t room) { give(page(id).ops, to, room); }
size_t cp_html_op_size(uint64_t id) { return page(id).written.size(); }
void cp_html_op_text(uint64_t id, uint8_t *to, size_t room) { give(page(id).written, to, room); }
}
