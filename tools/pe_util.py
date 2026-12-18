"""Helpers for static analysis of bcr.exe (32-bit, fixed image base, no ASLR)."""
import os
import re
import struct

import pefile

# Set BCR_EXE to the game's bcr.exe if it is not in the default Steam folder.
EXE = os.environ.get("BCR_EXE", "C:/Program Files (x86)/Steam/steamapps/common/Bionic Commando Rearmed/bcr.exe")


class Image:
    def __init__(self, path=EXE):
        self.pe = pefile.PE(path, fast_load=True)
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        self.mem = self.pe.get_memory_mapped_image()
        self.sections = {s.Name.rstrip(b"\0").decode(): s for s in self.pe.sections}
        t = self.sections[".text"]
        self.text_lo = self.base + t.VirtualAddress
        self.text_hi = self.text_lo + t.Misc_VirtualSize

    def is_code(self, va):
        return self.text_lo <= va < self.text_hi

    def read(self, va, n):
        o = va - self.base
        return self.mem[o:o + n]

    def u32(self, va):
        return struct.unpack("<I", self.read(va, 4))[0]

    def cstr(self, va, maxlen=128):
        o = va - self.base
        if not (0 <= o < len(self.mem)):
            return None
        end = self.mem.find(b"\0", o, o + maxlen)
        if end < 0:
            return None
        s = self.mem[o:end]
        return s.decode("latin-1") if re.fullmatch(rb"[\x20-\x7e]+", s or b"") else None

    def section_range(self, name):
        s = self.sections[name]
        lo = self.base + s.VirtualAddress
        return lo, lo + s.Misc_VirtualSize

    def find_bytes(self, pattern):
        return [self.base + m.start() for m in re.finditer(re.escape(pattern), self.mem)]

    def reg_tables(self, min_len=3):
        """luaL_Reg-style arrays: runs of {const char* name, code* func} ending in {0,0}."""
        tables = []
        for sec in (".rdata", ".data"):
            lo, hi = self.section_range(sec)
            va = lo
            while va < hi - 8:
                run = []
                p = va
                while p < hi - 8:
                    name_ptr, fn = struct.unpack("<II", self.read(p, 8))
                    name = self.cstr(name_ptr) if not self.is_code(name_ptr) else None
                    if name and self.is_code(fn):
                        run.append((p, name, fn))
                        p += 8
                    else:
                        break
                if len(run) >= min_len:
                    tables.append(run)
                    va = p
                else:
                    va += 4
        return tables
