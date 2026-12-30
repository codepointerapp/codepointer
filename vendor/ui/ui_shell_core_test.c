// Standalone C11/C23 tests for pkg/ui/ui_shell_core.h:
// NULL safety on every entry point, wake claim/cancel/clear coalescing, core init/visibility,
// monotonic close latch, bounded live-poll depth including UINT32_MAX overflow, and a 4-thread
// race over close, live depth, and wake coalescing.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#endif
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "ui_shell_core.h"

enum {
    WATCHDOG_SEC = 20,
};

#ifdef _WIN32
static void yield_cpu(void) { SwitchToThread(); }
typedef HANDLE TestThread;
static bool thread_spawn(TestThread *out, DWORD (WINAPI *fn)(LPVOID), void *arg) {
    *out = CreateThread(NULL, 0, fn, arg, 0, NULL);
    return *out != NULL;
}
static void thread_join(TestThread th) {
    (void)WaitForSingleObject(th, INFINITE);
    (void)CloseHandle(th);
}
static DWORD WINAPI watchdog_thread(LPVOID arg) {
    (void)arg;
    Sleep((DWORD)WATCHDOG_SEC * 1000u);
    fprintf(stderr, "ui_shell_core_test: watchdog timeout\n");
    fflush(stderr);
    _Exit(124);
}
static void install_watchdog(void) {
    HANDLE wh = CreateThread(NULL, 0, watchdog_thread, NULL, 0, NULL);
    if (wh) (void)CloseHandle(wh);
}
#define THREAD_RET DWORD WINAPI
#define THREAD_ARG LPVOID
#define THREAD_OK  0u
#else
static void yield_cpu(void) { (void)sched_yield(); }
typedef pthread_t TestThread;
static bool thread_spawn(TestThread *out, void *(*fn)(void *), void *arg) {
    return pthread_create(out, NULL, fn, arg) == 0;
}
static void thread_join(TestThread th) {
    (void)pthread_join(th, NULL);
}
static void install_watchdog(void) {
    (void)alarm((unsigned)WATCHDOG_SEC);
}
#define THREAD_RET void *
#define THREAD_ARG void *
#define THREAD_OK  NULL
#endif

static void fail_msg(int code, int line, const char *msg) {
    fprintf(stderr, "ui_shell_core_test FAILED (%d) at line %d: %s\n", code, line, msg);
    fflush(stderr);
}

#define CHECK(cond, code)                                                          \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fail_msg((code), __LINE__, #cond);                                     \
            return (code);                                                         \
        }                                                                          \
    } while (0)

static int test_null_safety(void) {
    ui_shell_wake_init(NULL);
    CHECK(!ui_shell_wake_claim(NULL), 1);
    ui_shell_wake_cancel(NULL);
    ui_shell_wake_clear(NULL);
    CHECK(!ui_shell_wake_is_pending(NULL), 2);

    ui_shell_core_init(NULL, true);
    CHECK(!ui_shell_core_begin_close(NULL), 3);
    CHECK(!ui_shell_core_is_closing(NULL), 4);
    CHECK(!ui_shell_core_live_enter(NULL), 5);
    CHECK(!ui_shell_core_live_leave(NULL), 6);
    CHECK(ui_shell_core_live_depth(NULL) == 0u, 7);
    CHECK(!ui_shell_core_live_active(NULL), 8);
    ui_shell_core_set_visible(NULL, true);
    CHECK(!ui_shell_core_is_visible(NULL), 9);
    return 0;
}

