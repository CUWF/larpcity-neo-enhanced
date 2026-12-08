# Writes insn-corpus.bin for `refdiff insn`: byte windows at an ip, aimed at
# console_insn's classify (clzero and the zeroing loop, rdpru, rdpid,
# monitorx, mwaitx, clwb, SSE4a extrq/insertq, the 2-byte jmp over a clwb),
# then mutated, truncated and prefixed. Format: u32 count, then per case
# u64 ip, u8 len, bytes.
import random, struct, sys

rnd = random.Random(4321)
B = lambda n: bytes(rnd.getrandbits(8) for _ in range(n))
def rex(w=None):
    if rnd.random() < 0.5: return b""
    r = 0x40 | rnd.getrandbits(4)
    if w is not None: r = (r & ~8) | (8 if w else 0)
    return bytes([r])
def modrm_mem(reg):
    mod = rnd.choice([0, 1, 2]); rm = rnd.getrandbits(3)
    out = bytes([(mod << 6) | (reg << 3) | rm])
    if rm == 4: out += B(1)
    if mod == 1: out += B(1)
    elif mod == 2 or (mod == 0 and rm == 5): out += B(4)
    return out
def modrm_reg(reg=None):
    return bytes([0xC0 | ((rnd.getrandbits(3) if reg is None else reg) << 3) | rnd.getrandbits(3)])

def zero_loop(ip_jb_back=True):
    parts = [b"\x0f\x01\xfc"]
    imm = 0x40 if rnd.random() < 0.85 else rnd.choice([0x20, 0x80, 0x41, 0xC0])
    f = rnd.randint(0, 2)
    if f == 0: add = b"\x48\x83\xc0" + bytes([imm & 0xFF])
    elif f == 1: add = b"\x48\x81\xc0" + struct.pack("<i", imm if imm < 0x80 else imm)
    else: add = b"\x48\x05" + struct.pack("<i", imm)
    if rnd.random() < 0.1: add = b"\x48\x83" + bytes([0xC0 | rnd.getrandbits(3)]) + b"\x40"  # other register
    parts.append(add)
    lim = rnd.getrandbits(4)
    if rnd.random() < 0.5:
        cmp = bytes([0x48 | (4 if lim & 8 else 0), 0x39, 0xC0 | ((lim & 7) << 3)])  # cmp rax, r
    else:
        cmp = bytes([0x48 | (1 if lim & 8 else 0), 0x3B, 0xC0 | (lim & 7)])  # cmp r?, ... op0 must be rax
        cmp = bytes([0x48 | (1 if lim & 8 else 0), 0x3B, 0xC0 | (0 << 3) | (lim & 7)])
    if rnd.random() < 0.05: cmp = b"\x48\x3d" + B(4)  # cmp rax, imm32
    parts.append(cmp)
    body = sum(len(p) for p in parts)
    if rnd.random() < 0.5:
        rel = -(body + 2) if ip_jb_back and rnd.random() < 0.9 else rnd.randint(-128, 127)
        jb = b"\x72" + struct.pack("<b", max(-128, min(127, rel)))
    else:
        rel = -(body + 6) if ip_jb_back and rnd.random() < 0.9 else rnd.randint(-1000, 1000)
        jb = b"\x0f\x82" + struct.pack("<i", rel)
    if rnd.random() < 0.05: jb = b"\x73" + jb[1:]  # jae
    parts.append(jb)
    return b"".join(parts)

def one():
    k = rnd.randint(0, 13)
    if k == 0: return zero_loop()
    if k == 1: return rnd.choice([b"\x0f\x01\xfc", b"\x67\x0f\x01\xfc", b"\x66\x0f\x01\xfc"])
    if k == 2: return rnd.choice([b"", b"\x66", b"\xf3"]) + b"\x0f\x01\xfd"
    if k == 3: return b"\xf3" + rex() + b"\x0f\xc7" + modrm_reg(7) if rnd.random() < 0.8 else b"\xf3\x0f\xc7" + modrm_mem(7)
    if k == 4: return rnd.choice([b"", b"\x67"]) + b"\x0f\x01\xfa"
    if k == 5: return b"\x0f\x01\xfb"
    if k == 6:
        pre = rnd.choice([b"\x66", b"\x66", b"", b"\xf3", b"\x66\x67"])
        return pre + rex() + b"\x0f\xae" + (modrm_mem(6) if rnd.random() < 0.9 else modrm_reg(6))
    if k == 7: return b"\x66" + rex() + b"\x0f\x78" + modrm_reg(0) + B(2)
    if k == 8: return b"\x66" + rex() + b"\x0f\x79" + (modrm_reg() if rnd.random() < 0.9 else modrm_mem(rnd.getrandbits(3)))
    if k == 9: return b"\xf2" + rex() + b"\x0f\x78" + modrm_reg() + B(2)
    if k == 10: return b"\xf2" + rex() + b"\x0f\x79" + (modrm_reg() if rnd.random() < 0.9 else modrm_mem(rnd.getrandbits(3)))
    if k == 11: return rnd.choice([b"", b"\x66"]) + b"\xeb" + bytes([rnd.choice([2, 3, 4, 7, 13, 0x80, 0xFE, rnd.getrandbits(8)])])
    if k == 12: return B(rnd.randint(1, 20))
    return b"\x0f\x01" + bytes([0xF8 | rnd.getrandbits(3)])

cases = []
for i in range(60000):
    b = one()
    tail = rnd.random()
    if tail < 0.6: b += one()
    b += B(rnd.randint(0, 40))
    m = rnd.random()
    if m < 0.15:
        b = bytearray(b)
        for _ in range(rnd.randint(1, 2)): b[rnd.randrange(len(b))] = rnd.getrandbits(8)
        b = bytes(b)
    elif m < 0.35:
        b = b[:rnd.randint(0, len(b))]
    b = b[:64]
    ip = rnd.choice([0x1_4000_0000, rnd.getrandbits(48), 0, (1 << 64) - rnd.randint(1, 40)])
    cases.append((ip, b))

with open(sys.argv[1], "wb") as f:
    f.write(struct.pack("<I", len(cases)))
    for ip, b in cases:
        f.write(struct.pack("<QB", ip, len(b)) + b)
print(len(cases), "cases")
