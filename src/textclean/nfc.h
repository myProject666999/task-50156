#ifndef TC_NFC_H
#define TC_NFC_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "buf.h"
#include "utf8.h"
#include "nfc_tables.h"

/* Filtering rule shared by all entries.
 * Keeps tab (0x09), LF (0x0A), CR (0x0D); drops every other Cc control,
 * U+200B/U+200C/U+200D and U+FEFF. */
static inline int tc_keep_cp(uint32_t cp) {
    if (cp < 0x20)
        return cp == 0x09 || cp == 0x0A || cp == 0x0D;
    if (cp < 0x7F)
        return 1;
    if (cp < 0xA0)
        return 0;                            /* 0x7F..0x9F: all Cc */
    if (cp == 0x200B || cp == 0x200C || cp == 0x200D || cp == 0xFEFF)
        return 0;
    return 1;
}

/* Streaming NFC writer.
 *
 * Feed filtered codepoints with tc_nfc_put(); call tc_nfc_flush() at stream
 * end. Fully resumable across arbitrary chunk boundaries (including splits
 * inside a multibyte character or a combining run) because every piece of
 * pending state lives in this struct. Emits UTF-8 into an append buffer via
 * the caller-supplied write callback.
 */
typedef struct {
    /* Mark segment: used ONLY while combining marks are accumulating.
     * run[0] is its starter (when run_started), run[1..] the ordered marks. */
    uint32_t *run;
    size_t    run_n;
    size_t    run_cap;
    int       have_run;        /* a mark segment is open */
    int       run_started;     /* run[0] holds a (pre-emitted) starter */
    size_t    seg_out_pos;     /* buffer position to rewind to on close */
    /* Persistent scratch for canonical ordering/composition, grown on demand
     * and reused across segments so the combining-mark hot path never
     * allocates per segment. */
    uint32_t *scratch;
    size_t    scratch_cap;
    uint32_t *comp;
    size_t    comp_cap;
    /* Look-behind: the most recently emitted plain starter, for fusing an
     * adjacent starter+starter composition pair. Metadata only; its bytes are
     * already in the output buffer. last_is_cs caches whether last_s is a
     * composition starter so the hot path never probes that bitmap per char. */
    int       have_s;
    uint32_t  last_s;
    int       last_is_cs;
    /* Hangul state. Pending is either a lone L jamo or an LV syllable that a
     * following T jamo may attach to; it is always flushed before any non-jamo
     * input, so completed syllables never swallow later characters.
     * h_kind: 0 none, 1 = pending L, 2 = pending LV. */
    int       h_kind;
    uint32_t  h_pending;
    /* direct output sink (no function-pointer indirection on the hot path) */
    tc_buf   *out;
} tc_nfc;

/* Append one codepoint's UTF-8 encoding straight to the sink buffer. */
static inline void tc_nfc_emit(tc_nfc *n, uint32_t cp) {
    uint8_t b[4];
    int k = tc_utf8_encode(cp, b);
    if (tc_buf_reserve(n->out, (size_t)k)) {
        memcpy(n->out->p + n->out->n, b, (size_t)k);
        n->out->n += (size_t)k;
    }
}
static inline size_t tc_nfc_pos(const tc_nfc *n) {
    return n->out->n;
}
static inline void tc_nfc_setpos(tc_nfc *n, size_t pos) {
    if (pos <= n->out->n)
        n->out->n = pos;
}

/* Emit a run of codepoints back-to-back with a single capacity reservation
 * (worst case 4 bytes each), avoiding a per-codepoint reserve branch. */
static inline void tc_nfc_emit_many(tc_nfc *n, const uint32_t *cps,
                                    size_t count) {
    if (count == 0)
        return;
    if (tc_buf_reserve(n->out, count * 4)) {
        for (size_t i = 0; i < count; i++) {
            uint8_t b[4];
            int k = tc_utf8_encode(cps[i], b);
            memcpy(n->out->p + n->out->n, b, (size_t)k);
            n->out->n += (size_t)k;
        }
    }
}

void tc_nfc_init(tc_nfc *n, tc_buf *out);
void tc_nfc_free(tc_nfc *n);
void tc_nfc_put(tc_nfc *n, uint32_t cp);   /* general path */
void tc_nfc_flush(tc_nfc *n);
void tc_nfc_reset(tc_nfc *n);
int  tc_nfc_grow_run(tc_nfc *n, size_t need);

