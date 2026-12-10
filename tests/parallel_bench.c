/* Pure-C multi-thread scaling benchmark: measures the engine's own parallel
 * speedup independent of Python/GIL. Uses pthreads on independent tc_ctx. */
#define _POSIX_C_SOURCE 199309L
#include "../src/textclean/clean.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double now(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
static uint32_t st = 1;
static uint32_t xrnd(void) { uint32_t x = st; x ^= x << 13; x ^= x >> 17;
    x ^= x << 5; return (st = x); }

#define NJOBS 2000
static uint8_t *inputs[NJOBS];
static size_t   lengths[NJOBS];
static uint8_t *outputs[NJOBS];
static size_t   outlens[NJOBS];

typedef struct { int tid, nth; } warg;
static void *worker2(void *a) {
    warg *w = (warg *)a;
    for (int j = w->tid; j < NJOBS; j += w->nth) {
        tc_ctx c; tc_ctx_init(&c);
        tc_ctx_feed(&c, inputs[j], lengths[j]);
        tc_ctx_finish(&c);
        outputs[j] = malloc(c.out.n);
        memcpy(outputs[j], c.out.p, c.out.n);
        outlens[j] = c.out.n;
        tc_ctx_free(&c);
    }
    return NULL;
}

static double run_threads(int nth, int keep) {
    if (!keep)
        for (int j = 0; j < NJOBS; j++) { free(outputs[j]); outputs[j] = NULL; }
    pthread_t th[32]; warg wa[32];
    double t0 = now();
    for (int t = 0; t < nth; t++) {
        wa[t].tid = t; wa[t].nth = nth;
        pthread_create(&th[t], NULL, worker2, &wa[t]);
    }
    for (int t = 0; t < nth; t++) pthread_join(th[t], NULL);
    return now() - t0;
}

int main(void) {
    size_t each = 32 * 1024;
    for (int j = 0; j < NJOBS; j++) {
        uint8_t *b = malloc(each); size_t i = 0;
        while (i < each) {
            uint32_t r = xrnd() % 100;
            if (r < 45) { size_t k = 1 + xrnd() % 8;
                for (size_t q = 0; q < k && i < each; q++) b[i++] = 'a' + xrnd() % 26;
            } else if (r < 90) { uint32_t cp = 0x4E00 + xrnd() % 20000;
                if (i + 3 <= each) { b[i++] = 0xE0 | (cp >> 12);
                    b[i++] = 0x80 | ((cp >> 6) & 0x3F); b[i++] = 0x80 | (cp & 0x3F); }
            } else if (i < each) b[i++] = ' ';
        }
        inputs[j] = b; lengths[j] = each;
    }
    double t1 = run_threads(1, 1);
    /* deep-copy the single-thread reference so later frees cannot alias it */
    uint8_t *ref[NJOBS]; size_t refl[NJOBS];
    for (int j = 0; j < NJOBS; j++) {
        refl[j] = outlens[j];
        ref[j] = malloc(refl[j]);
        memcpy(ref[j], outputs[j], refl[j]);
    }
    printf("threads 1: %.3f s\n", t1);
    for (int nth = 2; nth <= 8; nth *= 2) {
        double t = run_threads(nth, 0);
        int ok = 1;
        for (int j = 0; j < NJOBS; j++)
            if (outlens[j] != refl[j] || memcmp(outputs[j], ref[j], refl[j])) ok = 0;
        printf("threads %d: %.3f s  speedup %.2fx  correct=%d\n",
               nth, t, t1 / t, ok);
    }
    for (int j = 0; j < NJOBS; j++) free(ref[j]);
    return 0;
}
