# Writes sgd5-corpus.bin: raw deflate streams for the refdiff sgd5 mode.
# Format: u32 count, then per entry: u32 unpacked_len, u32 packed_len, packed.
import random, struct, sys, zlib

rnd = random.Random(1234)
entries = []

def payload(kind, n):
    if kind == 0: return bytes(rnd.getrandbits(8) for _ in range(n))
    if kind == 1: return bytes(n)
    if kind == 2:
        words = [b"float4", b"Texture2D", b"cbuffer", b"SV_Position", b"mul", b"return", b";\n", b" "]
        out = bytearray()
        while len(out) < n: out += rnd.choice(words)
        return bytes(out[:n])
    if kind == 3: return bytes(rnd.choice(b"ab") for _ in range(n))
    block = bytes(rnd.getrandbits(8) for _ in range(rnd.randint(1, 300)))
    return (block * (n // len(block) + 1))[:n]

strategies = [zlib.Z_DEFAULT_STRATEGY, zlib.Z_FILTERED, zlib.Z_HUFFMAN_ONLY, zlib.Z_RLE, zlib.Z_FIXED]
for i in range(400):
    n = rnd.choice([0, 1, 2, 5, 17, 100, 258, 1000, 4096, rnd.randint(0, 12000)])
    data = payload(rnd.randint(0, 4), n)
    c = zlib.compressobj(rnd.randint(0, 9), zlib.DEFLATED, -15, rnd.randint(1, 9), rnd.choice(strategies))
    if rnd.random() < 0.2 and n > 10:
        cut = rnd.randint(1, n - 1)
        packed = c.compress(data[:cut]) + c.flush(rnd.choice([zlib.Z_SYNC_FLUSH, zlib.Z_FULL_FLUSH])) + c.compress(data[cut:]) + c.flush()
    else:
        packed = c.compress(data) + c.flush()
    assert zlib.decompress(packed, -15) == data
    entries.append((len(data), packed))

with open(sys.argv[1], "wb") as f:
    f.write(struct.pack("<I", len(entries)))
    for un, p in entries:
        f.write(struct.pack("<II", un, len(p)))
        f.write(p)
print(len(entries), "entries")
