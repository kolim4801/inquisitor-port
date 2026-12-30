#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L
/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "band_pool.h"

#include <pthread.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#define INQ_BAND_MAX_THREADS 8

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_run_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_scratch_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_start = PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_done = PTHREAD_COND_INITIALIZER;
static pthread_t g_workers[INQ_BAND_MAX_THREADS - 1];
static int32_t g_ids[INQ_BAND_MAX_THREADS - 1];
static unsigned long g_initial_generation[INQ_BAND_MAX_THREADS - 1];
static int32_t g_threads = 1;
static int32_t g_worker_count;
static unsigned long g_generation;
static inq_band_fn g_fn;
static void *g_ctx;
static int32_t g_bands;
static int32_t g_rows;
_Alignas(64) static int32_t g_pending;
_Alignas(64) static _Atomic int32_t g_next_row;
static bool g_stop;
static uint8_t *g_scratch;
static size_t g_scratch_cap;
static _Thread_local bool g_in_dispatch;

static int32_t auto_threads(void)
{
    const char *env = getenv("INQ_RENDER_THREADS");
    long n;
    if (env != NULL && env[0] >= '1' && env[0] <= '8' && env[1] == '\0')
        return (int32_t)(env[0] - '0');
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    n = (long)si.dwNumberOfProcessors;
#else
    n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    if (n < 1) n = 1;
    if (n > 4) n = 4;
#if defined(__aarch64__) || defined(__arm__)
    return (int32_t)(n >= 4 ? n - 1 : n);
#else
    return (int32_t)n;
#endif
}

static void *worker_main(void *arg)
{
    int32_t id = *(int32_t *)arg;
    unsigned long seen = g_initial_generation[id - 1];
    pthread_mutex_lock(&g_mutex);
    for (;;) {
        while (!g_stop && seen == g_generation)
            pthread_cond_wait(&g_start, &g_mutex);
        if (g_stop) break;
        seen = g_generation;
        if (id < g_bands) {
            inq_band_fn fn = g_fn;
            void *ctx = g_ctx;
            pthread_mutex_unlock(&g_mutex);
            g_in_dispatch = true;
            for (;;) {
                int32_t y0 = atomic_fetch_add_explicit(&g_next_row, 32,
                                                       memory_order_relaxed);
                int32_t y1;
                if (y0 >= g_rows) break;
                y1 = y0 + 32;
                if (y1 > g_rows) y1 = g_rows;
                fn(y0, y1, ctx);
            }
            g_in_dispatch = false;
            pthread_mutex_lock(&g_mutex);
            if (--g_pending == 0) pthread_cond_signal(&g_done);
        }
    }
    pthread_mutex_unlock(&g_mutex);
    return NULL;
}

/* The caller holds g_run_mutex, so no dispatch can be active. */
static void stop_workers(void)
{
    int32_t i;
    pthread_mutex_lock(&g_mutex);
    g_stop = true;
    pthread_cond_broadcast(&g_start);
    pthread_mutex_unlock(&g_mutex);
    for (i = 0; i < g_worker_count; ++i)
        pthread_join(g_workers[i], NULL);
    g_worker_count = 0;
    pthread_mutex_lock(&g_mutex);
    g_stop = false;
    g_generation = 0;
    pthread_mutex_unlock(&g_mutex);
}

static void shutdown_pool(void)
{
    pthread_mutex_lock(&g_run_mutex);
    stop_workers();
    pthread_mutex_lock(&g_scratch_mutex);
    free(g_scratch);
    g_scratch = NULL;
    g_scratch_cap = 0;
    pthread_mutex_unlock(&g_scratch_mutex);
    pthread_mutex_unlock(&g_run_mutex);
    pthread_cond_destroy(&g_start);
    pthread_cond_destroy(&g_done);
    pthread_mutex_destroy(&g_mutex);
    pthread_mutex_destroy(&g_scratch_mutex);
    pthread_mutex_destroy(&g_run_mutex);
}

static void init_pool(void)
{
    g_threads = auto_threads();
    (void)atexit(shutdown_pool);
}

void inq_band_pool_set_threads(int32_t n)
{
    pthread_once(&g_once, init_pool);
    if (n <= 0) n = auto_threads();
    if (n > INQ_BAND_MAX_THREADS) n = INQ_BAND_MAX_THREADS;
    /* A callback cannot resize its own active dispatch. */
    if (g_in_dispatch) return;
    pthread_mutex_lock(&g_run_mutex);
    if (g_threads != n) {
        stop_workers();
        g_threads = n;
    }
    pthread_mutex_unlock(&g_run_mutex);
}

int32_t inq_band_pool_threads(void)
{
    int32_t n;
    pthread_once(&g_once, init_pool);
    if (g_in_dispatch) return g_threads;
    pthread_mutex_lock(&g_run_mutex);
    n = g_threads;
    pthread_mutex_unlock(&g_run_mutex);
    return n;
}

void inq_band_pool_run(int32_t total_rows, int32_t min_rows_per_band,
                       inq_band_fn fn, void *ctx)
{
    int32_t bands, i;
    pthread_once(&g_once, init_pool);
    if (fn == NULL || total_rows <= 0) return;
    if (g_in_dispatch || min_rows_per_band <= 0 ||
        (int64_t)total_rows < (int64_t)min_rows_per_band * 2) {
        bool nested = g_in_dispatch;
        g_in_dispatch = true;
        fn(0, total_rows, ctx);
        g_in_dispatch = nested;
        return;
    }
    pthread_mutex_lock(&g_run_mutex);
    bands = total_rows / min_rows_per_band;
    if (bands > g_threads) bands = g_threads;
    while (g_worker_count < bands - 1) {
        i = g_worker_count;
        g_ids[i] = i + 1;
        g_initial_generation[i] = g_generation;
        if (pthread_create(&g_workers[i], NULL, worker_main, &g_ids[i]) != 0)
            break;
        ++g_worker_count;
    }
    if (bands > g_worker_count + 1) bands = g_worker_count + 1;
    if (bands > 1) {
        pthread_mutex_lock(&g_mutex);
        g_bands = bands;
        g_rows = total_rows;
        g_fn = fn;
        g_ctx = ctx;
        atomic_store_explicit(&g_next_row, total_rows / bands,
                              memory_order_relaxed);
        g_pending = bands - 1;
        ++g_generation;
        pthread_cond_broadcast(&g_start);
        pthread_mutex_unlock(&g_mutex);
    }
    g_in_dispatch = true;
    fn(0, total_rows / bands, ctx);
    g_in_dispatch = false;
    if (bands > 1) {
        pthread_mutex_lock(&g_mutex);
        while (g_pending != 0) pthread_cond_wait(&g_done, &g_mutex);
        pthread_mutex_unlock(&g_mutex);
    }
    pthread_mutex_unlock(&g_run_mutex);
}

uint8_t *inq_band_pool_scratch(size_t bytes)
{
    uint8_t *p;
    if (bytes == 0) return NULL;
    pthread_once(&g_once, init_pool);
    pthread_mutex_lock(&g_scratch_mutex);
    if (g_scratch_cap < bytes) {
        p = realloc(g_scratch, bytes);
        if (p == NULL) {
            pthread_mutex_unlock(&g_scratch_mutex);
            return NULL;
        }
        g_scratch = p;
        g_scratch_cap = bytes;
    }
    p = g_scratch;
    pthread_mutex_unlock(&g_scratch_mutex);
    return p;
}