static int test_wake_basic(void) {
    static UiShellWake sw = UI_SHELL_WAKE_INIT;
    CHECK(!ui_shell_wake_is_pending(&sw), 10);
    CHECK(ui_shell_wake_claim(&sw), 11);
    CHECK(ui_shell_wake_is_pending(&sw), 12);
    CHECK(!ui_shell_wake_claim(&sw), 13);
    ui_shell_wake_cancel(&sw);
    CHECK(!ui_shell_wake_is_pending(&sw), 14);
    CHECK(ui_shell_wake_claim(&sw), 15);
    CHECK(ui_shell_wake_is_pending(&sw), 16);
    ui_shell_wake_clear(&sw);
    CHECK(!ui_shell_wake_is_pending(&sw), 17);
    CHECK(ui_shell_wake_claim(&sw), 18);
    ui_shell_wake_cancel(&sw);
    CHECK(!ui_shell_wake_is_pending(&sw), 19);

    UiShellWake lw = UI_SHELL_WAKE_INIT;
    CHECK(!ui_shell_wake_is_pending(&lw), 20);
    CHECK(ui_shell_wake_claim(&lw), 21);
    CHECK(!ui_shell_wake_claim(&lw), 22);
    ui_shell_wake_cancel(&lw);
    CHECK(!ui_shell_wake_is_pending(&lw), 23);
    CHECK(ui_shell_wake_claim(&lw), 24);
    ui_shell_wake_clear(&lw);
    CHECK(!ui_shell_wake_is_pending(&lw), 25);
    UiShellWake fresh;
    ui_shell_wake_init(&fresh);
    CHECK(!ui_shell_wake_is_pending(&fresh), 26);
    return 0;
}

static int test_core_init_and_visibility(void) {
    UiShellCore hidden;
    ui_shell_core_init(&hidden, false);
    CHECK(!ui_shell_core_is_visible(&hidden), 30);
    CHECK(!ui_shell_core_is_closing(&hidden), 31);
    CHECK(!ui_shell_wake_is_pending(&hidden.wake), 32);
    CHECK(ui_shell_core_live_depth(&hidden) == 0u, 33);
    CHECK(!ui_shell_core_live_active(&hidden), 34);

    UiShellCore shown;
    ui_shell_core_init(&shown, true);
    CHECK(ui_shell_core_is_visible(&shown), 35);
    CHECK(!ui_shell_core_is_closing(&shown), 36);
    CHECK(!ui_shell_wake_is_pending(&shown.wake), 37);
    CHECK(ui_shell_core_live_depth(&shown) == 0u, 38);
    CHECK(!ui_shell_core_live_active(&shown), 39);

    ui_shell_core_set_visible(&hidden, true);
    CHECK(ui_shell_core_is_visible(&hidden), 40);
    ui_shell_core_set_visible(&hidden, false);
    CHECK(!ui_shell_core_is_visible(&hidden), 41);
    ui_shell_core_set_visible(&shown, false);
    CHECK(!ui_shell_core_is_visible(&shown), 42);
    ui_shell_core_set_visible(&shown, true);
    CHECK(ui_shell_core_is_visible(&shown), 43);
    return 0;
}

static int test_close_monotonic(void) {
    UiShellCore c;
    ui_shell_core_init(&c, false);
    CHECK(!ui_shell_core_is_closing(&c), 50);
    CHECK(ui_shell_core_begin_close(&c), 51);
    CHECK(ui_shell_core_is_closing(&c), 52);
    CHECK(!ui_shell_core_begin_close(&c), 53);
    CHECK(!ui_shell_core_begin_close(&c), 54);
    CHECK(ui_shell_core_is_closing(&c), 55);
    return 0;
}

