"""Generate byte-for-byte test vectors from the CPython 3.12 reference.

Output (tests/vectors.txt) lines:
    TC_CLEAN <input bytes hex> <expected output bytes hex>

Run with 3.12. Deterministic (fixed RNG seeds).
"""
import os
import random
import sys

sys.path.insert(0, os.path.dirname(__file__))
from reference import clean  # noqa: E402

OUT = os.path.join(os.path.dirname(__file__), "..", "tests", "vectors.txt")

# Structured / adversarial raw byte inputs (the task's named cases live here).
STRUCTURED = [
    b"",
    b"\x00",
    b"\x00\x00\x00",
    b"abc\x00def",
    b"\t\n\r",
    bytes(range(0x20)),
    bytes(range(0x7f, 0xa0)),
    b"\xef\xbb\xbf",                       # BOM
    b"a\xef\xbb\xbfb",
    b"\xe2\x80\x8b\xe2\x80\x8c\xe2\x80\x8d",  # ZWSP ZWNJ ZWJ
    # truncated multibyte at every position
    b"\xe2", b"\xe2\x82", b"\xf0", b"\xf0\x9f", b"\xf0\x9f\x92",
    b"\xc2", b"\xdf",
    # invalid leads / continuations
    b"\x80", b"\xbf", b"\xff", b"\xfe",
    b"\xc0\xaf", b"\xc1\xbf",             # overlong 2-byte
    b"\xe0\x80\xaf",                      # overlong 3-byte
    b"\xf0\x80\x80\xaf",                  # overlong 4-byte
    b"\xed\xa0\x80", b"\xed\xbf\xbf",     # surrogate encodings
    b"\xf4\x90\x80\x80",                  # > U+10FFFF
    b"\xf5\x80\x80\x80",
    # broken sequence then valid then broken
    b"\xe2\x82\xff\x41\xe2\x82\xac",
    b"\xf0\x9f\x92\xa9\xff\xf0\x9f",
    b"x\xc2\xc2y",
    b"\xe0\x9f\xbf", b"\xe0\xa0\x80",
    b"\xed\x9f\xbf", b"\xee\x80\x80",
    b"\xf0\x8f\xbf\xbf", b"\xf4\x8f\xbf\xbf",
    # lone continuation runs
    b"\x80\x80\x80",
    b"\x41\x80\x80\x42",
    # every valid ASCII around a replacement
    b"\xff" * 7,
    # NUL inside multibyte boundary area
    b"\xe2\x00\x82",
]


def interesting_codepoints():
    """Codepoints that stress filtering, decomposition, ordering, Hangul."""
    cps = set()
    # boundary planes
    for cp in list(range(0x110)) + list(range(0x2000, 0x2030)) + \
              list(range(0x2060, 0x2070)) + list(range(0xFEFF, 0xFF00)):
        cps.add(cp)
    # everything with a canonical decomposition or nonzero ccc
    import unicodedata as u
    for cp in range(0x110000):
        ch = chr(cp)
        d = u.decomposition(ch)
        if d and not d.startswith("<"):
            cps.add(cp)
            for part in d.split():
                cps.add(int(part, 16))
        if u.combining(ch):
            cps.add(cp)
    # Hangul: jamos, boundary syllables, random syllables
    cps.update(range(0x1100, 0x11A8 + 28))
    cps.update([0xAC00, 0xAC01, 0xAC1C, 0xD7A3, 0xB098, 0xAF2D])
    rnd = random.Random(42)
    for _ in range(400):
        cps.add(rnd.randrange(0xAC00, 0xD7A4))
    # BMP/SMP random sample and the private-use / surrogate edges
    cps.update([0x7F, 0x9F, 0xA0, 0xD7FF, 0xE000, 0xF8FF, 0xFFFF,
                0x10000, 0x1F600, 0x10FFFF, 0x3400, 0x9FFF, 0x3042])
    return sorted(c for c in cps if c <= 0x10FFFF)


