// Standalone C11/C23 tests for pkg/ui/ui_host_table.h:
// capacity, ABA generation fencing (including UINT32_MAX wraparound), normal/double close,
// deferred close inside single and nested borrows, borrow/visitor rejection while pending close,
// unlocked wake/teardown callbacks, cross-table isolation, deterministic cross-thread drains
// (normal, deferred remote-first, deferred closer-first, and remote-first close race), bogus
// cross-thread end_borrow isolation, and inline-borrower overflow (> UI_HOST_INLINE_BORROWERS).
#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#endif
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "ui_host_table.h"

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
#define TEST_NORETURN [[noreturn]]
#else
#define TEST_NORETURN _Noreturn
#endif

enum {
    WAIT_TIMEOUT_MS = 5000,
    WATCHDOG_SEC    = 20,
};

#ifdef _WIN32
static void yield_cpu(void) { SwitchToThread(); }
static void sleep_brief(void) { Sleep(1u); }
static uint64_t now_ms(void) { return (uint64_t)GetTickCount64(); }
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
    fprintf(stderr, "ui_host_table_test: watchdog timeout\n");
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
static void sleep_brief(void) {
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 100000 };
    (void)nanosleep(&ts, NULL);
}
static uint64_t now_ms(void) {
    struct timespec ts = { 0 };
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000uLL + (uint64_t)ts.tv_nsec / 1000000uLL;
}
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

static bool wait_until_ge(atomic_int *flag, int target) {
    uint64_t start = now_ms();
    for (uint32_t spin = 0u; ; spin++) {
        if (atomic_load(flag) >= target) return true;
        if (now_ms() - start >= (uint64_t)WAIT_TIMEOUT_MS) return false;
        if (spin < 256u) yield_cpu();
        else sleep_brief();
    }
}

static bool wait_until_in_flight(UiHostTable *t, uint32_t slot, uint32_t want, atomic_int *abort_flag) {
    uint64_t start = now_ms();
    for (uint32_t spin = 0u; ; spin++) {
        if (abort_flag && atomic_load(abort_flag) != 0) return false;
        ui_host_table_lock(t);
        bool done = (t->in_flight[slot] == want && t->deferred[slot]);
        ui_host_table_unlock(t);
        if (done) return true;
        if (now_ms() - start >= (uint64_t)WAIT_TIMEOUT_MS) return false;
        if (spin < 256u) yield_cpu();
        else sleep_brief();
    }
}

static void fail_msg(int code, int line, const char *msg) {
    fprintf(stderr, "ui_host_table_test FAILED (%d) at line %d: %s\n", code, line, msg);
    fflush(stderr);
}

TEST_NORETURN static void fail_timeout(int code, int line, const char *msg) {
    fprintf(stderr, "ui_host_table_test TIMEOUT (%d) at line %d: %s\n", code, line, msg);
    fflush(stderr);
    _Exit(code);
}

#define CHECK(cond, code)                                                          \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fail_msg((code), __LINE__, #cond);                                     \
            return (code);                                                         \
        }                                                                          \
    } while (0)

typedef struct Item {
    int            tag;
    UiHostTable   *tbl;
    uint64_t       handle;
    atomic_int     wakes;
    atomic_int     closes;
    bool           reenter_ok;
    UiHostThreadId closed_on;
    bool           has_closed_on;
} Item;

static void wake_item(void *ptr) {
    Item *it = (Item *)ptr;
    atomic_fetch_add(&it->wakes, 1);
    // Table lock must not be held during wake_fn: re-entrant borrow/close must return immediately.
    if (it->tbl && it->handle != 0uLL) {
        if (ui_host_table_borrow(it->tbl, it->handle) != NULL) it->reenter_ok = false;
        if (ui_host_table_close(it->tbl, it->handle, NULL, NULL)) it->reenter_ok = false;
    }
}