static int test_live_depth(void) {
    UiShellCore c;
    ui_shell_core_init(&c, true);
    CHECK(!ui_shell_core_live_leave(&c), 60);
    CHECK(ui_shell_core_live_depth(&c) == 0u, 61);
    CHECK(!ui_shell_core_live_active(&c), 62);

    CHECK(ui_shell_core_live_enter(&c), 63);
    CHECK(ui_shell_core_live_depth(&c) == 1u, 64);
    CHECK(ui_shell_core_live_active(&c), 65);
    CHECK(ui_shell_core_live_enter(&c), 66);
    CHECK(ui_shell_core_live_depth(&c) == 2u, 67);
    CHECK(ui_shell_core_live_enter(&c), 68);
    CHECK(ui_shell_core_live_depth(&c) == 3u, 69);
    CHECK(ui_shell_core_live_leave(&c), 70);
    CHECK(ui_shell_core_live_depth(&c) == 2u, 71);
    CHECK(ui_shell_core_live_leave(&c), 72);
    CHECK(ui_shell_core_live_depth(&c) == 1u, 73);
    CHECK(ui_shell_core_live_active(&c), 74);
    CHECK(ui_shell_core_live_leave(&c), 75);
    CHECK(ui_shell_core_live_depth(&c) == 0u, 76);
    CHECK(!ui_shell_core_live_active(&c), 77);
    CHECK(!ui_shell_core_live_leave(&c), 78);
    CHECK(ui_shell_core_live_depth(&c) == 0u, 79);

    atomic_store_explicit(&c.live_poll_depth, UINT32_MAX - 1u, memory_order_relaxed);
    CHECK(ui_shell_core_live_enter(&c), 80);
    CHECK(ui_shell_core_live_depth(&c) == UINT32_MAX, 81);
    CHECK(!ui_shell_core_live_enter(&c), 82);
    CHECK(ui_shell_core_live_depth(&c) == UINT32_MAX, 83);
    CHECK(ui_shell_core_live_leave(&c), 84);
    CHECK(ui_shell_core_live_depth(&c) == UINT32_MAX - 1u, 85);
    return 0;
}

typedef struct RaceCtx {
    UiShellCore *core;
    atomic_bool  go;
    atomic_int   ready;
    atomic_int   winners;
    atomic_int   errors;
} RaceCtx;

static void wait_for_go(atomic_bool *go) {
    while (!atomic_load_explicit(go, memory_order_acquire)) yield_cpu();
}

static void wait_for_ready(atomic_int *ready, int want) {
    while (atomic_load_explicit(ready, memory_order_acquire) < want) yield_cpu();
}

static THREAD_RET race_close_and_live(THREAD_ARG arg) {
    RaceCtx *ctx = (RaceCtx *)arg;
    atomic_fetch_add_explicit(&ctx->ready, 1, memory_order_release);
    wait_for_go(&ctx->go);
    if (ui_shell_core_begin_close(ctx->core)) atomic_fetch_add(&ctx->winners, 1);
    for (int i = 0; i < 2000; i++) {
        if (!ui_shell_core_live_enter(ctx->core)) atomic_fetch_add(&ctx->errors, 1);
        if (!ui_shell_core_live_leave(ctx->core)) atomic_fetch_add(&ctx->errors, 1);
    }
    return THREAD_OK;
}

typedef struct WakeRaceCtx {
    UiShellWake *wake;
    atomic_bool  go;
    atomic_int   ready;
    atomic_int   winners;
    atomic_int   claims;
} WakeRaceCtx;

static THREAD_RET race_wake_claim(THREAD_ARG arg) {
    WakeRaceCtx *ctx = (WakeRaceCtx *)arg;
    atomic_fetch_add_explicit(&ctx->ready, 1, memory_order_release);
    wait_for_go(&ctx->go);
    if (ui_shell_wake_claim(ctx->wake)) atomic_fetch_add(&ctx->winners, 1);
    return THREAD_OK;
}

static THREAD_RET race_wake_churn(THREAD_ARG arg) {
    WakeRaceCtx *ctx = (WakeRaceCtx *)arg;
    atomic_fetch_add_explicit(&ctx->ready, 1, memory_order_release);
    wait_for_go(&ctx->go);
    for (int i = 0; i < 2000; i++) {
        if (ui_shell_wake_claim(ctx->wake)) {
            atomic_fetch_add(&ctx->claims, 1);
            if ((i & 1) == 0) ui_shell_wake_clear(ctx->wake);
            else ui_shell_wake_cancel(ctx->wake);
        }
    }
    return THREAD_OK;
}