/* ---- inline state queries used by the hot path in clean.h ---- */
static inline int tc_nfc_segment_open(const tc_nfc *n) {
    return n->have_run;
}
static inline int tc_nfc_has_hangul(const tc_nfc *n) {
    return n->h_kind != 0;
}
static inline int tc_nfc_has_starter(const tc_nfc *n) {
    return n->have_s;
}
static inline uint32_t tc_nfc_last_starter(const tc_nfc *n) {
    return n->last_s;
}
static inline int tc_nfc_last_is_cs(const tc_nfc *n) {
    return n->last_is_cs;
}

/* Large blocks guaranteed to contain only plain starters (and therefore no
 * composition starters either); asserted at table-generation time. Range
 * compares keep the dominant CJK content entirely off the data-dependent
 * bitmap loads on the hot path. */
static inline int tc_is_in_plain_range(uint32_t cp) {
    return (cp >= 0x3400 && cp <= 0x4DBF) ||      /* CJK Ext A */
           (cp >= 0x4E00 && cp <= 0x9FFF) ||      /* CJK Unified */
           (cp >= 0x20000 && cp <= 0x2A6DF) ||    /* CJK Ext B */
           (cp >= 0x1F300 && cp <= 0x1F6FF);      /* emoji/pictographs */
}
static inline void tc_nfc_set_last_starter(tc_nfc *n, uint32_t cp) {
    n->last_s = cp;
    n->have_s = 1;
    /* the guaranteed-plain ranges contain no composition starter, so avoid
     * the bitmap load there entirely */
    n->last_is_cs = tc_is_in_plain_range(cp) ? 0 : tc_is_comp_starter(cp);
}
static inline void tc_nfc_clear_starter(tc_nfc *n) {
    n->have_s = 0;
    n->last_s = 0;
    n->last_is_cs = 0;
}
static inline int tc_is_hangul_syllable(uint32_t cp) {
    return cp >= TC_HANGUL_SBASE && cp < TC_HANGUL_SBASE + TC_HANGUL_SCOUNT;
}
static inline int tc_is_jamo_char(uint32_t cp) {
    return (cp >= 0x1100 && cp < 0x1113) ||   /* L choseong */
           (cp >= 0x1161 && cp < 0x1176) ||   /* V jungseong */
           (cp >= 0x11A8 && cp < 0x11C3);     /* T jongseong */
}
/* Ordinary ccc==0 codepoint with no canonical decomposition and outside
 * Hangul: the starter the hot path emits immediately. */
static inline int tc_is_plain_starter(uint32_t cp) {
    if (tc_is_in_plain_range(cp))
        return 1;
    return tc_is_plain_starter_bm(cp);
}

/* Inline fast append for a combining mark with NO canonical decomposition
 * (the common combining-storm case). Mirrors the general route_mark
 * bookkeeping but stays in the feed loop's translation unit, avoiding the
 * put->expand->find->route call chain per mark. Returns 0 so the caller falls
 * back to tc_nfc_put for Hangul, leading marks without a starter, or OOM. */
static inline int tc_nfc_put_leaf_mark(tc_nfc *n, uint32_t cp) {
    /* Hottest steady state: a mark segment is already open (a combining storm
     * keeps appending). have_run and h_kind are mutually exclusive — Hangul
     * processing always closes any segment first — so this single branch
     * handles the common case without any other state test. */
    if (n->have_run) {
        if (n->run_n + 1 > n->run_cap && !tc_nfc_grow_run(n, n->run_n + 1))
            return 0;
        n->run[n->run_n++] = cp;
        return 1;
    }
    if (n->h_kind)
        return 0;
    if (!n->have_s)
        return 0;                       /* leading mark: general path */
    if (!tc_nfc_grow_run(n, 1))
        return 0;
    n->have_run = 1;
    n->run_n = 0;
    n->run_started = 0;
    n->run[0] = n->last_s;
    n->run_n = 1;
    n->run_started = 1;
    n->seg_out_pos = n->out->n - (size_t)tc_utf8_len(n->last_s);
    tc_nfc_clear_starter(n);
    if (n->run_n + 1 > n->run_cap && !tc_nfc_grow_run(n, n->run_n + 1))
        return 0;
    n->run[n->run_n++] = cp;
    return 1;
}

#endif
