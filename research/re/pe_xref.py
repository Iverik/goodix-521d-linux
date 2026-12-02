#!/usr/bin/env python3
"""Find code that references a string in a PE, and disassemble around it.

x86-64 references rodata via `lea reg, [rip+disp]`. We locate the string, then
scan .text for lea instructions whose rip-relative target is the string, then
dump a disassembly window around each hit so we can read what the function does.

    uv run tools/pe_xref.py <pe-file> "<substring>"  [window_before] [window_after]
"""

import sys
from pathlib import Path

import capstone
import pefile
from capstone import x86


def main() -> int:
    path, needle = sys.argv[1], sys.argv[2].encode()
    before = int(sys.argv[3]) if len(sys.argv) > 3 else 64
    after = int(sys.argv[4]) if len(sys.argv) > 4 else 48

    pe = pefile.PE(path, fast_load=True)
    base = pe.OPTIONAL_HEADER.ImageBase
    blob = Path(path).read_bytes()

    soff = blob.find(needle)
    if soff < 0:
        print("string not found")
        return 1
    str_va = base + pe.get_rva_from_offset(soff)
    print(f"string @ file 0x{soff:x} -> VA 0x{str_va:x}: {needle.decode(errors='replace')!r}\n")

    text = next(s for s in pe.sections if s.Name.rstrip(b"\x00") == b".text")
    tdata = text.get_data()
    tva = base + text.VirtualAddress

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    insns = list(md.disasm(tdata, tva))

    hits = []
    for idx, ins in enumerate(insns):
        if ins.mnemonic != "lea":
            continue
        for op in ins.operands:
            if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP:
                if ins.address + ins.size + op.mem.disp == str_va:
                    hits.append(idx)

    print(f"{len(hits)} xref(s)\n")
    for h in hits:
        lo = max(0, next(i for i in range(len(insns)) if insns[i].address >= insns[h].address - before))
        print("=" * 70)
        for ins in insns[lo:]:
            if ins.address > insns[h].address + after:
                break
            mark = "  <== xref" if ins.address == insns[h].address else ""
            print(f"  0x{ins.address:x}: {ins.mnemonic:7} {ins.op_str}{mark}")
        print()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
