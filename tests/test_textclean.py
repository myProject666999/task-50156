"""Cross-checks against the CPython 3.12 pure-Python reference.

Run under the project venv (3.12). These complement the 26.7M-vector C suite
by exercising the Python-facing entries and the concurrency/IO guarantees.
"""
import os
import random
import sys
import threading

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "src"))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
sys.path.insert(0, os.path.dirname(__file__))

import textclean  # noqa: E402
from reference import clean as ref_clean  # noqa: E402

rnd = random.Random(7)


def rand_bytes(k):
    return bytes(rnd.randrange(256) for _ in range(k))


def test_matches_reference_random():
    for n in list(range(0, 40)) + [100, 1000, 50000]:
        for _ in range(30):
            data = rand_bytes(n)
            assert textclean.clean(data) == ref_clean(data), n


def test_input_types_and_immutability():
    data = b"caf\xc3\xa9\x00\xe2\x80\x8b" + rand_bytes(50)
    want = ref_clean(data)
    assert textclean.clean(data) == want
    ba = bytearray(data)
    before = bytes(ba)
    assert textclean.clean(ba) == want
    assert bytes(ba) == before                      # bytearray untouched
    assert textclean.clean(memoryview(data)) == want
    assert textclean.clean(memoryview(ba)) == want
    # non-contiguous memoryviews
    assert textclean.clean(memoryview(b"abcdefgh")[::2]) == \
        ref_clean(b"aceg")
    big = bytearray(rand_bytes(1000))
    assert textclean.clean(memoryview(big)[::3]) == \
        ref_clean(bytes(memoryview(big)[::3]))


def test_batch_equals_single():
    items = [rand_bytes(rnd.randrange(0, 200)) for _ in range(500)]
    for w in (1, 2, 4, 8):
        got = textclean.clean_batch(items, workers=w)
        assert got == [textclean.clean(x) for x in items]
        assert got == [ref_clean(x) for x in items]


def test_chunker_arbitrary_splits():
    data = rand_bytes(20000)
    want = textclean.clean(data)
    for step in (1, 2, 3, 5, 7, 13, 64, 1000):
        ch = textclean.Chunker()
        for i in range(0, len(data), step):
            ch.feed(data[i:i + step])
        assert ch.finish() == want, step
    # mixed chunk types incl. bytearray and memoryview
    ch = textclean.Chunker()
    for i in range(0, len(data), 37):
        piece = data[i:i + 37]
        ch.feed(memoryview(bytearray(piece)))
    assert ch.finish() == want
    # reusable after finish
    ch.feed(b"abc"); assert ch.finish() == b"abc"


def test_named_adversarial_cases():
    cases = [
        b"\xf0\x9f", b"\xe2\x82", b"\xed\xa0\x80", b"\xc0\xaf",
        b"\x00", b"\x00" * 100,
        b"\xe2\x82\xff", b"\xf4\x90\x80\x80",
    ]
    for c in cases:
        assert textclean.clean(c) == ref_clean(c)
    # isolated combining mark and a million-mark storm on one base.
    # The pure-Python reference is far too slow at million scale, so the large
    # storm is checked for NFC well-formedness and stability, while a smaller
    # storm is compared byte-for-byte against the reference. Byte-exact
    # behaviour of the C engine at scale is covered by the 26.7M-vector C suite.
    import unicodedata
    small_storm = ("e" + "".join(chr(0x300 + (i % 7)) for i in range(5000))).encode()
    assert textclean.clean(small_storm) == ref_clean(small_storm)
    storm = ("e" + "".join(chr(0x300 + (i % 7)) for i in range(1_000_000))).encode()
    out = textclean.clean(storm)
    assert unicodedata.is_normalized("NFC", out.decode("utf-8"))
    # deterministic across repeated calls and chunked feeding
    assert textclean.clean(storm) == out
    ch = textclean.Chunker()
    for i in range(0, len(storm), 4096):
        ch.feed(storm[i:i + 4096])
    assert ch.finish() == out
    # isolated marks
    iso = "".join(chr(c) for c in range(0x300, 0x370)).encode()
    assert textclean.clean(iso) == ref_clean(iso)


def test_hangul():
    samples = ["가", "각", "가", "ᄀ가", "각", "힣"]
    for s in samples:
        b = s.encode()
        assert textclean.clean(b) == ref_clean(b)
    rnd2 = random.Random(11)
    for _ in range(2000):
        k = rnd2.randrange(1, 10)
        s = "".join(chr(rnd2.choice(
            list(range(0x1100, 0x11A8)) + list(range(0xAC00, 0xD7A4))))
            for _ in range(k))
        b = s.encode()
        assert textclean.clean(b) == ref_clean(b)


def test_output_well_formed_and_nfc():
    import unicodedata
    for _ in range(200):
        out = textclean.clean(rand_bytes(rnd.randrange(0, 500)))
        s = out.decode("utf-8")                 # must be legal
        assert unicodedata.is_normalized("NFC", s)
        for ch in s:
            cp = ord(ch)
            if cp in (0x200B, 0x200C, 0x200D, 0xFEFF):
                raise AssertionError("zw/bom present")
            if cp < 0x20 and cp not in (9, 10, 13):
                raise AssertionError("control present")
            if 0x7F <= cp < 0xA0:
                raise AssertionError("control present")


def test_thread_safety():
    items = [rand_bytes(rnd.randrange(0, 300)) for _ in range(200)]
    expected = [ref_clean(x) for x in items]
    cleaner = textclean.Cleaner(workers=4)
    errors = []

    def worker(seed):
        local = random.Random(seed)
        try:
            for _ in range(300):
                x = items[local.randrange(len(items))]
                assert cleaner.clean(x) == ref_clean(x)
        except AssertionError as e:
            errors.append(e)

    ts = [threading.Thread(target=worker, args=(i,)) for i in range(8)]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    assert not errors
    # concurrent batches sharing one object
    barrier = threading.Barrier(4)

    def batch_worker():
        barrier.wait()
        got = cleaner.clean_batch(items)
        assert got == expected

    ts = [threading.Thread(target=batch_worker) for _ in range(4)]
    for t in ts:
        t.start()
    for t in ts:
        t.join()


def test_repeatability():
    data = rand_bytes(10000)
    first = textclean.clean(data)
    for _ in range(50):
        assert textclean.clean(data) == first


if __name__ == "__main__":
    fns = [v for k, v in sorted(globals().items()) if k.startswith("test_")]
    for fn in fns:
        fn()
        print("ok", fn.__name__)
    print(f"{len(fns)} test groups passed")
