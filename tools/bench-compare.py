"""One table from larp_bench's and `refdiff bench`'s: python -I tools/bench-compare.py <cpp.md> <rust.md> [<before-cpp.md>]

Per benchmark: the C++ and the Rust median (ns per operation) and MB/s, the C++ time as a share of the Rust's
(below 1.00 the C++ is the faster), and whether the two made the same bytes (`check`). With a third table
(an earlier C++ run) its median is shown too, and the gain since.
"""
import sys


def rows(path):
    out = {}
    for line in open(path, encoding="utf-8", errors="replace"):
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) == 5 and cells[0] not in ("benchmark", "---"):
            try:
                out[cells[0]] = (float(cells[1]), float(cells[2]), cells[3], cells[4])
            except ValueError:
                pass
    return out


def ns(v):
    return f"{v:,.0f}" if v >= 100 else f"{v:.1f}"


def main():
    cpp, rust = rows(sys.argv[1]), rows(sys.argv[2])
    before = rows(sys.argv[3]) if len(sys.argv) > 3 else None
    head = ["benchmark"] + (["C++ before ns"] if before else []) + ["C++ ns", "C++ p90", "Rust ns", "Rust p90", "C++ MB/s", "Rust MB/s", "C++ / Rust"]
    head += ["gain"] if before else []
    head += ["same bytes"]
    print("| " + " | ".join(head) + " |")
    print("|---|" + "---:|" * (len(head) - 2) + "---|")
    for name, c in cpp.items():
        r = rust.get(name)
        cells = [name]
        if before:
            cells.append(ns(before[name][0]) if name in before else "-")
        cells += [ns(c[0]), ns(c[1])]
        cells += [ns(r[0]), ns(r[1]), c[2], r[2], f"{c[0] / r[0]:.2f}"] if r else ["-", "-", c[2], "-", "-"]
        if before:
            cells.append(f"{before[name][0] / c[0]:.2f}x" if name in before else "-")
        cells.append("-" if not r else "yes" if r[3] == c[3] else "NO")
        print("| " + " | ".join(cells) + " |")


main()
