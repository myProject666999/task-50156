#ifndef TC_BUF_H
#define TC_BUF_H
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Geometrically growing byte buffer used for output.
 * Doubles while small; beyond TC_BUF_BIG grows by 12.5% so a pathological
 * expansion (up to 3x input) cannot overshoot far past the true need. */
#define TC_BUF_BIG (1u << 24)   /* 16 MiB */

typedef struct {
    uint8_t *p;
    size_t   n;
    size_t   cap;
} tc_buf;

static inline void tc_buf_init(tc_buf *b) { b->p = NULL; b->n = b->cap = 0; }
static inline void tc_buf_free(tc_buf *b) { free(b->p); b->p = NULL; b->n = b->cap = 0; }

static inline int tc_buf_reserve(tc_buf *b, size_t extra) {
    if (b->n + extra <= b->cap)
        return 1;
    size_t want = b->n + extra;
    size_t cap = b->cap ? b->cap : 64;
    while (cap < want) {
        if (cap < TC_BUF_BIG)
            cap <<= 1;
        else
            cap += cap >> 3;
    }
    uint8_t *p = (uint8_t *)realloc(b->p, cap);
    if (!p)
        return 0;
    b->p = p;
    b->cap = cap;
    return 1;
}

static inline void tc_buf_write(void *arg, const uint8_t *p, size_t n) {
    tc_buf *b = (tc_buf *)arg;
    if (tc_buf_reserve(b, n)) {
        memcpy(b->p + b->n, p, n);
        b->n += n;
    }
}

static inline size_t tc_buf_getpos(void *arg) {
    return ((tc_buf *)arg)->n;
}

static inline void tc_buf_setpos(void *arg, size_t pos) {
    tc_buf *b = (tc_buf *)arg;
    if (pos <= b->n)
        b->n = pos;
}

static inline int tc_buf_putc(tc_buf *b, uint8_t c) {
    if (!tc_buf_reserve(b, 1))
        return 0;
    b->p[b->n++] = c;
    return 1;
}

#endif
