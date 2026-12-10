#include "nfc.h"
#include "utf8.h"
#include "nfc_tables.h"
#include <stdlib.h>
#include <string.h>

#define H_LBASE TC_HANGUL_LBASE   /* 0x1100 */
#define H_VBASE TC_HANGUL_VBASE   /* 0x1161 */
#define H_TBASE TC_HANGUL_TBASE   /* 0x11A7 */
#define H_SBASE TC_HANGUL_SBASE   /* 0xAC00 */
#define H_LCNT  19
#define H_VCNT  21
#define H_TCNT  28
#define H_NCNT  TC_HANGUL_NCOUNT  /* VCNT*TCNT = 588 */
#define H_SCNT  TC_HANGUL_SCOUNT  /* 11172 */

static int is_jamo(uint32_t cp) {
    return (cp >= 0x1100 && cp < 0x1113) ||
           (cp >= 0x1161 && cp < 0x1176) ||
           (cp >= 0x11A8 && cp < 0x11C3);
}

static void emit_cp(tc_nfc *n, uint32_t cp) {
    tc_nfc_emit(n, cp);
}

void tc_nfc_init(tc_nfc *n, tc_buf *out) {
    memset(n, 0, sizeof(*n));
    n->out = out;
}

void tc_nfc_free(tc_nfc *n) {
    free(n->run);
    free(n->scratch);
    free(n->comp);
    n->run = n->scratch = n->comp = NULL;
    n->run_cap = n->run_n = 0;
    n->scratch_cap = n->comp_cap = 0;
}

void tc_nfc_reset(tc_nfc *n) {
    n->run_n = 0;
    n->have_run = 0;
    n->run_started = 0;
    tc_nfc_clear_starter(n);
    n->h_kind = 0;
    n->h_pending = 0;
}

int tc_nfc_grow_run(tc_nfc *n, size_t need) {
    if (need <= n->run_cap)
        return 1;
    size_t cap = n->run_cap ? n->run_cap : 8;
    while (cap < need)
        cap <<= 1;
    uint32_t *p = (uint32_t *)realloc(n->run, cap * sizeof(uint32_t));
    if (!p)
        return 0;
    n->run = p;
    n->run_cap = cap;
    return 1;
}

/* ---- O(1) canonical decomposition lookup via the generated index ---- */
static inline const tc_decomp_t *find_decomp(uint32_t cp) {
    uint32_t slot = tc_decomp_idx[cp];
    return slot ? &tc_decomp[slot - 1] : NULL;
}

static inline uint32_t try_compose(uint32_t starter, uint32_t b) {
    if (!tc_is_comp_starter(starter))
        return 0;
    return tc_compose_lookup(starter, b);
}

/* Ensure a persistent scratch array of at least `need` uint32 exists. */
static int ensure_buf(uint32_t **pp, size_t *pcap, size_t need) {
    if (need <= *pcap)
        return 1;
    size_t cap = *pcap ? *pcap : 16;
    while (cap < need)
        cap <<= 1;
    uint32_t *p = (uint32_t *)realloc(*pp, cap * sizeof(uint32_t));
    if (!p)
        return 0;
    *pp = p;
    *pcap = cap;
    return 1;
}

