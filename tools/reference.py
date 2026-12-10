"""Pure-Python reference implementation of the cleaning semantics.

This is the byte-for-byte oracle. The C extension must match this exactly.
Runs on the reference interpreter CPython 3.12 (unicodedata 15.0.0).
"""
import unicodedata

_KEEP_CONTROLS = frozenset((0x09, 0x0A, 0x0D))
_ZERO_WIDTH = frozenset((0x200B, 0x200C, 0x200D, 0xFEFF))


def _filter_chars(s: str) -> str:
    out = []
    for ch in s:
        cp = ord(ch)
        if cp < 0x20:
            if cp in _KEEP_CONTROLS:
                out.append(ch)
            # drop everything else in 0x00..0x1F (includes NUL)
        elif cp < 0x7F:
            out.append(ch)
        elif cp < 0xA0:
            # 0x7F..0x9F are all Cc
            pass
        elif cp in _ZERO_WIDTH:
            pass
        else:
            out.append(ch)
    return "".join(out)


def clean(data) -> bytes:
    """Reference single-entry cleaning. Accepts bytes-like, returns bytes."""
    if isinstance(data, memoryview):
        data = data.tobytes()
    elif isinstance(data, bytearray):
        data = bytes(data)
    s = data.decode("utf-8", errors="replace")
    s = _filter_chars(s)
    s = unicodedata.normalize("NFC", s)
    return s.encode("utf-8")
