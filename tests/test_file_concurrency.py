"""File-entry atomicity, crash safety, determinism, and long-run stability.

Run under the venv. Uses only public API plus reference semantics.
"""
import os
import random
import sys
import tempfile
import threading

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "src"))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import textclean  # noqa: E402
from reference import clean as ref_clean  # noqa: E402

rnd = random.Random(99)


def test_file_atomicity_and_determinism():
    d = tempfile.mkdtemp()
    inp = os.path.join(d, "in.bin")
    payload = ("网页正文 cafe\u0000 ​ é 测试 " * 5000).encode()
    payload += bytes(rnd.randrange(256) for _ in range(20000))
    with open(inp, "wb") as f:
        f.write(payload)
    expected = ref_clean(payload)

    outputs = {}
    for w in (1, 2, 3, 7, 16):
        out = os.path.join(d, f"o{w}.bin")
        textclean.clean_file(inp, out, workers=w)
        with open(out, "rb") as f:
            outputs[w] = f.read()
        # no temp file left behind
        assert not any("tctmp" in n for n in os.listdir(d)), w
    assert all(v == expected for v in outputs.values())
    # repeated runs are byte-identical
    out = os.path.join(d, "rep.bin")
    textclean.clean_file(inp, out)
    with open(out, "rb") as f:
        first = f.read()
    for _ in range(3):
        textclean.clean_file(inp, out)
        with open(out, "rb") as f:
            assert f.read() == first
    print("ok file atomicity/determinism (workers 1..16 identical)")


def test_crash_leaves_no_partial_output():
    """Simulate crash-before-rename: a stale temp file must never appear at
    the output path, and a rerun must produce the correct complete file."""
    d = tempfile.mkdtemp()
    inp = os.path.join(d, "in.bin")
    out = os.path.join(d, "out.bin")
    with open(inp, "wb") as f:
        f.write(b"abc" * 100000)
    # plant a stale temp file as if a previous process died mid-write
    stale = out + f".tctmp.{os.getpid()}"
    with open(stale, "wb") as f:
        f.write(b"partial garbage")
    assert not os.path.exists(out)
    textclean.clean_file(inp, out)
    assert os.path.exists(out)
    with open(out, "rb") as f:
        assert f.read() == ref_clean(b"abc" * 100000)
    print("ok crash leaves either no output file or a correct one")


def test_long_run_memory_and_isolation():
    """One shared Cleaner hammered by many threads for a long time: results
    stay correct and RSS does not grow without bound."""
    def rss_mb():
        with open("/proc/self/status") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return int(line.split()[1]) / 1024.0
        return 0.0

    pool = [bytes(rnd.randrange(256) for _ in range(rnd.randrange(0, 400)))
            for _ in range(300)]
    expected = [ref_clean(x) for x in pool]
    cleaner = textclean.Cleaner(workers=4)
    errors = []

    def worker(seed):
        local = random.Random(seed)
        for _ in range(20000):
            i = local.randrange(len(pool))
            try:
                assert cleaner.clean(pool[i]) == expected[i]
            except AssertionError as e:
                errors.append(e)
                return

    base = rss_mb()
    ts = [threading.Thread(target=worker, args=(i,)) for i in range(8)]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    peak = rss_mb()
    assert not errors
    # a long run should not leak heavily: allow generous slack over baseline
    assert peak - base < 200, f"rss grew {peak-base:.1f} MB"
    print(f"ok long-run thread isolation, RSS {base:.0f}->{peak:.0f} MB")


def test_all_entries_agree_on_random():
    for _ in range(300):
        data = bytes(rnd.randrange(256) for _ in range(rnd.randrange(0, 300)))
        want = textclean.clean(data)
        # batch
        assert textclean.clean_batch([data], workers=1)[0] == want
        assert textclean.clean_batch([data], workers=4)[0] == want
        # chunked at every small split
        for step in (1, 2, 3):
            ch = textclean.Chunker()
            for i in range(0, len(data), step):
                ch.feed(data[i:i + step])
            assert ch.finish() == want
    print("ok all entries agree on random inputs")


if __name__ == "__main__":
    test_file_atomicity_and_determinism()
    test_crash_leaves_no_partial_output()
    test_all_entries_agree_on_random()
    test_long_run_memory_and_isolation()
    print("all file/concurrency tests passed")
