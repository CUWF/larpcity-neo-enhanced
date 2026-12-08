# Writes reloc-cases.txt for `refdiff reloc`: per DLL, ranges of its data
# sections to "move" (search) and function starts (ends).
#   search <path> <rva>:<len>[,<rva>:<len>...]
#   ends <path> <rva> <rva> ...
import random, struct, sys

rnd = random.Random(777)
out = []
for path in sys.argv[2:]:
    d = open(path, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    nsec = struct.unpack_from("<H", d, pe + 6)[0]
    opt = pe + 24
    first = opt + struct.unpack_from("<H", d, pe + 20)[0]
    secs = []
    for s in range(nsec):
        at = first + 40 * s
        name = d[at:at + 8].rstrip(b"\0").decode("latin-1")
        vsize, rva, rawsize, rawptr = struct.unpack_from("<IIII", d, at + 8)
        ch = struct.unpack_from("<I", d, at + 36)[0]
        secs.append((name, rva, vsize, rawptr, rawsize, ch))
    data = [s for s in secs if not s[5] & 0x20000000 and s[5] & 0x40 and s[2] > 64]
    code = [s for s in secs if s[5] & 0x20000000]
    def off(rva):
        for _, r, vs, rp, rs, _ in secs:
            if r <= rva < r + max(vs, rs): return rp + rva - r
    pd_rva, pd_size = struct.unpack_from("<II", d, opt + 112 + 8 * 3)
    funcs = []
    if pd_size and off(pd_rva) is not None:
        o = off(pd_rva)
        for i in range(pd_size // 12):
            b, e = struct.unpack_from("<II", d, o + 12 * i)
            if b < e: funcs.append((b, e))
    for case in range(40):
        n = rnd.randint(1, 3)
        rs = []
        for _ in range(n):
            s = rnd.choice(data)
            ln = rnd.choice([8, 16, 64, 256, 1024, rnd.randint(4, 4096)])
            ln = min(ln, s[2])
            rva = s[1] + rnd.randrange(0, max(1, s[2] - ln)) // 8 * 8
            rs.append(f"{rva}:{ln}")
        out.append(f"search {path} " + ",".join(rs))
    starts = []
    for _ in range(12):
        if funcs: starts.append(rnd.choice(funcs)[0])
    for _ in range(8):
        if funcs: starts.append(rnd.choice(funcs)[1])  # where a leaf may follow
    for _ in range(8):
        c = rnd.choice(code); starts.append(c[1] + rnd.randrange(c[2]))
    out.append(f"ends {path} " + " ".join(map(str, starts)))

open(sys.argv[1], "w", newline="\n").write("\n".join(out) + "\n")
print(len(out), "lines")
