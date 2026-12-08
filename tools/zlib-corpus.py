# zlib-corpus.bin for `refdiff zlib`: real zlib streams (all levels and
# strategies, empty to 200 KB, text-like and random data) given output
# buffers smaller than, equal to and larger than the data, then mutated:
# flipped bytes, truncation, bad headers, bad Adler-32, trailing bytes.
import random, struct, sys, zlib
rnd = random.Random(1950)
def data():
    k = rnd.random()
    n = rnd.choice([0, 1, 2, 7, 100, 1000, 5552, 5553, 30000, 65536, 200000])
    if k < 0.4: return bytes(rnd.getrandbits(8) for _ in range(n))
    words = [b"the ", b"larp ", b"\x00\x00", b"stream ", b"\xff", b"abcabc"]
    out = b""
    while len(out) < n: out += rnd.choice(words)
    return out[:n]
cases = []
for i in range(6000):
    d = data()
    level = rnd.choice([0, 1, 6, 9])
    strat = rnd.choice([zlib.Z_DEFAULT_STRATEGY, zlib.Z_FILTERED, zlib.Z_HUFFMAN_ONLY, zlib.Z_RLE, zlib.Z_FIXED])
    co = zlib.compressobj(level, zlib.DEFLATED, 15, 8, strat)
    s = bytearray(co.compress(d) + co.flush())
    out = len(d) + rnd.choice([0, 0, 0, 1, 64, -1, -len(d) // 2]) if d else rnd.choice([0, 0, 1])
    out = max(out, 0)
    r = rnd.random()
    if r < 0.15 and s: s[rnd.randrange(len(s))] ^= 1 << rnd.randrange(8)
    elif r < 0.25: s = s[:rnd.randrange(len(s) + 1)]
    elif r < 0.30: s[0] = rnd.getrandbits(8)
    elif r < 0.33: s[1] ^= 0x20  # FDICT
    elif r < 0.38 and len(s) >= 4: s[-1] ^= 1  # Adler-32
    elif r < 0.45: s += bytes(rnd.getrandbits(8) for _ in range(rnd.randint(1, 8)))
    cases.append(struct.pack("<II", out, len(s)) + bytes(s))
with open(sys.argv[1], "wb") as f:
    f.write(struct.pack("<I", len(cases)) + b"".join(cases))
print(len(cases))
