# clwb-corpus.bin for `refdiff crash-pure` (same format as insn-corpus.bin):
# clwb encodings and clwb write-back loops, mutated and truncated.
import random, struct, sys
rnd = random.Random(99)
B = lambda n: bytes(rnd.getrandbits(8) for _ in range(n))
def clwb():
    rex = rnd.choice([b"", b"", bytes([0x40 | rnd.getrandbits(4)])])
    mod = rnd.choice([0, 0, 1, 2, 3]); reg = 6 if rnd.random() < 0.85 else rnd.getrandbits(3); rm = rnd.getrandbits(3)
    out = b"\x66" + rex + b"\x0f\xae" + bytes([(mod << 6) | (reg << 3) | rm])
    if rm == 4: out += B(1)
    return out + B(4)
def loop():
    base = rnd.getrandbits(4); limit = rnd.getrandbits(4)
    if base & 7 in (4, 5) and rnd.random() < 0.8: base ^= 1
    rex = bytes([0x40 | (base >> 3)]) if base >= 8 or rnd.random() < 0.3 else b""
    c = b"\x66" + rex + b"\x0f\xae" + bytes([(6 << 3) | (base & 7)])
    c += bytes([0x48 | (base >> 3), 0x83, 0xC0 | (base & 7), 0x40])
    c += bytes([0x48 | (base >> 3) | ((limit >> 3) << 2), 0x39, 0xC0 | ((limit & 7) << 3) | (base & 7)])
    c += bytes([0x76, (256 - (len(c) + 2)) & 0xFF])
    return c
cases = []
for i in range(80000):
    b = (clwb() if rnd.random() < 0.5 else loop()) + B(rnd.randint(0, 10))
    r = rnd.random()
    if r < 0.25:
        b = bytearray(b); b[rnd.randrange(len(b))] = rnd.getrandbits(8); b = bytes(b)
    elif r < 0.4:
        b = b[:rnd.randint(0, len(b))]
    elif r < 0.45:
        b = B(rnd.randint(1, 24))
    cases.append(b[:40])
with open(sys.argv[1], "wb") as f:
    f.write(struct.pack("<I", len(cases)))
    for b in cases: f.write(struct.pack("<QB", 0, len(b)) + b)
print(len(cases))
