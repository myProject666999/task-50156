#ifndef TC_UTF8_H
#define TC_UTF8_H
#include <stddef.h>
#include <stdint.h>

/* Incremental UTF-8 decoder with WHATWG "maximal subpart" replacement,
 * matching CPython 3.12's built-in decode("utf-8", errors="replace").
 *
 * Usage: zero-init a tc_utf8_dec; feed bytes one at a time with
 * tc_utf8_push(); whenever it returns 1, *out holds a decoded codepoint
 * (U+FFFD for an ill-formed subpart). At stream end call tc_utf8_flush();
 * a return of 1 emits a final U+FFFD for a truncated sequence.
 */
typedef struct {
    uint32_t cp;      /* accumulated codepoint */
    int      need;    /* continuation bytes still expected; 0 = accept state */
    uint8_t  lo;      /* accepted range for the NEXT continuation byte */
    uint8_t  hi;
} tc_utf8_dec;

static inline void tc_utf8_reset(tc_utf8_dec *d) {
    d->cp = 0; d->need = 0; d->lo = 0x80; d->hi = 0xBF;
}

/* Internal: handle one byte in accept state; returns 1 and sets *out when a
 * codepoint (or U+FFFD) is emitted, 0 when a multibyte sequence starts. */
static inline int tc_utf8_lead(tc_utf8_dec *d, uint8_t b, uint32_t *out) {
    /* Starting a fresh sequence: any lo/hi range left by a previous lead's
     * first-continuation restriction must not leak into this one. */
    d->lo = 0x80; d->hi = 0xBF;
    if (b < 0x80) {                       /* ASCII */
        *out = b;
        return 1;
    }
    if (b < 0xC2) {                       /* 0x80..0xBF stray continuation;
                                             0xC0/0xC1 overlong lead */
        *out = 0xFFFDu;
        return 1;
    }
    if (b < 0xE0) {                       /* 2-byte */
        d->need = 1;
        d->cp = b & 0x1Fu;
        d->lo = 0x80; d->hi = 0xBF;
        return 0;
    }
    if (b < 0xF0) {                       /* 3-byte */
        d->need = 2;
        d->cp = b & 0x0Fu;
        if (b == 0xE0) { d->lo = 0xA0; d->hi = 0xBF; }
        else if (b == 0xED) { d->lo = 0x80; d->hi = 0x9F; }
        else { d->lo = 0x80; d->hi = 0xBF; }
        return 0;
    }
    if (b < 0xF5) {                       /* 4-byte */
        d->need = 3;
        d->cp = b & 0x07u;
        if (b == 0xF0) { d->lo = 0x90; d->hi = 0xBF; }
        else if (b == 0xF4) { d->lo = 0x80; d->hi = 0x8F; }
        else { d->lo = 0x80; d->hi = 0xBF; }
        return 0;
    }
    *out = 0xFFFDu;                       /* 0xF5..0xFF always invalid */
    return 1;
}

static inline int tc_utf8_push(tc_utf8_dec *d, uint8_t b, uint32_t *out) {
    if (d->need == 0)
        return tc_utf8_lead(d, b, out);

    if (b >= d->lo && b <= d->hi) {
        /* d->cp holds only payload bits: the lead was masked to its size's
         * payload width in tc_utf8_lead, so a plain 6-bit shift-OR accumulates
         * without flag-bit contamination. */
        d->cp = (d->cp << 6) | (b & 0x3Fu);
        d->lo = 0x80; d->hi = 0xBF;       /* restrictions apply only to the
                                             first continuation byte */
        if (--d->need != 0)
            return 0;
        *out = d->cp;
        tc_utf8_reset(d);
        return 1;
    }
    /* Ill-formed subpart: one U+FFFD for the consumed lead/continuation
     * prefix, then reprocess this byte as a fresh lead (maximal subpart). */
    *out = 0xFFFDu;
    tc_utf8_reset(d);
    return 2;                            /* caller must re-feed b */
}

static inline int tc_utf8_flush(tc_utf8_dec *d, uint32_t *out) {
    if (d->need == 0)
        return 0;
    *out = 0xFFFDu;
    tc_utf8_reset(d);
    return 1;
}

/* Validate and decode a complete sequence starting at s[0], with at least
 * avail bytes available. Returns the sequence length (2..4) and the codepoint
 * in *out when the whole sequence is present AND well-formed (including the
 * E0/ED/F0/F4 range rules). Returns 0 when the sequence is truncated (avail
 * shorter than its length) OR ill-formed; either way the caller falls back to
 * the byte-wise maximal-subpart decoder, which handles both correctly. Only
 * invoked on a lead byte in accept state. */
static inline int tc_utf8_fast(const uint8_t *s, size_t avail,
                               uint32_t *out) {
    uint8_t b0 = s[0];
    if (b0 < 0xE0) {                              /* 2-byte */
        if (avail < 2 || b0 < 0xC2)
            return 0;
        uint8_t b1 = s[1];
        if ((b1 & 0xC0) != 0x80)
            return 0;
        *out = ((uint32_t)(b0 & 0x1F) << 6) | (b1 & 0x3F);
        return 2;
    }
    if (b0 < 0xF0) {                              /* 3-byte */
        if (avail < 3)
            return 0;
        uint8_t b1 = s[1], b2 = s[2];
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80)
            return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x0F) << 12)
                    | ((uint32_t)(b1 & 0x3F) << 6) | (b2 & 0x3F);
        if (b0 == 0xE0 && b1 < 0xA0)
            return 0;                            /* overlong */
        if (b0 == 0xED && b1 > 0x9F)
            return 0;                            /* surrogate */
        *out = cp;
        return 3;
    }
    if (b0 < 0xF5) {                              /* 4-byte */
        if (avail < 4)
            return 0;
        uint8_t b1 = s[1], b2 = s[2], b3 = s[3];
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80
                || (b3 & 0xC0) != 0x80)
            return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x07) << 18)
                    | ((uint32_t)(b1 & 0x3F) << 12)
                    | ((uint32_t)(b2 & 0x3F) << 6) | (b3 & 0x3F);
        if (b0 == 0xF0 && b1 < 0x90)
            return 0;                            /* overlong */
        if (b0 == 0xF4 && b1 > 0x8F)
            return 0;                            /* > U+10FFFF */
        *out = cp;
        return 4;
    }
    return 0;                                     /* 0xF5..0xFF invalid */
}

/* Number of UTF-8 bytes needed to encode a codepoint (1..4). */
static inline int tc_utf8_len(uint32_t cp) {
    if (cp < 0x80) return 1;
    if (cp < 0x800) return 2;
    if (cp < 0x10000) return 3;
    return 4;
}

/* Append one codepoint as UTF-8; returns number of bytes written (1..4). */
static inline int tc_utf8_encode(uint32_t cp, uint8_t *out) {
    if (cp < 0x80) {
        out[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (uint8_t)(0xC0 | (cp >> 6));
        out[1] = (uint8_t)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (uint8_t)(0xE0 | (cp >> 12));
        out[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (uint8_t)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (uint8_t)(0xF0 | (cp >> 18));
    out[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (uint8_t)(0x80 | (cp & 0x3F));
    return 4;
}

#endif