static void close_item(void *ptr) {
    Item *it = (Item *)ptr;
    atomic_fetch_add(&it->closes, 1);
    it->closed_on = ui_host_table_self_thread();
    it->has_closed_on = true;
    // Table lock must be released and the slot already cleared during close_fn.
    if (it->tbl && it->handle != 0uLL) {
        if (ui_host_table_borrow(it->tbl, it->handle) != NULL) it->reenter_ok = false;
        if (ui_host_table_close(it->tbl, it->handle, NULL, NULL)) it->reenter_ok = false;
        int dummy = 99;
        uint64_t fresh = ui_host_table_alloc(it->tbl, &dummy);
        if (fresh == 0uLL || fresh == it->handle) {
            it->reenter_ok = false;
        } else if (ui_host_table_release(it->tbl, fresh, NULL) != &dummy) {
            it->reenter_ok = false;
        }
    }
}

static bool match_tag(void *ptr, void *ctx) {
    const Item *it = (const Item *)ptr;
    int want = *(const int *)ctx;
    return it->tag == want;
}

static bool count_visitor(void *ptr, void *ctx) {
    (void)ptr;
    int *cnt = (int *)ctx;
    (*cnt)++;
    return false;
}

static int test_basic_capacity_and_aba(void) {
    UiHostTable t = UI_HOST_TABLE_INIT;
    Item items[UI_MAX_WINDOWS + 1];
    uint64_t hs[UI_MAX_WINDOWS];

    CHECK(ui_host_table_alloc(NULL, &items[0]) == 0uLL, 1);
    CHECK(ui_host_table_alloc(&t, NULL) == 0uLL, 2);
    CHECK(ui_host_table_borrow(&t, 0uLL) == NULL, 3);
    CHECK(ui_host_table_borrow(&t, (1uLL << 32) | (UI_MAX_WINDOWS + 1u)) == NULL, 4);
    CHECK(!ui_host_table_close(&t, 0uLL, NULL, NULL), 5);

    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        items[i] = (Item){ .tag = (int)i, .reenter_ok = true };
        hs[i] = ui_host_table_alloc(&t, &items[i]);
        CHECK(hs[i] != 0uLL, 6);
    }
    items[UI_MAX_WINDOWS] = (Item){ .tag = 999, .reenter_ok = true };
    CHECK(ui_host_table_alloc(&t, &items[UI_MAX_WINDOWS]) == 0uLL, 7);

    // Normal close with no active borrow invokes close_fn once unlocked, skips wake_fn.
    items[0].tbl = &t;
    items[0].handle = hs[0];
    CHECK(ui_host_table_close(&t, hs[0], wake_item, close_item), 8);
    CHECK(atomic_load(&items[0].closes) == 1 && atomic_load(&items[0].wakes) == 0, 9);
    CHECK(items[0].reenter_ok, 10);
    // Double close is idempotent.
    CHECK(!ui_host_table_close(&t, hs[0], wake_item, close_item), 11);
    CHECK(atomic_load(&items[0].closes) == 1, 12);
    CHECK(ui_host_table_borrow(&t, hs[0]) == NULL, 13);

    // Slot reuse bumps generation (ABA-safe).
    atomic_store(&items[0].closes, 0);
    uint64_t h_new = ui_host_table_alloc(&t, &items[0]);
    CHECK(h_new != 0uLL && h_new != hs[0], 14);
    CHECK((h_new & 0xFFFFFFFFuLL) == (hs[0] & 0xFFFFFFFFuLL), 15);
    CHECK(ui_host_table_borrow(&t, hs[0]) == NULL, 16);
    CHECK(!ui_host_table_close(&t, hs[0], NULL, close_item), 17);
    CHECK(atomic_load(&items[0].closes) == 0, 18);

    // Early UI_HOST_END_BORROW lets close run immediately.
    {
        UI_HOST_BORROW(Item, p, &t, h_new);
        CHECK(p == &items[0], 19);
        UI_HOST_END_BORROW(p);
        CHECK(p == NULL, 20);
        CHECK(ui_host_table_release(&t, h_new, NULL) == &items[0], 21);
    }
    CHECK(ui_host_table_borrow(&t, h_new) == NULL, 22);

    for (uint32_t i = 1u; i < UI_MAX_WINDOWS; i++) {
        CHECK(ui_host_table_release(&t, hs[i], NULL) == &items[i], 23);
    }

    // Generation counter wraparound skips 0 so handles always stay non-zero and valid.
    t.next_gen = UINT32_MAX;
    uint64_t hw1 = ui_host_table_alloc(&t, &items[0]);
    uint64_t hw2 = ui_host_table_alloc(&t, &items[1]);
    CHECK((uint32_t)(hw1 >> 32) == UINT32_MAX, 24);
    CHECK((uint32_t)(hw2 >> 32) == 1u && hw2 != hw1, 25);
    CHECK(ui_host_table_release(&t, hw1, NULL) == &items[0], 26);
    CHECK(ui_host_table_release(&t, hw2, NULL) == &items[1], 27);
    return 0;
}