static int test_thread_race(void) {
    UiShellCore c;
    ui_shell_core_init(&c, true);
    RaceCtx ctx;
    ctx.core = &c;
    atomic_init(&ctx.go, false);
    atomic_init(&ctx.ready, 0);
    atomic_init(&ctx.winners, 0);
    atomic_init(&ctx.errors, 0);

    TestThread th[4];
    int spawned = 0;
    for (; spawned < 4; spawned++) {
        if (!thread_spawn(&th[spawned], race_close_and_live, &ctx)) break;
    }
    if (spawned != 4) {
        atomic_store_explicit(&ctx.go, true, memory_order_release);
        for (int j = 0; j < spawned; j++) thread_join(th[j]);
        CHECK(false, 90);
    }
    wait_for_ready(&ctx.ready, 4);
    atomic_store_explicit(&ctx.go, true, memory_order_release);
    for (int i = 0; i < 4; i++) thread_join(th[i]);

    CHECK(atomic_load(&ctx.winners) == 1, 91);
    CHECK(atomic_load(&ctx.errors) == 0, 92);
    CHECK(ui_shell_core_is_closing(&c), 93);
    CHECK(ui_shell_core_live_depth(&c) == 0u, 94);
    CHECK(!ui_shell_core_live_active(&c), 95);

    UiShellWake w = UI_SHELL_WAKE_INIT;
    WakeRaceCtx wctx;
    wctx.wake = &w;
    atomic_init(&wctx.go, false);
    atomic_init(&wctx.ready, 0);
    atomic_init(&wctx.winners, 0);
    atomic_init(&wctx.claims, 0);
    TestThread wth[4];
    spawned = 0;
    for (; spawned < 4; spawned++) {
        if (!thread_spawn(&wth[spawned], race_wake_claim, &wctx)) break;
    }
    if (spawned != 4) {
        atomic_store_explicit(&wctx.go, true, memory_order_release);
        for (int j = 0; j < spawned; j++) thread_join(wth[j]);
        CHECK(false, 96);
    }
    wait_for_ready(&wctx.ready, 4);
    atomic_store_explicit(&wctx.go, true, memory_order_release);
    for (int i = 0; i < 4; i++) thread_join(wth[i]);
    CHECK(atomic_load(&wctx.winners) == 1, 97);
    CHECK(ui_shell_wake_is_pending(&w), 98);

    ui_shell_wake_clear(&w);
    CHECK(!ui_shell_wake_is_pending(&w), 99);
    atomic_store_explicit(&wctx.go, false, memory_order_relaxed);
    atomic_store_explicit(&wctx.ready, 0, memory_order_relaxed);
    atomic_store_explicit(&wctx.claims, 0, memory_order_relaxed);
    spawned = 0;
    for (; spawned < 4; spawned++) {
        if (!thread_spawn(&wth[spawned], race_wake_churn, &wctx)) break;
    }
    if (spawned != 4) {
        atomic_store_explicit(&wctx.go, true, memory_order_release);
        for (int j = 0; j < spawned; j++) thread_join(wth[j]);
        CHECK(false, 100);
    }
    wait_for_ready(&wctx.ready, 4);
    atomic_store_explicit(&wctx.go, true, memory_order_release);
    for (int i = 0; i < 4; i++) thread_join(wth[i]);
    CHECK(atomic_load(&wctx.claims) > 0, 101);

    ui_shell_wake_clear(&w);
    CHECK(!ui_shell_wake_is_pending(&w), 102);
    CHECK(ui_shell_wake_claim(&w), 103);
    CHECK(!ui_shell_wake_claim(&w), 104);
    ui_shell_wake_cancel(&w);
    CHECK(!ui_shell_wake_is_pending(&w), 105);
    return 0;
}

int main(void) {
    install_watchdog();
    int rc = test_null_safety();
    if (rc != 0) return rc;
    rc = test_wake_basic();
    if (rc != 0) return rc;
    rc = test_core_init_and_visibility();
    if (rc != 0) return rc;
    rc = test_close_monotonic();
    if (rc != 0) return rc;
    rc = test_live_depth();
    if (rc != 0) return rc;
    rc = test_thread_race();
    if (rc != 0) return rc;
    return 0;
}
