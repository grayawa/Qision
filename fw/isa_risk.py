# SPDX-License-Identifier: GPL-3.0-or-later

# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy"]
# ///
"""Count instructions in a dyld shared cache's executable mappings that need CPU
features beyond Armv8.4 + LSE, the floor Pision assumes until a target's own
features are known (docs/vision/firmware.md). It complements
fw/isa_census.py, which covers what iDroid already rewrites or traps (up to v8.4):
run both on the same directory.

Encodings are from the Arm Architecture Reference Manual's instruction classes;
like isa_census.py, data inside executable mappings can match a mask by chance,
so each class is printed with the count expected by chance in as many uniformly
random words (words / 2^fixed bits): a count near it says nothing. MOPS
instructions are counted only as whole prologue/main/epilogue triples with the
same registers, which data almost never forms.

usage: uv run fw/isa_risk.py CACHE_DIR
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from isa_census import mappings  # noqa: E402

# name: (mask, value, architecture level / what a host without it does)
CLASSES = {
    "bti (hint)":            (0xFFFFFF3F, 0xD503241F, "v8.5 BTI; hint space: a nop before v8.5"),
    "sb":                    (0xFFFFFFFF, 0xD50330FF, "v8.5 SB; UNDEFINED before"),
    "cfinv":                 (0xFFFFFFFF, 0xD500401F, "v8.4 FlagM; UNDEFINED before"),
    "rmif":                  (0xFFE07C10, 0xBA000400, "v8.4 FlagM"),
    "setf8/setf16":          (0xFFFFBC1F, 0x3A00080D, "v8.4 FlagM"),
    "xaflag":                (0xFFFFFFFF, 0xD500403F, "v8.5 FlagM2"),
    "axflag":                (0xFFFFFFFF, 0xD500405F, "v8.5 FlagM2"),
    "frint32/64 scalar":     (0xFFBE7C00, 0x1E284000, "v8.5 FRINTTS"),
    "frint32/64 vector":     (0x9FBFEC00, 0x0E21E800, "v8.5 FRINTTS"),
    "bfdot/bfmlal vector":   (0xBFA0FC00, 0x2E40FC00, "v8.6 BF16 (bfmlal/bfdot)"),
    "bfmmla":                (0xFFE0FC00, 0x6E40EC00, "v8.6 BF16"),
    "bfcvt scalar":          (0xFFFFFC00, 0x1E634000, "v8.6 BF16"),
    "bfcvtn vector":         (0xBFFFFC00, 0x0EA16800, "v8.6 BF16"),
    "smmla/ummla/usmmla":    (0xDFE0F400, 0x4E80A400, "v8.6 I8MM"),
    "usdot vector":          (0xBFE0FC00, 0x0E809C00, "v8.6 I8MM"),
    "irg":                   (0xFFE0FC00, 0x9AC01000, "v8.5 MTE"),
    "abs/cnt/ctz (cssc)":    (0x7FFFF800, 0x5AC01800, "v8.9 CSSC (cnt/ctz; abs separately)"),
    "abs (cssc)":            (0x7FFFFC00, 0x5AC02000, "v8.9 CSSC"),
    "wfet/wfit":             (0xFFFFFFC0, 0xD5031000, "v8.7 WFxT"),
    "msr svcr (smstart..)":  (0xFFFFF0FF, 0xD503407F, "SME; UNDEFINED without it"),
    "apple amx":             (0xFFFFFC00, 0x00201000, "Apple AMX coprocessor; UNDEFINED on any other CPU"),
}

# mrs/msr of system registers whose reads trap or fault on a host without them.
SYSREGS = {
    (3, 3, 2, 4, 0): "RNDR (v8.5 RNG)",
    (3, 3, 2, 4, 1): "RNDRRS (v8.5 RNG)",
    (3, 3, 4, 2, 5): "DIT (v8.4)",
    (3, 3, 4, 2, 6): "SSBS (v8.5)",
    (3, 3, 4, 2, 7): "TCO (v8.5 MTE)",
    (3, 3, 4, 2, 2): "SVCR (SME)",
    (3, 0, 0, 4, 5): "ID_AA64SMFR0_EL1 (SME)",
    (3, 3, 13, 0, 5): "TPIDR2_EL0 (SME)",
}
MRS_MASK, MRS_VAL = 0xFFD00000, 0xD5100000  # mrs/msr (register), op0 2 or 3

# MOPS (v8.8): CPY*/CPYF* and SET*, each a prologue, main and epilogue in a row.
MOPS_MASK, MOPS_VAL = 0x3B200C00, 0x19000400


def mops_triples(np, w):
    """CPY/CPYF triples (op1 00, 01, 10) and SET triples (op1 11, op2 0, 4, 8)."""
    if w.size < 3:
        return 0, 0
    m = (w & MOPS_MASK) == MOPS_VAL
    op1 = (w >> 22) & 3
    op2 = (w >> 12) & 0xF
    regs = w & 0x001F03FF  # Rs, Rn, Rd
    a, b, c = slice(0, -2), slice(1, -1), slice(2, None)
    same = m[a] & m[b] & m[c] & (regs[a] == regs[b]) & (regs[b] == regs[c])
    cpy = same & (op1[a] == 0) & (op1[b] == 1) & (op1[c] == 2)
    st = same & (op1[a] == 3) & (op1[b] == 3) & (op1[c] == 3) & (op2[a] == 0) & (op2[b] == 4) & (op2[c] == 8)
    return int(np.count_nonzero(cpy)), int(np.count_nonzero(st))


def main(cache_dir: str) -> None:
    files = sorted(p for p in Path(cache_dir).glob("dyld_shared_cache_arm64e*")
                   if p.suffix not in (".atlas", ".symbols", ".map"))
    if not files:
        sys.exit(f"error: no dyld_shared_cache_arm64e* files in {cache_dir}")
    import numpy as np  # here so that the checks above need no dependency
    totals = {k: 0 for k in CLASSES}
    regs = {k: 0 for k in SYSREGS}
    mops = [0, 0]
    words_total = 0
    for p in files:
        for addr, size, foff, maxp, initp in mappings(p):
            if not (initp & 4):  # VM_PROT_EXECUTE
                continue
            words = np.fromfile(p, dtype="<u4", count=size // 4, offset=foff)
            words_total += words.size
            for name, (mask, val, _) in CLASSES.items():
                totals[name] += int(np.count_nonzero((words & mask) == val))
            for i, n in enumerate(mops_triples(np, words)):
                mops[i] += n
            sr = words[(words & MRS_MASK) == MRS_VAL]
            for key in SYSREGS:
                op0, op1, crn, crm, op2 = key
                enc = ((op0 - 2) << 19) | (op1 << 16) | (crn << 12) | (crm << 8) | (op2 << 5)
                regs[key] += int(np.count_nonzero((sr & 0x000FFFE0) == enc))
    print(f"executable words scanned: {words_total:,} ({words_total * 4 / 2**30:.2f} GiB)\n")
    print(f"{'class':24} {'count':>12} {'by chance':>10}  level / without it")
    for name, (mask, _, what) in CLASSES.items():
        chance = words_total / 2 ** bin(mask).count("1")
        print(f"{name:24} {totals[name]:>12,} {chance:>10,.0f}  {what}")
    print(f"{'mops cpy/cpyf triples':24} {mops[0]:>12,} {'~0':>10}  v8.8 MOPS")
    print(f"{'mops set triples':24} {mops[1]:>12,} {'~0':>10}  v8.8 MOPS")
    print("\nsystem registers (mrs and msr):")
    for key, what in SYSREGS.items():
        print(f"  {what:28} {regs[key]:>10,}")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: fw/isa_risk.py CACHE_DIR")
    main(sys.argv[1])