static int test_deferred_single_and_nested(void) {
    UiHostTable t = UI_HOST_TABLE_INIT;
    Item it = { .tag = 7, .tbl = &t, .reenter_ok = true };
    uint64_t h = ui_host_table_alloc(&t, &it);
    CHECK(h != 0uLL, 30);
    it.handle = h;

    // Single borrow: close defers until scope exits.
    {
        UI_HOST_BORROW(Item, b, &t, h);
        CHECK(b == &it, 31);
        CHECK(ui_host_table_close(&t, h, wake_item, close_item), 32);
        CHECK(atomic_load(&it.wakes) == 1, 33);
        CHECK(atomic_load(&it.closes) == 0, 34);
        CHECK(it.reenter_ok, 35);
        // Lookup, borrow, visitor, and matcher all reject a slot with pending close.
        CHECK(ui_host_table_borrow(&t, h) == NULL, 36);
        int seen = 0;
        CHECK(!ui_host_table_for_each(&t, count_visitor, &seen) && seen == 0, 37);
        int want = 7;
        uint64_t mh = 123uLL;
        CHECK(ui_host_table_borrow_matching(&t, match_tag, &want, &mh) == NULL && mh == 0uLL, 38);
        // Double close and release while deferred are idempotent no-ops.
        CHECK(!ui_host_table_close(&t, h, wake_item, close_item), 39);
        CHECK(ui_host_table_release(&t, h, wake_item) == NULL, 40);
        CHECK(atomic_load(&it.wakes) == 1 && atomic_load(&it.closes) == 0, 41);
        // Slot stays reserved while deferred (cannot be reused prematurely).
        int fillers[UI_MAX_WINDOWS - 1];
        uint64_t fh[UI_MAX_WINDOWS - 1];
        for (uint32_t i = 0u; i < UI_MAX_WINDOWS - 1u; i++) {
            fillers[i] = (int)i;
            fh[i] = ui_host_table_alloc(&t, &fillers[i]);
            CHECK(fh[i] != 0uLL, 42);
        }
        int overflow = 0;
        CHECK(ui_host_table_alloc(&t, &overflow) == 0uLL, 43);
        for (uint32_t i = 0u; i < UI_MAX_WINDOWS - 1u; i++) {
            CHECK(ui_host_table_release(&t, fh[i], NULL) == &fillers[i], 44);
        }
    }
    CHECK(atomic_load(&it.closes) == 1 && it.reenter_ok, 45);
    CHECK(ui_host_table_borrow(&t, h) == NULL, 46);

    // Nested depth-3 borrows: close in innermost defers until outermost exits.
    Item it2 = { .tag = 11, .tbl = &t, .reenter_ok = true };
    uint64_t h2 = ui_host_table_alloc(&t, &it2);
    CHECK(h2 != 0uLL && h2 != h, 47);
    it2.handle = h2;
    {
        UI_HOST_BORROW(Item, b1, &t, h2);
        CHECK(b1 == &it2, 48);
        {
            UI_HOST_BORROW(Item, b2, &t, h2);
            CHECK(b2 == &it2, 49);
            {
                UI_HOST_BORROW(Item, b3, &t, h2);
                CHECK(b3 == &it2, 50);
                CHECK(ui_host_table_close(&t, h2, wake_item, close_item), 51);
                CHECK(atomic_load(&it2.closes) == 0, 52);
            }
            CHECK(atomic_load(&it2.closes) == 0, 53);
            CHECK(ui_host_table_borrow(&t, h2) == NULL, 54);
            CHECK(!ui_host_table_close(&t, h2, wake_item, close_item), 55);
        }
        CHECK(atomic_load(&it2.closes) == 0, 56);
    }
    CHECK(atomic_load(&it2.closes) == 1 && atomic_load(&it2.wakes) == 1 && it2.reenter_ok, 57);

    // Deferred close inside ui_host_table_borrow_matching.
    Item it3 = { .tag = 42, .tbl = &t, .reenter_ok = true };
    uint64_t h3 = ui_host_table_alloc(&t, &it3);
    it3.handle = h3;
    int want3 = 42;
    uint64_t got_h = 0uLL;
    Item *m = (Item *)ui_host_table_borrow_matching(&t, match_tag, &want3, &got_h);
    CHECK(m == &it3 && got_h == h3, 58);
    CHECK(ui_host_table_close(&t, h3, wake_item, close_item), 59);
    CHECK(atomic_load(&it3.closes) == 0, 60);
    ui_host_table_end_borrow(&t, got_h);
    CHECK(atomic_load(&it3.closes) == 1 && it3.reenter_ok, 61);
    return 0;
}

