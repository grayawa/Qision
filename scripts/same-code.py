#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Says whether two builds of one source are the same code and data, whatever the order of their functions.

    scripts/same-code.py BEFORE.o AFTER.o [-v]    (relocatable arm64 ELF objects, as build/android/CMakeFiles holds them)

For a change that only moves code: out of one of iDroid's sources into a file of ours that it includes
(kernel/vision_*.inc), or within a file. Build before, keep the object, build after, compare.

Each function is its bytes and its relocations. A relocation's target is said without the layout of the
file: a named symbol stays its name, a place in a section becomes the symbol that holds it and the offset
into that, and a place among merged strings or constants becomes the bytes there. Data objects are compared
the same way, and the sets of strings. Debug information, unwind tables and the order of things are not
compared. Exit 0: the same; 1: the differences are listed.
"""
import struct
import sys

SHF_ALLOC, SHF_EXEC, SHF_MERGE, SHF_STRINGS = 2, 4, 0x10, 0x20


class Obj:
    def __init__(self, path):
        self.d = d = open(path, "rb").read()
        assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, path
        shoff, = struct.unpack_from("<Q", d, 0x28)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x3A)
        self.sec = []
        for i in range(shnum):
            name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * shentsize)
            self.sec.append(dict(i=i, name_off=name, type=typ, flags=flags, off=off, size=size, link=link, info=info, entsize=entsize))
        strtab = self.sec[shstrndx]
        for s in self.sec:
            s["name"] = self.cstr(strtab["off"] + s["name_off"]).decode()
            s["data"] = b"" if s["type"] == 8 else d[s["off"]:s["off"] + s["size"]]  # 8: NOBITS
        symtab = next(s for s in self.sec if s["type"] == 2)
        symstr = self.sec[symtab["link"]]
        self.sym = []
        for i in range(symtab["size"] // 24):
            name, info, other, shndx, value, size = struct.unpack_from("<IBBHQQ", d, symtab["off"] + i * 24)
            self.sym.append(dict(name=self.cstr(symstr["off"] + name).decode(), type=info & 15, bind=info >> 4, shndx=shndx, value=value, size=size))
        self.by_sec = {}
        for s in self.sym:
            if s["type"] in (1, 2) and 0 < s["shndx"] < 0xff00:  # OBJECT, FUNC
                self.by_sec.setdefault(s["shndx"], []).append(s)
        self.rela = {}
        for s in self.sec:
            if s["type"] != 4:
                continue
            out = self.rela.setdefault(s["info"], [])
            for i in range(s["size"] // 24):
                off, info, addend = struct.unpack_from("<QQq", d, s["off"] + i * 24)
                out.append((off, info & 0xffffffff, info >> 32, addend))
        for v in self.rela.values():
            v.sort()

    def cstr(self, at):
        return self.d[at:self.d.index(b"\0", at)]

    def place(self, shndx, off):
        """A place in a section, said without the layout of the file."""
        sec = self.sec[shndx]
        if sec["flags"] & SHF_MERGE and sec["flags"] & SHF_STRINGS and sec["entsize"] == 1:
            return ("str", sec["data"][off:sec["data"].index(b"\0", off)])
        if sec["flags"] & SHF_MERGE and sec["entsize"]:
            return ("const", sec["data"][off:off + sec["entsize"]])
        for s in self.by_sec.get(shndx, ()):
            if s["value"] <= off < s["value"] + max(s["size"], 1) and not unnamed(s["name"]):
                return ("in", s["name"], off - s["value"])
        return ("section", sec["name"], off)

    def target(self, symidx, addend):
        s = self.sym[symidx]
        if s["type"] == 3 or (s["bind"] == 0 and unnamed(s["name"]) and 0 < s["shndx"] < 0xff00):  # SECTION, or a private label
            return self.place(s["shndx"], s["value"] + addend)
        return ("sym", s["name"], addend)

    def body(self, s):
        sec = self.sec[s["shndx"]]
        a, b = s["value"], s["value"] + s["size"]
        rel = tuple((off - a, typ, self.target(sym, addend)) for off, typ, sym, addend in self.rela.get(s["shndx"], ()) if a <= off < b)
        return (sec["data"][a:b] if sec["type"] != 8 else ("zero", s["size"]), rel, section_kind(sec))

    def things(self, typ):
        out = {}
        for s in self.sym:
            if s["type"] == typ and 0 < s["shndx"] < 0xff00:
                assert s["name"] not in out or unnamed(s["name"]), s["name"]
                out.setdefault(s["name"], []).append(self.body(s))
        return out

    def strings(self):
        out = set()
        for sec in self.sec:
            if sec["flags"] & SHF_ALLOC and sec["flags"] & SHF_MERGE and sec["flags"] & SHF_STRINGS and sec["entsize"] == 1:
                out.update(sec["data"].split(b"\0")[:-1])
        return out

    def loose(self):
        """Bytes of allocated sections that no symbol covers, by section name (jump tables and the like)."""
        out = {}
        for sec in self.sec:
            if not sec["flags"] & SHF_ALLOC or sec["type"] == 8 or sec["flags"] & SHF_MERGE or sec["name"].startswith(".eh_frame"):
                continue
            covered = sum(s["size"] for s in self.by_sec.get(sec["i"], ()))
            if covered < sec["size"]:
                rel = tuple((off, typ, self.target(sym, addend)) for off, typ, sym, addend in self.rela.get(sec["i"], ()))
                out.setdefault(sec["name"], []).append((sec["size"] - covered, sec["data"] if not covered else None, rel if not covered else None))
        return out


def unnamed(name):
    return not name or name.startswith((".L", "$", "l_", "ltmp"))


def section_kind(sec):
    return (sec["type"], sec["flags"] & ~0x200)  # without SHF_GROUP


def compare(kind, a, b, verbose):
    same = 0
    bad = []
    for name in sorted(set(a) | set(b)):
        if name not in a:
            bad.append(f"only after:  {kind} {name}")
        elif name not in b:
            bad.append(f"only before: {kind} {name}")
        elif sorted(map(repr, a[name])) != sorted(map(repr, b[name])):
            x, y = a[name][0], b[name][0]
            what = "bytes" if x[0] != y[0] else "relocations" if x[1] != y[1] else "section"
            sizes = f"{len(x[0])} and {len(y[0])} bytes" if isinstance(x[0], bytes) and isinstance(y[0], bytes) else ""
            bad.append(f"differs:     {kind} {name} ({what}; {sizes})")
            if verbose and what == "relocations":
                for r, q in zip(x[1], y[1]):
                    if r != q:
                        bad.append(f"               {r}\n               {q}")
        else:
            same += len(a[name])
    return same, bad


def main():
    verbose = "-v" in sys.argv
    paths = [p for p in sys.argv[1:] if p != "-v"]
    a, b = Obj(paths[0]), Obj(paths[1])
    fa, fb = a.things(2), b.things(2)
    oa, ob = a.things(1), b.things(1)
    nf, bad_f = compare("function", fa, fb, verbose)
    no, bad_o = compare("object", oa, ob, verbose)
    sa, sb = a.strings(), b.strings()
    bad_s = [f"only before: string {s!r}" for s in sorted(sa - sb)] + [f"only after:  string {s!r}" for s in sorted(sb - sa)]
    la, lb = a.loose(), b.loose()
    bad_l = [f"differs:     bytes outside symbols in {n}" for n in sorted(set(la) | set(lb)) if sorted(map(repr, la.get(n, []))) != sorted(map(repr, lb.get(n, [])))]
    code = sum(len(x[0]) for v in fb.values() for x in v)
    print(f"{nf} functions the same ({code} bytes of code after), {no} data objects the same, {len(sb)} strings")
    bad = bad_f + bad_o + bad_s + bad_l
    for line in bad:
        print(line)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
