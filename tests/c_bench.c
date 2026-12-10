/* Pure-C throughput benchmark for the engine core. */
#define _POSIX_C_SOURCE 199309L
#include "../src/textclean/clean.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static uint32_t rng_state = 12345;
static uint32_t xrnd(void) {
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return (rng_state = x);
}

/* mixed Chinese/English/HTML web text */
static size_t make_web(uint8_t *buf, size_t n) {
    static const char *tags[] = {"<p>", "</p>", "<div>", "<a>", "<br/>"};
    size_t i = 0;
    while (i < n) {
        uint32_t r = xrnd() % 100;
        if (r < 40) {                          /* ASCII word */
            size_t k = 1 + xrnd() % 8;
            for (size_t j = 0; j < k && i < n; j++)
                buf[i++] = (uint8_t)('a' + xrnd() % 26);
        } else if (r < 85) {                   /* CJK BMP char */
            uint32_t cp = 0x4E00 + xrnd() % (0x9FFF - 0x4E00);
            if (i + 3 <= n) {
                buf[i++] = (uint8_t)(0xE0 | (cp >> 12));
                buf[i++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
                buf[i++] = (uint8_t)(0x80 | (cp & 0x3F));
            }
        } else {                               /* tag / space */
            const char *t = tags[xrnd() % 5];
            size_t k = strlen(t);
            if (i + k <= n) { memcpy(buf + i, t, k); i += k; }
        }
        if (i < n && (xrnd() % 10 == 0)) buf[i++] = ' ';
    }
    return i;
}

/* canonical reordering storm */
static size_t make_storm(uint8_t *buf, size_t n) {
    static const uint32_t marks[] = {0x300,0x301,0x302,0x308,0x313,
                                     0x323,0x327,0x344,0x345};
    size_t i = 0;
    while (i < n) {
        buf[i++] = 'e';
        size_t k = 2 + xrnd() % 28;
        for (size_t j = 0; j < k && i + 3 <= n; j++) {
            uint32_t cp = marks[xrnd() % 9];
            buf[i++] = (uint8_t)(0xC0 | (cp >> 6));
            buf[i++] = (uint8_t)(0x80 | (cp & 0x3F));
        }
    }
    return i;
}

static double bench(size_t (*make)(uint8_t*, size_t), size_t n, int repeat) {
    uint8_t *in = malloc(n);
    make(in, n);
    tc_ctx c; tc_ctx_init(&c);
    double best = 1e9;
    for (int r = 0; r < repeat; r++) {
        tc_ctx_reset(&c);
        double t0 = now_s();
        tc_ctx_feed(&c, in, n);
        tc_ctx_finish(&c);
        double t1 = now_s();
        if (t1 - t0 < best) best = t1 - t0;
    }
    double mbps = n / best / 1e6;
    tc_ctx_free(&c);
    free(in);
    return mbps;
}

int main(void) {
    size_t n = 256 * 1024 * 1024;
    printf("web   : %7.1f MB/s\n", bench(make_web, n, 3));
    printf("storm : %7.1f MB/s\n", bench(make_storm, n, 3));
    return 0;
}