static int test_two_tables_isolated(void) {
    UiHostTable t1 = UI_HOST_TABLE_INIT;
    UiHostTable t2 = UI_HOST_TABLE_INIT;
    Item a = { .tag = 1, .reenter_ok = true };
    Item b = { .tag = 2, .reenter_ok = true };
    uint64_t ha = ui_host_table_alloc(&t1, &a);
    uint64_t hb = ui_host_table_alloc(&t2, &b);
    CHECK(ha != 0uLL && hb != 0uLL && ha == hb, 70);
    // Borrowing slot 0 in t1 must NOT defer closing slot 0 in t2.
    UI_HOST_BORROW(Item, pa, &t1, ha);
    CHECK(pa == &a, 71);
    CHECK(ui_host_table_close(&t2, hb, wake_item, close_item), 72);
    CHECK(atomic_load(&b.closes) == 1 && atomic_load(&b.wakes) == 0, 73);
    CHECK(ui_host_table_close(&t1, ha, wake_item, close_item), 74);
    CHECK(atomic_load(&a.closes) == 0, 75);
    UI_HOST_END_BORROW(pa);
    CHECK(atomic_load(&a.closes) == 1, 76);
    return 0;
}

typedef struct CrossCtx {
    UiHostTable   *tbl;
    uint64_t       handle;
    uint32_t       slot;
    atomic_int     entered;
    atomic_int     proceed;
    atomic_int     abort_wait;
    atomic_int     exited;
    atomic_int     woke;
    atomic_int     closed;
    atomic_int     worker_err;
    UiHostThreadId closed_on;
    bool           bogus_end_only;
    bool           worker_closes;
    bool           wait_for_closer_wait;
} CrossCtx;

static void cross_wake_release(void *ptr) {
    CrossCtx *c = (CrossCtx *)ptr;
    atomic_store(&c->woke, 1);
    atomic_store(&c->proceed, 1);
}

static void cross_wake_only(void *ptr) {
    CrossCtx *c = (CrossCtx *)ptr;
    atomic_store(&c->woke, 1);
}

static void cross_close(void *ptr) {
    CrossCtx *c = (CrossCtx *)ptr;
    c->closed_on = ui_host_table_self_thread();
    atomic_fetch_add(&c->closed, 1);
}

