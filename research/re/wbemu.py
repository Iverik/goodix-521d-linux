"""Emulate Wbdi.dll SecWhiteEncrypt (0x180001830) under Unicorn.
usage: wbemu.py Wbdi.dll PSK_HEX [IV_RANDOM_HEX]"""
import sys, struct, pefile
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_HOOK_CODE, UC_HOOK_MEM_INVALID, UcError
from unicorn.x86_const import *

dll, psk = sys.argv[1], bytes.fromhex(sys.argv[2])
rnd = bytes.fromhex(sys.argv[3]) if len(sys.argv) > 3 else None
pe = pefile.PE(dll); base = pe.OPTIONAL_HEADER.ImageBase
img = pe.get_memory_mapped_image()
uc = Uc(UC_ARCH_X86, UC_MODE_64)
size = (len(img) + 0xfff) & ~0xfff
uc.mem_map(base, size); uc.mem_write(base, img)

STUB, HEAP, STACK, TEB, DATA = 0x70000000, 0x60000000, 0x50000000, 0x40000000, 0x30000000
for a, n in ((STUB, 0x10000), (HEAP, 0x1000000), (STACK, 0x100000), (TEB, 0x10000), (DATA, 0x10000)):
    uc.mem_map(a, n)
uc.mem_write(STUB, b'\xc3' * 0x10000)
uc.msr_write(0xC0000101, TEB)                     # GS base -> fake TEB
uc.mem_write(TEB + 0x30, struct.pack('<Q', TEB))   # self pointer
stubs = {}
i = 0
for e in pe.DIRECTORY_ENTRY_IMPORT:
    for imp in e.imports:
        a = STUB + 16 * i; i += 1
        stubs[a] = (imp.name or b'#%d' % imp.ordinal).decode()
        uc.mem_write(imp.address, struct.pack('<Q', a))

# logging helper: return 0 immediately
uc.mem_write(0x1800027a0, b'\x31\xc0\xc3')

heap_top = [HEAP]
def alloc(n):
    p = heap_top[0]; heap_top[0] += (n + 0x3f) & ~0xf; return p
rnd_used = []
def r(reg): return uc.reg_read(reg)
def on_stub(uc, addr, size, _):
    if addr not in stubs: return
    name = stubs[addr]; rcx, rdx, r8, r9 = r(UC_X86_REG_RCX), r(UC_X86_REG_RDX), r(UC_X86_REG_R8), r(UC_X86_REG_R9)
    ret = 0
    if name == 'malloc': ret = alloc(rcx)
    elif name == 'calloc': ret = alloc(rcx * rdx); uc.mem_write(ret, b'\0' * (rcx * rdx))
    elif name == 'realloc':
        ret = alloc(rdx)
        if rcx: uc.mem_write(ret, bytes(uc.mem_read(rcx, rdx)))
    elif name == 'free': ret = 0
    elif name == 'memset': uc.mem_write(rcx, bytes([rdx & 0xff]) * r8); ret = rcx
    elif name in ('CryptAcquireContextW', 'CryptReleaseContext'):
        if name == 'CryptAcquireContextW': uc.mem_write(rcx, struct.pack('<Q', 0x1234))
        ret = 1
    elif name == 'CryptGenRandom':
        n = rdx & 0xffffffff
        data = (rnd[:n] if rnd else bytes(n)).ljust(n, b'\0')
        rnd_used.append(n); uc.mem_write(r8, data); ret = 1
    elif name in ('GetCurrentThreadId', 'GetCurrentProcessId', 'timeGetTime', 'clock'): ret = 1
    elif name in ('_time64',): ret = 1700000000
    else:
        print('UNHANDLED import', name, hex(addr)); uc.emu_stop(); return
    print(f'  [{name}] -> {ret:#x}', file=sys.stderr)
    uc.reg_write(UC_X86_REG_RAX, ret)
uc.hook_add(UC_HOOK_CODE, on_stub, begin=STUB, end=STUB + 0x10000)
def bad(uc, access, addr, size, value, _):
    print(f'invalid mem access {access} at {addr:#x} rip={r(UC_X86_REG_RIP):#x}'); return False
uc.hook_add(UC_HOOK_MEM_INVALID, bad)
def spy(uc, addr, size, _):
    rcx, rdx, r8, r9 = r(UC_X86_REG_RCX), r(UC_X86_REG_RDX), r(UC_X86_REG_R8), r(UC_X86_REG_R9)
    rsp = r(UC_X86_REG_RSP); a5, a6 = struct.unpack('<QQ', uc.mem_read(rsp + 0x28, 16))
    if addr in (0x1800113a0, 0x180011390):
        print(f'SETKEY@{addr:#x} bits={r8} key={bytes(uc.mem_read(rdx, r8 // 8)).hex()}', file=sys.stderr)
    elif addr == 0x180011380:
        print(f'CBC mode={rdx} len={r8} iv={bytes(uc.mem_read(r9, 16)).hex()} in={bytes(uc.mem_read(a5, r8)).hex()}', file=sys.stderr)
for a in (0x1800113a0, 0x180011390, 0x180011380):
    uc.hook_add(UC_HOOK_CODE, spy, begin=a, end=a)

pin, pout, plen = DATA, DATA + 0x100, DATA + 0x80
uc.mem_write(pin, psk); uc.mem_write(plen, struct.pack('<I', 0x7f8))
from unicorn import UC_HOOK_MEM_WRITE
def wr(uc, access, addr, size, value, _):
    print(f'WRITE out+{addr-pout} size={size} rip={r(UC_X86_REG_RIP):#x}', file=sys.stderr)
uc.hook_add(UC_HOOK_MEM_WRITE, wr, begin=pout + 64, end=pout + 95)
def hm(uc, addr, size, _):
    if addr == 0x1800021a2:
        ipad = bytes(uc.mem_read(r(UC_X86_REG_R15), 64))
        print('HMAC key (ipad^0x36):', bytes(x ^ 0x36 for x in ipad).hex(), file=sys.stderr)
    else:
        print(f'HMAC update@{addr:#x} len={r(UC_X86_REG_R8)} data={bytes(uc.mem_read(r(UC_X86_REG_RDX), r(UC_X86_REG_R8))).hex()}', file=sys.stderr)
for a in (0x1800021a2, 0x180002136):
    uc.hook_add(UC_HOOK_CODE, hm, begin=a, end=a)
RET = STUB + 0xfff0
sp = STACK + 0x80000
uc.mem_write(sp, struct.pack('<Q', RET))
for reg, v in ((UC_X86_REG_RSP, sp), (UC_X86_REG_RCX, pin), (UC_X86_REG_RDX, len(psk)),
               (UC_X86_REG_R8, pout), (UC_X86_REG_R9, plen)):
    uc.reg_write(reg, v)
try:
    uc.emu_start(0x180001830, RET, count=50_000_000)
except UcError as e:
    print('emu error', e, hex(r(UC_X86_REG_RIP)))
n = struct.unpack('<I', uc.mem_read(plen, 4))[0]
print(f'rax={r(UC_X86_REG_RAX):#x} outlen={n} random bytes requested={rnd_used}')
print(bytes(uc.mem_read(pout, min(n, 0x7f8))).hex())
