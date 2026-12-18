"""Print disassembly of a function in bcr.exe up to the first ret (or n instructions)."""
import sys
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
sys.path.insert(0, '.')
from pe_util import Image

img = Image()
md = Cs(CS_ARCH_X86, CS_MODE_32)


def dis(va, maxn=80, stop_at_ret=True):
    out = []
    code = img.read(va, maxn * 15)
    for ins in md.disasm(code, va):
        out.append(f"  {ins.address:08x}: {ins.bytes.hex():<20} {ins.mnemonic} {ins.op_str}")
        if len(out) >= maxn or (stop_at_ret and ins.mnemonic in ('ret', 'retn')):
            break
    return "\n".join(out)


if __name__ == '__main__':
    for a in sys.argv[1:]:
        print(f"== {a}")
        print(dis(int(a, 16)))
