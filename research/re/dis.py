"""dis.py PE START_VA END_VA : linear disassembly with string/label hints."""
import sys, pefile, capstone, re
pe = pefile.PE(sys.argv[1]); base = pe.OPTIONAL_HEADER.ImageBase
s, e = int(sys.argv[2], 16), int(sys.argv[3], 16)
data = pe.get_memory_mapped_image()
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
def cstr(va):
    o = va - base
    if 0 <= o < len(data):
        t = data[o:o+80].split(b'\0')[0]
        if len(t) >= 4 and all(32 <= c < 127 for c in t): return t.decode()
for ins in md.disasm(data[s-base:e-base], s):
    note = ''
    m = re.search(r'rip \+ (0x[0-9a-f]+)\]', ins.op_str)
    if m:
        tgt = ins.address + ins.size + int(m.group(1), 16)
        st = cstr(tgt); note = f'  ; {tgt:#x}' + (f' "{st}"' if st else '')
    print(f'{ins.address:#x}: {ins.mnemonic:6s} {ins.op_str}{note}')
