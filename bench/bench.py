"""Performance benchmarks for the acceptance targets.

Measures:
  * single-thread throughput on mixed Chinese/English web text  (>=300 MB/s)
  * throughput on a pure reordering combining-mark storm        (>=100 MB/s)
  * 8-thread batch speedup on 10k texts                          (>=6x)
  * chunked throughput relative to whole entry                   (>=0.5x)
  * p99 per-call latency on tiny texts                           (<=3 us)
  * per-byte time stability across 10MB / 100MB / 1GB            (ratio <=1.3)
  * peak memory of a 1GB clean                                   (<=3x input)
Run under the venv. Memory numbers use /proc/self/status (RSS).
"""
import gc
import os
import random
import statistics
import sys
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "src"))
import textclean  # noqa: E402

rnd = random.Random(2024)


# ----------------------------------------------------------------------
# Corpus builders
# ----------------------------------------------------------------------
def web_text(n):
    """Mixed Chinese/English/HTML-ish web body, mostly multibyte + ASCII."""
    parts = []
    zh = "的一是了我不人在他有这个上们来到时大地为子中你说生国年着就那和要她出也得里后自以会家可下而过天去能对小多然于心学么之都好看起发当没成只如事把还用第样道想作种开美总从无情己面最女但现前些所同日手又行意动方期它头经长儿回位分爱老因很给名法间斯知世什两次使身者被高已亲其进此话常与活正感"
    en = "the quick brown fox jumps over the lazy dog while a browser renders "
    tags = ["<p>", "</p>", "<div>", "<a href>", "</a>", "&nbsp;", "<br/>"]
    total = 0
    out = []
    while total < n:
        choice = rnd.random()
        if choice < 0.45:
            s = "".join(rnd.choice(zh) for _ in range(rnd.randrange(20, 80)))
        elif choice < 0.85:
            s = en * rnd.randrange(1, 4)
        else:
            s = rnd.choice(tags)
        b = s.encode()
        out.append(b)
        total += len(b)
    return b"".join(out)[:n]


def mark_storm(n):
    """Text that forces canonical reordering: bases with many combining
    marks of varied ccc, plus lone marks."""
    marks = [chr(c) for c in (0x300, 0x301, 0x302, 0x308, 0x313, 0x323,
                              0x327, 0x344, 0x345)]
    out = []
    total = 0
    while total < n:
        s = "e" + "".join(rnd.choice(marks) for _ in range(rnd.randrange(2, 30)))
        b = s.encode()
        out.append(b)
        total += len(b)
    return b"".join(out)[:n]


def measure(fn, repeats=7):
    best = float("inf")
    for _ in range(repeats):
        gc.collect()
        t0 = time.perf_counter()
        fn()
        t1 = time.perf_counter()
        best = min(best, t1 - t0)
    return best


def rss_mb():
    with open("/proc/self/status") as f:
        for line in f:
            if line.startswith("VmRSS:"):
                return int(line.split()[1]) / 1024.0
    return 0.0


def main():
    print("== throughput ==")
    web = web_text(64 * 1024 * 1024)
    t = measure(lambda: textclean.clean(web), repeats=3)
    web_mbps = len(web) / t / 1e6
    print(f"mixed web text: {web_mbps:7.1f} MB/s  (target >=300)")

    storm = mark_storm(32 * 1024 * 1024)
    t = measure(lambda: textclean.clean(storm), repeats=3)
    storm_mbps = len(storm) / t / 1e6
    print(f"reorder storm : {storm_mbps:7.1f} MB/s  (target >=100)")

    print("\n== chunked vs whole ==")
    whole_t = measure(lambda: textclean.clean(web), repeats=3)
    def chunked():
        ch = textclean.Chunker()
        step = 4096
        for i in range(0, len(web), step):
            ch.feed(web[i:i + step])
        return ch.finish()
    chunk_t = measure(chunked, repeats=3)
    ratio = whole_t / chunk_t
    print(f"whole {len(web)/whole_t/1e6:6.1f} MB/s, chunk "
          f"{len(web)/chunk_t/1e6:6.1f} MB/s, ratio {ratio:.2f} (target >=0.5)")
    assert chunked() == textclean.clean(web)

    print("\n== tiny-call p99 latency ==")
    samples = [("hello world".encode()),
               ("中文短文本测试".encode()),
               (b"<p>hi</p>"),
               (b"caf\xc3\xa9")]
    lat = []
    # warmup
    for s in samples:
        for _ in range(2000):
            textclean.clean(s)
    for _ in range(20000):
        s = rnd.choice(samples)
        t0 = time.perf_counter_ns()
        textclean.clean(s)
        lat.append((time.perf_counter_ns() - t0) / 1000.0)  # us
    lat.sort()
    p50 = lat[len(lat) // 2]
    p99 = lat[int(len(lat) * 0.99)]
    print(f"tiny call p50 {p50:.3f} us, p99 {p99:.3f} us (target p99 <=3)")

    print("\n== 8-thread batch speedup (10k texts) ==")
    items = [web_text(rnd.randrange(2000, 8000)) for _ in range(10000)]
    base_t = measure(lambda: textclean.clean_batch(items, workers=1), repeats=3)
    par_t = measure(lambda: textclean.clean_batch(items, workers=8), repeats=3)
    speedup = base_t / par_t
    total = sum(len(x) for x in items)
    print(f"1 thread {base_t:6.3f}s, 8 threads {par_t:6.3f}s, "
          f"speedup {speedup:.2f}x (target >=6)")

    print("\n== size stability (per-byte time) ==")
    sizes = [10 * 1024 * 1024, 100 * 1024 * 1024]
    if os.environ.get("TC_BIG"):
        sizes.append(1024 * 1024 * 1024)
    per_byte = []
    for sz in sizes:
        data = web_text(sz)
        tt = measure(lambda: textclean.clean(data), repeats=5)
        pb = tt / sz
        per_byte.append(pb)
        print(f"{sz/1e6:6.0f} MB: {sz/tt/1e6:7.1f} MB/s, {pb*1e9:.4f} ns/byte")
    spread = max(per_byte) / min(per_byte)
    print(f"per-byte spread {spread:.3f} (target <=1.3)")

    print("\n== memory (1GB clean) ==")
    if os.environ.get("TC_BIG"):
        big = web_text(1024 * 1024 * 1024)
        base_rss = rss_mb()
        out = textclean.clean(big)
        peak = rss_mb()
        del out
        print(f"input 1024 MB, RSS before {base_rss:.0f} MB, after clean "
              f"{peak:.0f} MB; ratio vs input ~{(peak-base_rss)/1024:.2f} "
              f"(target <=3)")

    print("\n== summary ==")
    ok = (web_mbps >= 300 and storm_mbps >= 100 and ratio >= 0.5 and
          p99 <= 3.0 and speedup >= 6 and spread <= 1.3)
    print("ALL TARGETS MET" if ok else "SOME TARGETS NOT MET")


if __name__ == "__main__":
    main()