/* ---- stable sort of one mark slice [lo, hi) by ccc ---- */
static void sort_marks(tc_nfc *n, uint32_t *src, size_t lo, size_t hi) {
    size_t m = hi - lo;
    if (m < 2)
        return;
    /* Small segments: insertion sort is O(m) with zero swaps when already
     * ordered (the common case) and has far lower constant cost than counting
     * sort (no multi-KB array clearing). Counting sort is reserved for large
     * segments such as million-mark storms. */
    if (m <= 32) {
        for (size_t i = lo + 1; i < hi; i++) {
            uint32_t key = src[i];
            unsigned kc = tc_ccc[key];
            size_t j = i;
            while (j > lo && tc_ccc[src[j - 1]] > kc) {
                src[j] = src[j - 1];
                j--;
            }
            src[j] = key;
        }
        return;
    }
    if (!ensure_buf(&n->scratch, &n->scratch_cap, m)) {
        /* allocation failure: correct insertion-sort fallback */
        for (size_t i = lo + 1; i < hi; i++) {
            uint32_t key = src[i];
            size_t j = i;
            while (j > lo && tc_ccc[src[j - 1]] > tc_ccc[key]) {
                src[j] = src[j - 1];
                j--;
            }
            src[j] = key;
        }
        return;
    }
    uint32_t *tmp = n->scratch;
    size_t count[241], off[241];
    uint16_t touched[241];
    size_t nt = 0;
    memset(count, 0, sizeof(count));
    for (size_t i = lo; i < hi; i++) {
        unsigned c = tc_ccc[src[i]];
        if (count[c] == 0)
            touched[nt++] = (uint16_t)c;
        count[c]++;
    }
    for (size_t i = 1; i < nt; i++) {
        uint16_t k = touched[i];
        size_t j = i;
        while (j > 0 && touched[j - 1] > k) {
            touched[j] = touched[j - 1];
            j--;
        }
        touched[j] = k;
    }
    size_t sum = 0;
    for (size_t i = 0; i < nt; i++) {
        unsigned c = touched[i];
        off[c] = sum;
        sum += count[c];
    }
    for (size_t i = lo; i < hi; i++) {
        unsigned c = tc_ccc[src[i]];
        tmp[off[c]++] = src[i];
    }
    memcpy(src + lo, tmp, m * sizeof(uint32_t));
}

/* Close an open mark segment: order its marks, compose, then emit. When the
 * segment has a pre-emitted starter, rewind the buffer to the position before
 * that starter so the composed form replaces it exactly. On return the
 * segment is cleared and the surviving starter (if any) becomes last_s. */
static void close_segment(tc_nfc *n) {
    if (!n->have_run)
        return;
    if (n->run_started)
        sort_marks(n, n->run, 1, n->run_n);
    else
        sort_marks(n, n->run, 0, n->run_n);

    if (n->run_started) {
        /* Fast path: a starter that cannot start any primary composition can
         * never fuse with a mark. Its bytes are already in the output and stay
         * unchanged, so do NOT rewind — just append the canonically ordered
         * marks. This avoids a setpos plus re-encoding the starter and is the
         * dominant combining-storm case. */
        if (!tc_is_comp_starter(n->run[0])) {
            tc_nfc_emit_many(n, n->run + 1, n->run_n - 1);
            tc_nfc_set_last_starter(n, n->run[0]);
            n->have_run = 0; n->run_n = 0; n->run_started = 0;
            return;
        }
        tc_nfc_setpos(n, n->seg_out_pos);   /* drop pre-emitted starter */
        if (!ensure_buf(&n->comp, &n->comp_cap, n->run_n ? n->run_n : 1)) {
            for (size_t i = 0; i < n->run_n; i++)
                emit_cp(n, n->run[i]);
            n->have_run = 0; n->run_n = 0; n->run_started = 0;
            return;
        }
        uint32_t *o = n->comp;
        size_t out_n = 0;
        o[out_n++] = n->run[0];
        for (size_t i = 1; i < n->run_n; i++) {
            uint32_t b = n->run[i];
            unsigned prev_ccc = tc_ccc[o[out_n - 1]];
            int blocked = (prev_ccc != 0 && prev_ccc >= tc_ccc[b]);
            uint32_t comp = try_compose(o[0], b);
            if (comp && !blocked)
                o[0] = comp;
            else
                o[out_n++] = b;
        }
        for (size_t i = 0; i < out_n; i++)
            emit_cp(n, o[i]);
        tc_nfc_set_last_starter(n, o[0]);
    } else {
        /* leading marks with no starter: ordering only, never compose */
        for (size_t i = 0; i < n->run_n; i++)
            emit_cp(n, n->run[i]);
    }
    n->have_run = 0;
    n->run_started = 0;
    n->run_n = 0;
}

/* ---- Hangul (algorithmic, no table) ---- */
static void hangul_flush(tc_nfc *n) {
    if (n->h_kind) {
        uint32_t s = n->h_pending;
        emit_cp(n, s);
        tc_nfc_set_last_starter(n, s);
        n->h_kind = 0;
        n->h_pending = 0;
    }
}