def main():
    rnd = random.Random(1234)
    vectors = []
    seen = set()

    def add(data: bytes):
        if data not in seen:
            seen.add(data)
            vectors.append(data)

    for s in STRUCTURED:
        add(s)

    interesting = interesting_codepoints()
    print(f"interesting codepoints: {len(interesting)}")

    # every interesting codepoint as a single-character input
    for cp in interesting:
        add(chr(cp).encode("utf-8"))
    # every codepoint 0..0x10FFFF single char (exhaustive; surrogates are
    # unreachable through valid UTF-8 and only arrive via malformed bytes)
    for cp in range(0x110000):
        if 0xD800 <= cp <= 0xDFFF:
            continue
        add(chr(cp).encode("utf-8"))

    # exhaustive pairs within a compact "core" set: one representative per
    # ccc class, all composition-pair members, plus boundary codepoints.
    # Full-range coverage comes from the random pairs below.
    import unicodedata as u
    core = set()
    by_ccc = {}
    for cp in interesting:
        core.add(cp)
    for cp in range(0x110000):
        c = u.combining(chr(cp))
        if c and c not in by_ccc:
            by_ccc[c] = cp
    core.update(by_ccc.values())
    # include both sides of every composition pair (from decomposition data)
    for cp in range(0x110000):
        d = u.decomposition(chr(cp))
        if d and not d.startswith("<") and len(d.split()) == 2:
            a, b = (int(x, 16) for x in d.split())
            if u.combining(chr(a)) == 0 and \
                    u.normalize("NFC", chr(a) + chr(b)) == chr(cp):
                core.add(a)
                core.add(b)
                core.add(cp)
    core = sorted(core)
    print(f"pairwise core size: {len(core)} -> {len(core)**2} pairs")
    for a in core:
        ca = chr(a)
        for b in core:
            add((ca + chr(b)).encode("utf-8"))

    # random pairs over the FULL codepoint space
    def rnd_cp():
        c = rnd.randrange(0x110000)
        if 0xD800 <= c <= 0xDFFF:
            c = 0xE000 + (c - 0xD800)
        return c

    for _ in range(200000):
        add((chr(rnd_cp()) + chr(rnd_cp())).encode("utf-8"))

    # random strings of valid codepoints of varied length
    for _ in range(40000):
        k = rnd.randrange(1, 40)
        add("".join(chr(rnd_cp()) for _ in range(k)).encode("utf-8"))

    # random raw byte strings (legal + illegal, any length)
    for _ in range(120000):
        k = rnd.randrange(0, 64)
        add(bytes(rnd.randrange(256) for _ in range(k)))

    # longer random byte blobs
    for _ in range(2000):
        add(bytes(rnd.randrange(256) for _ in range(rnd.randrange(64, 4000))))

    # combining-mark storms: millions-like stacking on one base (smaller here;
    # the dedicated stress test covers the million case)
    base = "e"
    marks = [chr(c) for c in core if u.combining(chr(c))]
    for k in (1, 2, 3, 10, 100, 500, 5000):
        add((base + "".join(rnd.choice(marks) for _ in range(k))).encode())
    add(("e" + "".join(chr(0x300 + (i % 7)) for i in range(20000))).encode())
    # isolated combining marks (no base)
    add("".join(rnd.choice(marks) for _ in range(50)).encode())

    # Hangul composition/decomposition specific
    add("가".encode())
    add("가".encode("utf-8").decode("utf-8").encode())  # precomposed
    add("ᄀ".encode() + "ᅡ".encode())                    # L + V jamos
    add("각".encode())                               # L V T
    add("각".encode())
    add(("가" + "ᆨ").encode())
    add(("ᄀ" + "ᄀ" + "ᅡ").encode())
    for _ in range(5000):
        k = rnd.randrange(1, 8)
        seq = []
        for _ in range(k):
            seq.append(chr(rnd.choice(list(range(0x1100, 0x11A8)) +
                                      list(range(0xAC00, 0xD7A4)))))
        add("".join(seq).encode())

    # mixed web-like text
    add(("<p>中文 — test ​ and&nbsp;\U0001F600 é</p>\x00").encode())
    add(("naïve café résumé " * 50).encode())

    with open(OUT, "w", encoding="utf-8") as f:
        f.write("# generated by gen_vectors.py under CPython 3.12\n")
        for data in vectors:
            f.write("TC_CLEAN %s %s\n" %
                    (data.hex(), clean(data).hex()))
    print(f"wrote {len(vectors)} vectors to {OUT}")


if __name__ == "__main__":
    main()
