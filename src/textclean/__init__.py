"""textclean package: high-performance web text cleaning.

Public API:
    clean(data) -> bytes
    clean_batch(iterable, workers=0) -> list[bytes]
    Chunker()                       # chunked entry: .feed(piece), .finish()
    Cleaner(workers=0)              # reusable, thread-safe object
    clean_file(in_path, out_path, workers=0)

Semantics are byte-for-byte identical to CPython 3.12's standard library:
    unicodedata.normalize("NFC",
        <filter>(data.decode("utf-8", errors="replace"))).encode("utf-8")
where <filter> keeps only tab/LF/CR among control characters and removes
U+200B, U+200C, U+200D and U+FEFF. No third-party runtime dependency.
"""
from ._ext import (  # type: ignore[attr-defined]
    UNICODE_VERSION,
    Chunker,
    Cleaner,
    clean,
    clean_batch,
    clean_file,
)

__all__ = [
    "clean",
    "clean_batch",
    "clean_file",
    "Chunker",
    "Cleaner",
    "UNICODE_VERSION",
]
