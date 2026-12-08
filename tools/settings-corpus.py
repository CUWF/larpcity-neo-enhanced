# settings-corpus.bin for `refdiff settings-file`: ini texts built from the
# real keys and sections plus junk, comments, odd spacing and CRLF, each
# with a few `set` calls (setting index, value).
import random, struct, sys
rnd = random.Random(7)
keys = sys.argv[2].split(",")  # real keys, from the Rust run's `setting` lines
sections = sys.argv[3].split(",")
words = ["on", "off", "auto", "0", "1", "1.5", "high", "", "x y", "über", "70"]
def line():
    r = rnd.random()
    if r < 0.15: return "[" + rnd.choice(sections + ["Nope", ""]) + "]"
    if r < 0.25: return rnd.choice([";", "#"]) + " comment " + rnd.choice(words)
    if r < 0.30: return ""
    if r < 0.35: return "   "
    if r < 0.42: return "no equals here " + rnd.choice(words)
    k = rnd.choice(keys) if rnd.random() < 0.8 else rnd.choice(["unknown_key", "", "  spaced key "])
    v = rnd.choice(words)
    sep = rnd.choice(["=", " = ", "=  ", "\t=\t"])
    tail = rnd.choice(["", "", " ; why", " # note", ";x"])
    return rnd.choice(["", " ", "\t"]) + k + sep + v + tail
out = []
for i in range(3000):
    eol = "\r\n" if rnd.random() < 0.2 else "\n"
    text = eol.join(line() for _ in range(rnd.randint(0, 25)))
    if rnd.random() < 0.5: text += eol
    sets = []
    for _ in range(rnd.randint(0, 4)):
        v = rnd.choice(words).encode()
        sets.append(struct.pack("<HB", rnd.randrange(65536), len(v)) + v)
    t = text.encode()
    out.append(struct.pack("<I", len(t)) + t + bytes([len(sets)]) + b"".join(sets))
with open(sys.argv[1], "wb") as f:
    f.write(struct.pack("<I", len(out)) + b"".join(out))
print(len(out))