static THREAD_RET cross_worker(THREAD_ARG raw) {
    CrossCtx *c = (CrossCtx *)raw;
    if (c->bogus_end_only) {
        ui_host_table_end_borrow(c->tbl, c->handle);
        atomic_store(&c->entered, 1);
        atomic_store(&c->exited, 1);
        return THREAD_OK;
    }
    if (c->worker_closes) {
        if (!ui_host_table_close(c->tbl, c->handle, cross_wake_only, cross_close)) {
            atomic_store(&c->worker_err, 1);
        }
        atomic_store(&c->exited, 1);
        return THREAD_OK;
    }
    {
        UI_HOST_BORROW(CrossCtx, b, c->tbl, c->handle);
        if (b != c) {
            atomic_store(&c->worker_err, 2);
            atomic_store(&c->entered, 1);
            atomic_store(&c->exited, 1);
            return THREAD_OK;
        }
        atomic_store(&c->entered, 1);
        if (c->wait_for_closer_wait) {
            // Wait until the closer thread drops its borrow and blocks in ui_host_table_wait
            // (in_flight drops from 2 to 1 with deferred still true).
            if (!wait_until_in_flight(c->tbl, c->slot, 1u, &c->abort_wait)) {
                if (atomic_load(&c->abort_wait) == 0) atomic_store(&c->worker_err, 4);
                goto done;
            }
        } else {
            if (!wait_until_ge(&c->proceed, 1)) {
                atomic_store(&c->worker_err, 5);
                goto done;
            }
        }
        if (atomic_load(&c->closed) != 0) atomic_store(&c->worker_err, 3);
    }
done:
    atomic_store(&c->exited, 1);
    return THREAD_OK;
}

