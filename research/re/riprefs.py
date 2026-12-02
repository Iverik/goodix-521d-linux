"""Brute-force rip-relative references to a target in a PE's .text.
usage: riprefs.py PE (STRING|0xVA) ..."""
import sys, struct, pefile
pe = pefile.PE(sys.argv[1], fast_load=True)
b = open(sys.argv[1], 'rb').read()
base = pe.OPTIONAL_HEADER.ImageBase
text = next(s for s in pe.sections if s.Name.startswith(b'.text'))
t0, tva, tlen = text.PointerToRawData, base + text.VirtualAddress, text.SizeOfRawData
for arg in sys.argv[2:]:
    if arg.startswith('0x'):
        target = int(arg, 16)
    else:
        target = base + pe.get_rva_from_offset(b.find(arg.encode()))
    hits = []
    for p in range(t0, t0 + tlen - 4):
        disp = struct.unpack_from('<i', b, p)[0]
        nxt = tva + (p - t0) + 4
        # disp32 may be followed by an imm (cmp/mov [rip+x], imm): allow 0..4 trailing bytes
        for extra in (0, 1, 2, 4):
            if nxt + extra + disp == target:
                hits.append((tva + (p - t0), extra))
    print(f"{arg} @ {target:#x}: " + ", ".join(f"{h:#x}(+{e})" for h, e in hits[:12]))
