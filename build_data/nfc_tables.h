#ifndef TC_NFC_TABLES_H
#define TC_NFC_TABLES_H
#include <stdint.h>
#define TC_UNICODE_MAX 0x10FFFFu
#define TC_HANGUL_SBASE 44032
#define TC_HANGUL_LBASE 4352
#define TC_HANGUL_VBASE 4449
#define TC_HANGUL_TBASE 4519
#define TC_HANGUL_SCOUNT 11172
#define TC_HANGUL_NCOUNT 588
#define TC_COMP_CAP 2048u
#define TC_DECOMP_N 2061u

extern const uint8_t tc_ccc[TC_UNICODE_MAX + 1];
typedef struct { uint32_t cp; uint8_t len; uint32_t d[2]; } tc_decomp_t;
extern const tc_decomp_t tc_decomp[TC_DECOMP_N];

/* direct-indexed decomposition lookup: 0 means no canonical decomposition,
 * otherwise (value-1) is the index into tc_decomp[]. */
extern const uint32_t tc_decomp_idx[TC_UNICODE_MAX + 1];
/* bitmap: bit set iff the codepoint is a valid first component of some
 * primary composition pair. Lets the hot path skip hash lookups entirely. */
extern const uint8_t tc_comp_starter_bm[(TC_UNICODE_MAX >> 3) + 1];
static inline int tc_is_comp_starter(uint32_t cp) {
    return (tc_comp_starter_bm[cp >> 3] >> (cp & 7)) & 1;
}
/* bitmap of plain starters (ccc==0, no canonical decomp, not Hangul): the
 * codepoints the hot path emits immediately with no other table access. */
extern const uint8_t tc_plain_starter_bm[(TC_UNICODE_MAX >> 3) + 1];
static inline int tc_is_plain_starter_bm(uint32_t cp) {
    return (tc_plain_starter_bm[cp >> 3] >> (cp & 7)) & 1;
}
/* open-addressing hash; key 0 means empty (no real key is 0) */
typedef struct { uint64_t key; uint32_t cp; uint32_t pad; } tc_comp_t;
extern const tc_comp_t tc_comp[TC_COMP_CAP];
uint32_t tc_compose_lookup(uint32_t a, uint32_t b);
#endif
