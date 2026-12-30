// Build instead of shell_linux.c and smoke_linux.c to inspect the XCB window
// behind each handle. Run on a 24-bit Xvfb display with Wayland unset. For
// --opaque, start Xvfb with -extension RENDER -extension GLX -extension Composite
// to remove the 32-bit visuals and exercise the root visual fallback.
#include "shell_linux.c"

static bool check_pixels(uint64_t host, unsigned kind, bool opaque) {
    BORROW_SHELL(s, host);
    if (!s || s->kind != UI_SURFACE_XCB) return false;
    QuadInst quad = { .rect = { 20, 20, 60, 60 }, .fill = { 1, 0, 0, 1 } };
    for (unsigned i = 0; i < 100; ++i) {
        HostEvent events[8];
        blood_linux_poll(host, 10, events, 8);
        xcb_get_window_attributes_reply_t *attrs = xcb_get_window_attributes_reply(
            s->xcb, xcb_get_window_attributes(s->xcb, s->xwin), NULL);
        if (!attrs) return false;
        bool mapped = attrs->map_state == XCB_MAP_STATE_VIEWABLE;
        free(attrs);
        if (!mapped) continue;
        if (!blood_linux_present(host, &quad, 1, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, 0, 0)) return false;
        xcb_get_image_reply_t *img = xcb_get_image_reply(s->xcb, xcb_get_image(
            s->xcb, XCB_IMAGE_FORMAT_Z_PIXMAP, s->xwin, 0, 50, 64, 1, UINT32_MAX), NULL);
        if (!img) continue;
        uint32_t pixels[64];
        if (xcb_get_image_data_length(img) != sizeof(pixels)) { free(img); return false; }
        memcpy(pixels, xcb_get_image_data(img), sizeof(pixels));
        unsigned depth = img->depth;
        free(img);
        if ((pixels[50] & 0xffffff) != 0xff0000) continue; // Wait for the first present.
        printf("kind=%u depth=%u corner=%08x center=%08x\n", kind, depth, pixels[0], pixels[50]);
        if (opaque || kind == UI_WINDOW_STANDARD) return depth == 24 && (pixels[0] & 0xffffff) == 0x161618;
        return depth == 32 && pixels[0] == 0 && pixels[50] == 0xffff0000;
    }
    return false;
}

int main(int argc, char **argv) {
    bool opaque = argc == 2 && !strcmp(argv[1], "--opaque");
    if (argc != 1 && !opaque) return 2;
    for (unsigned kind = UI_WINDOW_STANDARD; kind <= UI_WINDOW_OVERLAY_HUD; ++kind) {
        uint64_t host = blood_linux_open_kind(160, 100, NULL, 0, kind);
        if (!host) return 1;
        bool ok = check_pixels(host, kind, opaque);
        blood_linux_close(host);
        if (!ok) return 2;
    }
    return 0;
}
