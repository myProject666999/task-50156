#define _POSIX_C_SOURCE 199309L
#include "../src/textclean/clean.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double now(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
static uint32_t st = 7;
static uint32_t xrnd(void) { uint32_t x = st; x ^= x << 13; x ^= x >> 17;
    x ^= x << 5; return (st = x); }

static double run(const uint8_t *in, size_t n, int reps) {
    tc_ctx c; tc_ctx_init(&c);
    double best = 1e9;
    for (int r = 0; r < reps; r++) {
        tc_ctx_reset(&c);
        double t0 = now();
        tc_ctx_feed(&c, in, n);
        tc_ctx_finish(&c);
        double t1 = now();
        if (t1 - t0 < best) best = t1 - t0;
    }
    tc_ctx_free(&c);
    return n / best / 1e6;
}

int main(void) {
    size_t n = 8 * 1024 * 1024;
    uint8_t *web = malloc(n), *storm = malloc(n);
    /* web: ~45% CJK, ~50% ASCII, tags */
    size_t i = 0;
    while (i < n) {
        uint32_t r = xrnd() % 100;
        if (r < 45) { size_t k = 1 + xrnd() % 8;
            for (size_t j = 0; j < k && i < n; j++) web[i++] = 'a' + xrnd() % 26;
        } else if (r < 90) { uint32_t cp = 0x4E00 + xrnd() % 20000;
            if (i + 3 <= n) { web[i++] = 0xE0 | (cp >> 12);
                web[i++] = 0x80 | ((cp >> 6) & 0x3F);
                web[i++] = 0x80 | (cp & 0x3F); }
        } else if (i < n) web[i++] = ' ';
    }
    /* storm: bases with varied-ccc combining marks */
    static const uint32_t marks[] = {0x300,0x301,0x302,0x308,0x313,0x323,0x327};
    i = 0;
    while (i < n) {
        storm[i++] = 'e';
        size_t k = 2 + xrnd() % 12;
        for (size_t j = 0; j < k && i + 2 <= n; j++) {
            uint32_t cp = marks[xrnd() % 7];
            storm[i++] = (uint8_t)(0xC0 | (cp >> 6));
            storm[i++] = (uint8_t)(0x80 | (cp & 0x3F));
        }
    }
    for (int r = 0; r < 4; r++)
        printf("web %7.1f MB/s | storm %7.1f MB/s\n",
               run(web, n, 5), run(storm, n, 5));
    free(web); free(storm);
    return 0;
}