static int test_cross_thread_drains(void) {
    UiHostTable t = UI_HOST_TABLE_INIT;

    // 1. Normal cross-thread drain.
    CrossCtx c1 = { .tbl = &t };
    c1.handle = ui_host_table_alloc(&t, &c1);
    CHECK(c1.handle != 0uLL, 79);
    TestThread th1;
    CHECK(thread_spawn(&th1, cross_worker, &c1), 80);
    if (!wait_until_ge(&c1.entered, 1)) {
        fail_timeout(81, __LINE__, "c1 worker timed out entering borrow");
    }
    if (!ui_host_table_close(&t, c1.handle, cross_wake_release, cross_close)) {
        fail_msg(82, __LINE__, "c1 close returned false");
        atomic_store(&c1.proceed, 1);
        thread_join(th1);
        return 82;
    }
    thread_join(th1);
    CHECK(atomic_load(&c1.worker_err) == 0 && atomic_load(&c1.woke) == 1 && atomic_load(&c1.closed) == 1, 83);

    // 2a. Deferred close (remote-first drain): worker exits its borrow before main exits its borrow;
    //     worker does not run teardown, and main runs teardown on its own thread on exit.
    CrossCtx c2a = { .tbl = &t };
    c2a.handle = ui_host_table_alloc(&t, &c2a);
    TestThread th2a;
    {
        UI_HOST_BORROW(CrossCtx, mb, &t, c2a.handle);
        CHECK(mb == &c2a, 84);
        CHECK(thread_spawn(&th2a, cross_worker, &c2a), 85);
        if (!wait_until_ge(&c2a.entered, 1)) {
            fail_timeout(86, __LINE__, "c2a worker timed out entering borrow");
        }
        int err = 0;
        if (!ui_host_table_close(&t, c2a.handle, cross_wake_only, cross_close)) {
            fail_msg(87, __LINE__, "c2a deferred close returned false");
            err = 87;
        } else if (atomic_load(&c2a.woke) != 1 || atomic_load(&c2a.closed) != 0) {
            fail_msg(88, __LINE__, "c2a expected woke=1 and closed=0 while deferred");
            err = 88;
        } else {
            atomic_store(&c2a.proceed, 1);
            if (!wait_until_ge(&c2a.exited, 1)) {
                fail_timeout(89, __LINE__, "c2a worker timed out exiting borrow");
            }
            if (atomic_load(&c2a.closed) != 0) {
                fail_msg(90, __LINE__, "c2a closed prematurely before closer dropped borrow");
                err = 90;
            }
        }
        if (err != 0) {
            atomic_store(&c2a.proceed, 1);
            UI_HOST_END_BORROW(mb);
            thread_join(th2a);
            return err;
        }
    }
    thread_join(th2a);
    CHECK(atomic_load(&c2a.worker_err) == 0 && atomic_load(&c2a.closed) == 1, 91);
    CHECK(ui_host_table_thread_equal(c2a.closed_on, ui_host_table_self_thread()), 92);

    // 2b. Deferred close (closer-first drain): worker holds borrow until main exits its borrow and
    //     blocks waiting for remote in_flight to reach 0 (in_flight == 1 && deferred), then releases;
    //     main wakes and runs teardown on the closer thread.
    CrossCtx c2b = { .tbl = &t, .wait_for_closer_wait = true };
    c2b.handle = ui_host_table_alloc(&t, &c2b);
    CHECK(ui_host_table_decode(c2b.handle, &c2b.slot), 93);
    TestThread th2b;
    {
        UI_HOST_BORROW(CrossCtx, mb, &t, c2b.handle);
        CHECK(mb == &c2b, 94);
        CHECK(thread_spawn(&th2b, cross_worker, &c2b), 95);
        if (!wait_until_ge(&c2b.entered, 1)) {
            fail_timeout(96, __LINE__, "c2b worker timed out entering borrow");
        }
        int err = 0;
        if (!ui_host_table_close(&t, c2b.handle, cross_wake_only, cross_close)) {
            fail_msg(97, __LINE__, "c2b deferred close returned false");
            err = 97;
        } else if (atomic_load(&c2b.woke) != 1 || atomic_load(&c2b.closed) != 0) {
            fail_msg(98, __LINE__, "c2b expected woke=1 and closed=0 while deferred");
            err = 98;
        }
        if (err != 0) {
            atomic_store(&c2b.abort_wait, 1);
            UI_HOST_END_BORROW(mb);
            thread_join(th2b);
            return err;
        }
        // Leaving this scope drops main's borrow and blocks on t.cv until th2b releases.
    }
    thread_join(th2b);
    CHECK(atomic_load(&c2b.worker_err) == 0 && atomic_load(&c2b.closed) == 1, 99);
    CHECK(ui_host_table_thread_equal(c2b.closed_on, ui_host_table_self_thread()), 100);

    // 3. Remote closes first while main holds borrow; main's re-entrant close returns false;
    //    when main exits borrow, remote finishes teardown once.
    CrossCtx c3 = { .tbl = &t, .worker_closes = true };
    c3.handle = ui_host_table_alloc(&t, &c3);
    TestThread th3;
    {
        UI_HOST_BORROW(CrossCtx, mb, &t, c3.handle);
        CHECK(mb == &c3, 101);
        CHECK(thread_spawn(&th3, cross_worker, &c3), 102);
        if (!wait_until_ge(&c3.woke, 1)) {
            fail_timeout(103, __LINE__, "c3 closer timed out waking main");
        }
        int err = 0;
        void *unexpected = ui_host_table_borrow(&t, c3.handle);
        if (unexpected != NULL) {
            fail_msg(104, __LINE__, "c3 borrow succeeded while closing");
            ui_host_table_end_borrow(&t, c3.handle);
            err = 104;
        } else if (ui_host_table_close(&t, c3.handle, cross_wake_only, cross_close)) {
            fail_msg(105, __LINE__, "c3 re-entrant close succeeded while remote closer active");
            err = 105;
        } else if (atomic_load(&c3.closed) != 0) {
            fail_msg(106, __LINE__, "c3 closed prematurely while main borrow held");
            err = 106;
        }
        if (err != 0) {
            // Drop main's borrow before joining th3 so the remote closer can drain and exit.
            UI_HOST_END_BORROW(mb);
            thread_join(th3);
            return err;
        }
    }
    thread_join(th3);
    CHECK(atomic_load(&c3.worker_err) == 0 && atomic_load(&c3.closed) == 1, 107);

    // 4. Bogus cross-thread end_borrow does not decrement main's active borrow.
    CrossCtx c4 = { .tbl = &t, .bogus_end_only = true };
    c4.handle = ui_host_table_alloc(&t, &c4);
    TestThread th4;
    {
        UI_HOST_BORROW(CrossCtx, mb, &t, c4.handle);
        CHECK(mb == &c4, 108);
        CHECK(thread_spawn(&th4, cross_worker, &c4), 109);
        thread_join(th4);
        CHECK(atomic_load(&c4.entered) == 1, 110);
        CHECK(ui_host_table_close(&t, c4.handle, cross_wake_only, cross_close), 111);
        CHECK(atomic_load(&c4.closed) == 0, 112);
    }
    CHECK(atomic_load(&c4.closed) == 1, 113);
    return 0;
}

