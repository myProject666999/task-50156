#ifndef TC_CLEAN_H
#define TC_CLEAN_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "buf.h"
#include "utf8.h"
#include "nfc.h"

/* Full pipeline context. Reusable across calls; all mutable state is inside
 * the struct, so distinct contexts are independent and thread-safe. */
typedef struct {
    tc_utf8_dec dec;
    tc_nfc      nfc;
    tc_buf      out;
} tc_ctx;

static inline void tc_ctx_init(tc_ctx *c) {
    tc_utf8_reset(&c->dec);
    tc_buf_init(&c->out);
    tc_nfc_init(&c->nfc, &c->out);
}
static inline void tc_ctx_free(tc_ctx *c) {
    tc_nfc_free(&c->nfc);
    tc_buf_free(&c->out);
}
static inline void tc_ctx_reset(tc_ctx *c) {
    tc_utf8_reset(&c->dec);
    tc_nfc_reset(&c->nfc);
    c->out.n = 0;
}

static inline void tc_emit_direct(tc_ctx *c, uint32_t cp) {
    uint8_t b[4];
    int k = tc_utf8_encode(cp, b);
    if (tc_buf_reserve(&c->out, (size_t)k)) {
        memcpy(c->out.p + c->out.n, b, (size_t)k);
        c->out.n += (size_t)k;
    }
}

/* Emit a plain starter known to be a BMP codepoint (0x800..0xFFFF): always
 * exactly 3 UTF-8 bytes, so this avoids the length branch in the generic
 * encoder. CJK ideographs — the dominant multibyte web content — hit this. */
static inline void tc_emit_bmp3(tc_ctx *c, uint32_t cp) {
    if (tc_buf_reserve(&c->out, 3)) {
        uint8_t *q = c->out.p + c->out.n;
        q[0] = (uint8_t)(0xE0 | (cp >> 12));
        q[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        q[2] = (uint8_t)(0x80 | (cp & 0x3F));
        c->out.n += 3;
    }
}

/* Hot path for an ordinary plain starter (ccc==0, no decomposition, not
 * Hangul). Emitted immediately. The only special case is fusing with the
 * previous starter when the two form a primary composition pair (rare Indic
 * vowel-sign cases). Codepoints inside the guaranteed-plain ranges (the
 * dominant CJK/emoji content) can neither start nor join such a pair, so they
 * take a straight emit+state path with no hash probe and no range retest. */
static inline void tc_put_plain(tc_ctx *c, uint32_t cp) {
    tc_nfc *nf = &c->nfc;
    if (tc_nfc_segment_open(nf) || tc_nfc_has_hangul(nf)) {
        tc_nfc_put(nf, cp);
        return;
    }
    if (tc_is_in_plain_range(cp)) {
        /* cannot compose with the predecessor; emit and record look-behind */
        if (cp < 0x10000)
            tc_emit_bmp3(c, cp);
        else
            tc_emit_direct(c, cp);
        nf->last_s = cp;
        nf->have_s = 1;
        nf->last_is_cs = 0;
        return;
    }
    if (tc_nfc_has_starter(nf) && tc_nfc_last_is_cs(nf)) {
        uint32_t prev = tc_nfc_last_starter(nf);
        uint32_t comp = tc_compose_lookup(prev, cp);
        if (comp) {
            c->out.n -= (size_t)tc_utf8_len(prev);
            tc_emit_direct(c, comp);
            tc_nfc_set_last_starter(nf, comp);
            return;
        }
    }
    if (cp >= 0x800 && cp < 0x10000)
        tc_emit_bmp3(c, cp);
    else
        tc_emit_direct(c, cp);
    tc_nfc_set_last_starter(nf, cp);
}

/* Dispatch one already-filtered codepoint.
 *
 * Plain starters (the overwhelming majority of web text) are emitted through
 * the inline immediate path. Everything else — combining marks, canonical
 * decompositions, Hangul, reordered/leading marks — goes through the general
 * tc_nfc_put engine, whose exact UAX #15 semantics are covered by the full
 * reference vector suite. Keeping all the subtle ordering/blocking cases in
 * one place is what makes the output byte-exact. */
static inline void tc_dispatch(tc_ctx *c, uint32_t cp) {
    /* Test ccc first: combining marks (the high-frequency NFC case) branch on
     * a single cached byte and reach the inline append without touching the
     * plain-starter bitmap; ccc==0 codepoints then take the starter path. */
    if (tc_ccc[cp] != 0) {
        if (tc_decomp_idx[cp] == 0 && tc_nfc_put_leaf_mark(&c->nfc, cp))
            return;
        tc_nfc_put(&c->nfc, cp);
        return;
    }
    if (tc_is_plain_starter(cp))
        tc_put_plain(c, cp);
    else
        tc_nfc_put(&c->nfc, cp);
}

static inline void tc_ctx_feed(tc_ctx *c, const uint8_t *p, size_t n) {
    size_t i = 0;
    while (i < n) {
        uint8_t b = p[i];

        if (c->dec.need == 0 && b < 0x80) {
            if (b == 0x7F || (b < 0x20 && b != 0x09 && b != 0x0A
                              && b != 0x0D)) {
                i++;                           /* filtered control */
                continue;
            }
            size_t j = i + 1;
            while (j < n && p[j] >= 0x20 && p[j] != 0x7F && p[j] < 0x80)
                j++;
            size_t run = j - i;
            tc_nfc *nf = &c->nfc;
            if (tc_nfc_segment_open(nf) || tc_nfc_has_hangul(nf)) {
                for (size_t k = 0; k < run; k++)
                    tc_nfc_put(nf, p[i + k]);
            } else {
                /* ASCII never composes as a second component, so a plain ASCII
                 * run cannot fuse with the prior starter; copy straight out. */
                if (tc_buf_reserve(&c->out, run)) {
                    memcpy(c->out.p + c->out.n, p + i, run);
                    c->out.n += run;
                }
                /* Only a printable ASCII char may be the look-behind starter;
                 * tab/LF/CR are controls and can never start a composition. */
                uint8_t last = p[j - 1];
                if (last >= 0x20)
                    tc_nfc_set_last_starter(nf, last);
                else
                    tc_nfc_clear_starter(nf);
            }
            i = j;
            continue;
        }

        uint32_t cp;

        /* Fast path: a lead byte in accept state with a complete, well-formed
         * multibyte sequence is decoded whole without the per-byte state
         * machine. Truncated or ill-formed input falls through to byte-wise
         * tc_utf8_push, which implements maximal-subpart replacement. */
        if (c->dec.need == 0 && b >= 0xC2 && b < 0xF5) {
            int fl = tc_utf8_fast(p + i, n - i, &cp);
            if (fl > 0) {
                if (tc_keep_cp(cp))
                    tc_dispatch(c, cp);
                i += (size_t)fl;
                continue;
            }
        }

        int r = tc_utf8_push(&c->dec, b, &cp);
        if (r == 0) {
            i++;
            continue;
        }
        if (r == 2) {
            /* ill-formed prefix -> U+FFFD, re-feed this byte as a fresh lead */
            if (tc_keep_cp(cp))
                tc_nfc_put(&c->nfc, cp);
            continue;
        }
        if (tc_keep_cp(cp))
            tc_dispatch(c, cp);
        i++;
    }
}

static inline void tc_ctx_finish(tc_ctx *c) {
    uint32_t cp;
    if (tc_utf8_flush(&c->dec, &cp)) {
        if (tc_keep_cp(cp))
            tc_nfc_put(&c->nfc, cp);
    }
    tc_nfc_flush(&c->nfc);
}

#endif
