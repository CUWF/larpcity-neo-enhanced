"""Writes the zlib corpus of `larp_bench` and of the Rust harness's `bench` mode.

Usage: python -I tools/bench-corpus.py <out.bin>

Three zlib streams of about 64 KiB each (a DirectStorage request's compressed chunk), made from seeded bytes:
  blocks   8-byte blocks drawn from 512 patterns, one byte in four changed (block-compressed texture data)
  dense    bytes with little to find (already-packed data)
  sparse   long runs and repeats (masks, padding)
The file has refdiff's zlib corpus layout: u32 count, then per case u32 output size, u32 stream size, the stream.
The same file feeds both programs, so nothing here has to match across zlib versions.
"""
import hashlib, struct, sys, zlib

TARGET = 64 << 10


def stream(seed: int, n: int) -> bytes:
    out = bytearray()
    counter = 0
    while len(out) < n:
        out += hashlib.blake2b(struct.pack("<QQ", seed, counter), digest_size=64).digest()
        counter += 1
    return bytes(out[:n])


def blocks(n: int) -> bytes:
    patterns = [stream(100 + i, 8) for i in range(512)]
    r = stream(1, n // 8 * 4 + 8)
    out = bytearray()
    for i in range(n // 8 + 1):
        a, b, c, d = r[4 * i : 4 * i + 4]
        block = bytearray(patterns[(a | b << 8) & 511 if c & 3 else a & 15])
        if d & 3 == 0:
            block[d >> 5] ^= c
        out += block
    return bytes(out[:n])


def dense(n: int) -> bytes:
    r = bytearray(stream(2, n))
    for i in range(0, n, 16):  # one byte in sixteen is a zero: a little for the coder to find
        r[i] = 0
    return bytes(r)


def sparse(n: int) -> bytes:
    r = stream(3, n // 64 * 2 + 4)
    out = bytearray()
    for i in range(n // 64 + 1):
        out += bytes([r[2 * i] & 7]) * 48 + stream(1000 + (r[2 * i + 1] & 31), 16)
    return bytes(out[:n])


def sized(make) -> tuple[bytes, bytes]:
    """The longest prefix whose stream fits the target."""
    lo, hi = 1 << 10, 8 << 20
    whole = make(hi)
    while hi - lo > 1024:
        mid = (lo + hi) // 2
        if len(zlib.compress(whole[:mid], 6)) <= TARGET:
            lo = mid
        else:
            hi = mid
    raw = whole[:lo]
    return raw, zlib.compress(raw, 6)


def main() -> None:
    cases = [sized(f) for f in (blocks, dense, sparse)]
    with open(sys.argv[1], "wb") as f:
        f.write(struct.pack("<I", len(cases)))
        for raw, packed in cases:
            f.write(struct.pack("<II", len(raw), len(packed)))
            f.write(packed)
    for name, (raw, packed) in zip(("blocks", "dense", "sparse"), cases):
        print(f"{name}: {len(packed)} -> {len(raw)} bytes")


main()