static uint32_t lv_syllable(uint32_t l, uint32_t v) {
    return H_SBASE + (l - H_LBASE) * H_NCNT + (v - H_VBASE) * H_TCNT;
}

static void put_jamo(tc_nfc *n, uint32_t cp) {
    int is_l = (cp >= 0x1100 && cp < 0x1113);
    int is_v = (cp >= 0x1161 && cp < 0x1176);

    if (is_l) {
        hangul_flush(n);
        n->h_kind = 1;
        n->h_pending = cp;
        return;
    }
    if (is_v) {
        if (n->h_kind == 1) {
            n->h_pending = lv_syllable(n->h_pending, cp);
            n->h_kind = 2;
        } else {
            hangul_flush(n);
            emit_cp(n, cp);
            tc_nfc_clear_starter(n);
        }
        return;
    }
    if (n->h_kind == 2) {
        emit_cp(n, n->h_pending + (cp - H_TBASE));
        n->h_kind = 0;
        n->h_pending = 0;
        tc_nfc_clear_starter(n);
    } else {
        hangul_flush(n);
        emit_cp(n, cp);
        tc_nfc_clear_starter(n);
    }
}

static void put_syllable_decomp(tc_nfc *n, uint32_t s) {
    uint32_t idx = s - H_SBASE;
    uint32_t l = H_LBASE + idx / H_NCNT;
    uint32_t v = H_VBASE + (idx % H_NCNT) / H_TCNT;
    uint32_t t = H_TBASE + idx % H_TCNT;
    hangul_flush(n);
    uint32_t lv = lv_syllable(l, v);
    if (t != H_TBASE) {
        emit_cp(n, lv + (t - H_TBASE));
        tc_nfc_clear_starter(n);
    } else {
        n->h_kind = 2;
        n->h_pending = lv;
    }
}

/* ---- generic routing ---- */
static void route_starter(tc_nfc *n, uint32_t cp) {
    close_segment(n);
    hangul_flush(n);
    if (n->have_s) {
        uint32_t comp = try_compose(n->last_s, cp);
        if (comp) {
            tc_nfc_setpos(n, tc_nfc_pos(n) - tc_utf8_len(n->last_s));
            emit_cp(n, comp);
            tc_nfc_set_last_starter(n, comp);
            return;
        }
    }
    emit_cp(n, cp);
    tc_nfc_set_last_starter(n, cp);
}

static void route_mark(tc_nfc *n, uint32_t cp) {
    if (!n->have_run) {
        n->have_run = 1;
        n->run_n = 0;
        n->run_started = 0;
        if (n->have_s) {
            /* start a segment around the already-emitted last starter */
            if (!tc_nfc_grow_run(n, 1))
                return;
            n->run[0] = n->last_s;
            n->run_n = 1;
            n->run_started = 1;
            n->seg_out_pos =
                tc_nfc_pos(n) - tc_utf8_len(n->last_s);
            tc_nfc_clear_starter(n);
        }
    }
    if (!tc_nfc_grow_run(n, n->run_n + 1))
        return;
    n->run[n->run_n++] = cp;
}

static void expand_cp(tc_nfc *n, uint32_t cp, int depth) {
    if (depth > 16) {
        if (tc_ccc[cp] == 0) route_starter(n, cp);
        else route_mark(n, cp);
        return;
    }
    const tc_decomp_t *d = find_decomp(cp);
    if (!d) {
        if (tc_ccc[cp] == 0)
            route_starter(n, cp);
        else
            route_mark(n, cp);
        return;
    }
    for (uint8_t i = 0; i < d->len; i++)
        expand_cp(n, d->d[i], depth + 1);
}

void tc_nfc_put(tc_nfc *n, uint32_t cp) {
    if (tc_is_hangul_syllable(cp)) {
        close_segment(n);
        put_syllable_decomp(n, cp);
        return;
    }
    if (is_jamo(cp)) {
        close_segment(n);
        put_jamo(n, cp);
        return;
    }
    hangul_flush(n);
    expand_cp(n, cp, 0);
}

void tc_nfc_flush(tc_nfc *n) {
    close_segment(n);
    hangul_flush(n);
}