typedef struct OverflowCtx {
    UiHostTable *tbl;
    uint64_t     handle;
    atomic_int   entered;
    atomic_int   release_go;
    atomic_int   closes;
    atomic_int   err;
} OverflowCtx;

static void overflow_close(void *ptr) {
    OverflowCtx *c = (OverflowCtx *)ptr;
    atomic_fetch_add(&c->closes, 1);
}

static void overflow_wake(void *ptr) {
    OverflowCtx *c = (OverflowCtx *)ptr;
    atomic_store(&c->release_go, 1);
}

static THREAD_RET overflow_worker(THREAD_ARG raw) {
    OverflowCtx *c = (OverflowCtx *)raw;
    UI_HOST_BORROW(OverflowCtx, b, c->tbl, c->handle);
    if (b != c) {
        atomic_store(&c->err, 1);
        atomic_fetch_add(&c->entered, 1);
        return THREAD_OK;
    }
    // Nested borrow in overflow node too.
    UI_HOST_BORROW(OverflowCtx, b2, c->tbl, c->handle);
    if (b2 != c) atomic_store(&c->err, 2);
    atomic_fetch_add(&c->entered, 1);
    if (!wait_until_ge(&c->release_go, 1)) atomic_store(&c->err, 4);
    if (atomic_load(&c->closes) != 0) atomic_store(&c->err, 3);
    return THREAD_OK;
}

static int test_borrower_overflow(void) {
    enum { N = UI_HOST_INLINE_BORROWERS + 8 };
    UiHostTable t = UI_HOST_TABLE_INIT;
    OverflowCtx ctx = { .tbl = &t };
    ctx.handle = ui_host_table_alloc(&t, &ctx);
    CHECK(ctx.handle != 0uLL, 120);

    TestThread ths[N];
    for (int i = 0; i < N; i++) {
        if (!thread_spawn(&ths[i], overflow_worker, &ctx)) {
            atomic_store(&ctx.release_go, 1);
            for (int j = 0; j < i; j++) thread_join(ths[j]);
            fprintf(stderr, "ui_host_table_test FAILED (121) at line %d: thread_spawn failed at %d\n",
                    __LINE__, i);
            fflush(stderr);
            return 121;
        }
    }
    if (!wait_until_ge(&ctx.entered, N)) {
        // A worker wedged inside ui_host_table_borrow would hang thread_join; exit directly
        // to avoid both deadlock and stack-use-after-return on ctx/t.
        fail_timeout(122, __LINE__, "overflow workers timed out entering borrow");
    }

    // Main thread also overflows past UI_HOST_INLINE_BORROWERS and triggers deferred close.
    {
        UI_HOST_BORROW(OverflowCtx, mb, &t, ctx.handle);
        int err = 0;
        if (mb != &ctx) {
            fail_msg(123, __LINE__, "mb != &ctx");
            err = 123;
        } else if (!ui_host_table_close(&t, ctx.handle, overflow_wake, overflow_close)) {
            fail_msg(124, __LINE__, "overflow deferred close returned false");
            err = 124;
        } else if (atomic_load(&ctx.closes) != 0) {
            fail_msg(125, __LINE__, "overflow closed while main borrow held");
            err = 125;
        }
        if (err != 0) {
            atomic_store(&ctx.release_go, 1);
            UI_HOST_END_BORROW(mb);
            for (int i = 0; i < N; i++) thread_join(ths[i]);
            return err;
        }
    }
    for (int i = 0; i < N; i++) thread_join(ths[i]);
    CHECK(atomic_load(&ctx.err) == 0 && atomic_load(&ctx.closes) == 1, 126);
    return 0;
}

int main(void) {
    install_watchdog();
    int rc = 0;
    if ((rc = test_basic_capacity_and_aba()) != 0) return rc;
    if ((rc = test_deferred_single_and_nested()) != 0) return rc;
    if ((rc = test_two_tables_isolated()) != 0) return rc;
    if ((rc = test_cross_thread_drains()) != 0) return rc;
    if ((rc = test_borrower_overflow()) != 0) return rc;
    return 0;
}
