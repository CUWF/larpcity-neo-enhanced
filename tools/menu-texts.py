# Writes the layer's English texts in their C++ form: src/hle/settings_texts.inc
# from locales/en.json of the released larp source (larp-core build.rs makes
# the Rust's catalogue from the same file). One `{"key", "text"},` line a
# message, sorted by the key's bytes as the Rust's table is, so the C++ looks
# a key up by binary search too.
#
# The file is read only from the released source: a checkout of larp at
# RELEASE whose locales folder has no change and no file of its own.
# Usage: python tools/menu-texts.py <larp checkout>/locales src/hle
import json
import subprocess
import sys

RELEASE = "06c7b8573e2062678a3f8ee3e463ee9abffc2d48"

src, out = sys.argv[1], sys.argv[2]


def released(folder):
    """Why `folder` is not the released source's, or None if it is."""

    def git(*args):
        return subprocess.run(["git", "-C", folder, *args], capture_output=True, text=True)

    head, prefix = git("rev-parse", "HEAD"), git("rev-parse", "--show-prefix")
    if head.returncode or prefix.returncode:
        return "not a git checkout"
    if head.stdout.strip() != RELEASE:
        return f"its checkout is at {head.stdout.strip()[:8]}, not {RELEASE[:8]}"
    if prefix.stdout.strip().rstrip("/") != "locales":
        return "not the locales folder of a larp checkout"
    changed = git("status", "--porcelain", "--untracked-files=all", "--ignored", "--", ".")
    if changed.returncode or changed.stdout.strip():
        return "it has files that are changed or not the release's"
    return None


why = released(src)
if why:
    sys.exit(f"{src}: {why}")


def literal(text):
    """A C++ string literal of `text`'s UTF-8 bytes (octal escapes of three digits)."""
    parts = []
    for b in text.encode("utf-8"):
        # A digit after an octal escape starts a new literal (the compiler warns of one that follows).
        if parts and parts[-1].startswith("\\") and len(parts[-1]) == 4 and 0x30 <= b <= 0x39:
            parts.append('""')
        if b == 0x22:
            parts.append('\\"')
        elif b == 0x5C:
            parts.append("\\\\")
        elif b == 0x0A:
            parts.append("\\n")
        elif 0x20 <= b < 0x7F:
            parts.append(chr(b))
        else:
            parts.append(f"\\{b:03o}")
    text = "".join(parts)
    # No trigraph, whatever the compiler's mode.
    return '"' + text.replace("??", '?""?') + '"'


with open(f"{src}/en.json", encoding="utf-8-sig") as f:
    catalog = json.load(f)
assert catalog["tag"] == "en"
messages = sorted(catalog["messages"].items(), key=lambda kv: kv[0].encode("utf-8"))
lines = [
    f"// The layer's English texts: locales/en.json of larp at {RELEASE[:8]}, {len(messages)} messages, sorted by key.",
    "// Made by tools/menu-texts.py; not edited by hand.",
]
for key, text in messages:
    lines.append(f"{{{literal(key)}, {literal(text)}}},")
with open(f"{out}/settings_texts.inc", "w", encoding="utf-8", newline="\n") as f:
    f.write("\n".join(lines) + "\n")
print(f"{out}/settings_texts.inc: {len(messages)} messages")
