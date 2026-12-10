"""Generate NFC data tables from the reference interpreter's unicodedata (15.0.0).

Run with CPython 3.12:
    uv run --python 3.12 -- python tools/gen_tables.py

Emits build_data/nfc_tables.c and build_data/nfc_tables.h consumed by the
C extension. Everything is derived from the reference runtime itself, so the
C engine's NFC matches CPython 3.12's unicodedata.normalize("NFC", ...).
"""
import unicodedata as u

MAXCP = 0x10FFFF
HANGUL_SBASE = 0xAC00
HANGUL_LBASE = 0x1100
HANGUL_VBASE = 0x1161
HANGUL_TBASE = 0x11A7
HANGUL_SCOUNT = 11172
HANGUL_NCOUNT = 588


def main():
    # ---- canonical decomposition entries (no <compat> tags) ----
    decomp = []  # (cp, (d0, d1?))
    for cp in range(MAXCP + 1):
        d = u.decomposition(chr(cp))
        if d and not d.startswith("<"):
            parts = tuple(int(x, 16) for x in d.split())
            decomp.append((cp, parts))
    decomp.sort()

    # ---- composition pairs, validated against the reference NFC itself ----
    # A pair (a, b) -> cp is a real NFC composition iff normalize(a+b) == cp.
    # This automatically applies Full_Composition_Exclusion / singletons.
    comp = []
    for cp, parts in decomp:
        if len(parts) == 2 and u.combining(chr(parts[0])) == 0:
            a, b = parts
            if u.normalize("NFC", chr(a) + chr(b)) == chr(cp):
                comp.append((a, b, cp))
    comp.sort()

    # sanity: distinct (a,b) keys
    keys = [(a, b) for a, b, _ in comp]
    assert len(keys) == len(set(keys)), "duplicate composition keys"

    # ---- CCC flat table (uint8; max observed 240) ----
    ccc = bytes(u.combining(chr(cp)) for cp in range(MAXCP + 1))
    assert max(ccc) <= 255

    # ---- quick decomposition membership (sorted cps for binary search) ----
    decomp_cps = [cp for cp, _ in decomp]
    decomp_index = {cp: i for i, (cp, _) in enumerate(decomp)}

    # codepoints that can appear as the FIRST component of a composition
    comp_starters = set(a for a, b, _ in comp)

    # ---- direct-indexed decomposition index: int32 per codepoint, 0 = none ----
    didx = [0] * (MAXCP + 1)
    for cp, i in decomp_index.items():
        didx[cp] = i + 1          # +1 so 0 means "no decomposition"
    didx_bytes = b"".join(v.to_bytes(4, "little") for v in didx)

    # ---- bitmap of valid composition starters (1 bit per codepoint) ----
    bitmap = bytearray((MAXCP // 8) + 1)
    for a in comp_starters:
        bitmap[a >> 3] |= 1 << (a & 7)

    # ---- bitmap of "plain starters": ccc==0, no canonical decomposition,
    # and outside the Hangul syllable/jamo ranges. This is the single compact
    # property the hot path tests, avoiding random accesses into the 1 MB ccc
    # and 4.5 MB decomposition-index tables for ordinary text. ----
    def is_jamo_char(cp):
        return (0x1100 <= cp < 0x1113) or (0x1161 <= cp < 0x1176) \
            or (0x11A8 <= cp < 0x11C3)

    plain_bm = bytearray((MAXCP // 8) + 1)
    for cp in range(MAXCP + 1):
        if (ccc[cp] == 0 and didx[cp] == 0
                and not (HANGUL_SBASE <= cp < HANGUL_SBASE + HANGUL_SCOUNT)
                and not is_jamo_char(cp)):
            plain_bm[cp >> 3] |= 1 << (cp & 7)

    # Ranges hard-coded as guaranteed-plain short-circuits in nfc.h must be
    # 100% plain; assert here so a Unicode upgrade cannot silently break them.
    PLAIN_RANGES = [
        (0x3400, 0x4DBF), (0x4E00, 0x9FFF),
        (0x20000, 0x2A6DF), (0x1F300, 0x1F6FF),
    ]
    for lo, hi in PLAIN_RANGES:
        for cp in range(lo, hi + 1):
            assert (plain_bm[cp >> 3] >> (cp & 7)) & 1, \
                f"hard-coded plain range broken at U+{cp:04X}"

    # size the composition hash table: power of two, load factor < 0.7
    n = len(comp)
    cap = 8
    while cap < n * 10 // 7:
        cap <<= 1

    with open("build_data/nfc_tables.h", "w", encoding="utf-8") as f:
        f.write(f"""#ifndef TC_NFC_TABLES_H
#define TC_NFC_TABLES_H
#include <stdint.h>
#define TC_UNICODE_MAX 0x10FFFFu
#define TC_HANGUL_SBASE {HANGUL_SBASE}
#define TC_HANGUL_LBASE {HANGUL_LBASE}
#define TC_HANGUL_VBASE {HANGUL_VBASE}
#define TC_HANGUL_TBASE {HANGUL_TBASE}
#define TC_HANGUL_SCOUNT {HANGUL_SCOUNT}
#define TC_HANGUL_NCOUNT {HANGUL_NCOUNT}
#define TC_COMP_CAP {cap}u
#define TC_DECOMP_N {len(decomp)}u

extern const uint8_t tc_ccc[TC_UNICODE_MAX + 1];
typedef struct {{ uint32_t cp; uint8_t len; uint32_t d[2]; }} tc_decomp_t;
extern const tc_decomp_t tc_decomp[TC_DECOMP_N];

/* direct-indexed decomposition lookup: 0 means no canonical decomposition,
 * otherwise (value-1) is the index into tc_decomp[]. */
extern const uint32_t tc_decomp_idx[TC_UNICODE_MAX + 1];
/* bitmap: bit set iff the codepoint is a valid first component of some
 * primary composition pair. Lets the hot path skip hash lookups entirely. */
extern const uint8_t tc_comp_starter_bm[(TC_UNICODE_MAX >> 3) + 1];
static inline int tc_is_comp_starter(uint32_t cp) {{
    return (tc_comp_starter_bm[cp >> 3] >> (cp & 7)) & 1;
}}
/* bitmap of plain starters (ccc==0, no canonical decomp, not Hangul): the
 * codepoints the hot path emits immediately with no other table access. */
extern const uint8_t tc_plain_starter_bm[(TC_UNICODE_MAX >> 3) + 1];
static inline int tc_is_plain_starter_bm(uint32_t cp) {{
    return (tc_plain_starter_bm[cp >> 3] >> (cp & 7)) & 1;
}}
/* open-addressing hash; key 0 means empty (no real key is 0) */
typedef struct {{ uint64_t key; uint32_t cp; uint32_t pad; }} tc_comp_t;
extern const tc_comp_t tc_comp[TC_COMP_CAP];
uint32_t tc_compose_lookup(uint32_t a, uint32_t b);
#endif
""")

    with open("build_data/nfc_tables.c", "w", encoding="utf-8") as f:
        f.write('/* Generated by tools/gen_tables.py from CPython 3.12 '
                f'unicodedata {u.unidata_version}. Do not edit. */\n')
        f.write('#include "nfc_tables.h"\n\n')
        f.write("const uint8_t tc_ccc[TC_UNICODE_MAX + 1] = {\n")
        for i in range(0, len(ccc), 32):
            f.write(",".join(str(v) for v in ccc[i:i + 32]) + ",\n")
        f.write("};\n\n")

        f.write("const uint32_t tc_decomp_idx[TC_UNICODE_MAX + 1] = {\n")
        for i in range(0, len(didx), 16):
            f.write(",".join(str(v) for v in didx[i:i + 16]) + ",\n")
        f.write("};\n\n")

        f.write("const uint8_t tc_comp_starter_bm[(TC_UNICODE_MAX >> 3) + 1]"
                " = {\n")
        for i in range(0, len(bitmap), 32):
            f.write(",".join(str(v) for v in bitmap[i:i + 32]) + ",\n")
        f.write("};\n\n")

        f.write("const uint8_t tc_plain_starter_bm[(TC_UNICODE_MAX >> 3) + 1]"
                " = {\n")
        for i in range(0, len(plain_bm), 32):
            f.write(",".join(str(v) for v in plain_bm[i:i + 32]) + ",\n")
        f.write("};\n\n")

        f.write("const tc_decomp_t tc_decomp[TC_DECOMP_N] = {\n")
        for cp, parts in decomp:
            d = list(parts) + [0, 0]
            f.write(f"{{0x{cp:X},{len(parts)},"
                    f"{{0x{d[0]:X},0x{d[1]:X}}}}},\n")
        f.write("};\n\n")

        # place pairs into the open-addressing table with a deterministic
        # hash. All arithmetic is masked to 64 bits so it matches the C
        # uint64_t implementation exactly (Python ints do not overflow).
        MASK64 = (1 << 64) - 1

        def h(key):
            x = (key + 0x9E3779B97F4A7C15) & MASK64
            x = ((x ^ (x >> 30)) * 0xBF58476D1CE4E5B9) & MASK64
            x = ((x ^ (x >> 27)) * 0x94D049BB133111EB) & MASK64
            return (x ^ (x >> 31)) & (cap - 1)

        slots = [None] * cap
        for a, b, cp in comp:
            key = (a << 21) | b
            j = h(key)
            while slots[j] is not None:
                j = (j + 1) & (cap - 1)
            slots[j] = (key, cp)
        f.write("const tc_comp_t tc_comp[TC_COMP_CAP] = {\n")
        for s in slots:
            if s is None:
                f.write("{0,0,0},\n")
            else:
                f.write(f"{{0x{s[0]:X}ULL,0x{s[1]:X},0}},\n")
        f.write("};\n\n")

        f.write("""
static uint64_t tc_hash64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

uint32_t tc_compose_lookup(uint32_t a, uint32_t b) {
    uint64_t key = ((uint64_t)a << 21) | (uint64_t)b;
    uint32_t mask = TC_COMP_CAP - 1u;
    uint32_t j = (uint32_t)tc_hash64(key) & mask;
    for (;;) {
        const tc_comp_t *s = &tc_comp[j];
        if (s->key == 0) return 0;
        if (s->key == key) return s->cp;
        j = (j + 1u) & mask;
    }
}
""")

    print(f"decomp entries: {len(decomp)}")
    print(f"composition pairs: {len(comp)}, table cap: {cap} "
          f"(load {n / cap:.2f})")
    print(f"ccc table bytes: {len(ccc)}")


if __name__ == "__main__":
    main()
