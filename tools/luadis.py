"""Lua 5.1 bytecode disassembler for Bionic Commando Rearmed .luac files.

The game's Lua uses a 4-byte float lua_Number. Output is an annotated listing
(constants, locals and upvalues resolved) good enough to read the logic.

usage: python -I luadis.py file.luac [more.luac ...]  (writes file.lua.txt next to each)
"""
import struct
import sys

OPS = ["MOVE", "LOADK", "LOADBOOL", "LOADNIL", "GETUPVAL", "GETGLOBAL", "GETTABLE", "SETGLOBAL",
       "SETUPVAL", "SETTABLE", "NEWTABLE", "SELF", "ADD", "SUB", "MUL", "DIV", "MOD", "POW", "UNM",
       "NOT", "LEN", "CONCAT", "JMP", "EQ", "LT", "LE", "TEST", "TESTSET", "CALL", "TAILCALL",
       "RETURN", "FORLOOP", "FORPREP", "TFORLOOP", "SETLIST", "CLOSE", "CLOSURE", "VARARG",
       "TFORJMP", "TFORCALL"]  # 38/39: GRIN additions (generic-for call + jump back)
ARITH = {"ADD": "+", "SUB": "-", "MUL": "*", "DIV": "/", "MOD": "%", "POW": "^"}


class Reader:
    def __init__(self, data):
        self.d, self.p = data, 0

    def take(self, n):
        b = self.d[self.p:self.p + n]
        self.p += n
        return b

    def u8(self):
        return self.take(1)[0]

    def i32(self):
        return struct.unpack("<i", self.take(4))[0]

    def num(self):
        return struct.unpack("<f", self.take(4))[0]

    def string(self):
        n = struct.unpack("<I", self.take(4))[0]
        return None if n == 0 else self.take(n)[:-1].decode("latin-1")


class Proto:
    pass


def read_proto(r):
    f = Proto()
    f.source = r.string()
    f.line, f.lastline = r.i32(), r.i32()
    f.nups, f.nparams, f.vararg, f.maxstack = r.u8(), r.u8(), r.u8(), r.u8()
    f.code = [struct.unpack("<I", r.take(4))[0] for _ in range(r.i32())]
    f.consts = []
    for _ in range(r.i32()):
        t = r.u8()
        if t == 0:
            f.consts.append(None)
        elif t == 1:
            f.consts.append(bool(r.u8()))
        elif t == 3:
            f.consts.append(r.num())
        elif t == 4:
            f.consts.append(r.string())
        else:
            raise ValueError(f"bad constant type {t}")
    f.protos = [read_proto(r) for _ in range(r.i32())]
    f.lines = [r.i32() for _ in range(r.i32())]
    f.locals = [(r.string(), r.i32(), r.i32()) for _ in range(r.i32())]
    f.upvals = [r.string() for _ in range(r.i32())]
    return f


def const_str(v):
    if isinstance(v, str):
        return repr(v)
    if isinstance(v, float):
        return f"{v:g}"
    return str(v).lower() if isinstance(v, bool) else "nil"


def reg_name(f, reg, pc):
    """Name of the local variable living in register `reg` at `pc`, if any."""
    active = [name for name, s, e in f.locals if s <= pc < e]
    return active[reg] if reg < len(active) else f"r{reg}"


def rk(f, x, pc):
    return const_str(f.consts[x & 0xFF]) if x & 0x100 else reg_name(f, x, pc)


def disasm(f, out, path="main", depth=0):
    ind = "  " * depth
    params = [reg_name(f, i, 0) for i in range(f.nparams)]
    out.append(f"{ind}function {path}({', '.join(params)}{', ...' if f.vararg else ''})"
               f"  -- line {f.line}, upvals {f.upvals}")
    for pc, ins in enumerate(f.code):
        op = OPS[ins & 0x3F]
        a = (ins >> 6) & 0xFF
        c = (ins >> 14) & 0x1FF
        b = (ins >> 23) & 0x1FF
        bx = ins >> 14
        sbx = bx - 131071
        R = lambda x: reg_name(f, x, pc)
        K = lambda x: const_str(f.consts[x])
        if op == "MOVE":
            s = f"{R(a)} = {R(b)}"
        elif op == "LOADK":
            s = f"{R(a)} = {K(bx)}"
        elif op == "LOADBOOL":
            s = f"{R(a)} = {bool(b)}" + ("; skip" if c else "")
        elif op == "LOADNIL":
            s = f"{', '.join(R(i) for i in range(a, b + 1))} = nil"
        elif op == "GETUPVAL":
            s = f"{R(a)} = upval[{f.upvals[b] if b < len(f.upvals) else b}]"
        elif op == "SETUPVAL":
            s = f"upval[{f.upvals[b] if b < len(f.upvals) else b}] = {R(a)}"
        elif op == "GETGLOBAL":
            s = f"{R(a)} = {f.consts[bx]}"
        elif op == "SETGLOBAL":
            s = f"{f.consts[bx]} = {R(a)}"
        elif op == "GETTABLE":
            s = f"{R(a)} = {R(b)}[{rk(f, c, pc)}]"
        elif op == "SETTABLE":
            s = f"{R(a)}[{rk(f, b, pc)}] = {rk(f, c, pc)}"
        elif op == "NEWTABLE":
            s = f"{R(a)} = {{}}"
        elif op == "SELF":
            s = f"{R(a + 1)} = {R(b)}; {R(a)} = {R(b)}[{rk(f, c, pc)}]  -- method"
        elif op in ARITH:
            s = f"{R(a)} = {rk(f, b, pc)} {ARITH[op]} {rk(f, c, pc)}"
        elif op in ("UNM", "NOT", "LEN"):
            s = f"{R(a)} = {dict(UNM='-', NOT='not ', LEN='#')[op]}{R(b)}"
        elif op == "CONCAT":
            s = f"{R(a)} = {' .. '.join(R(i) for i in range(b, c + 1))}"
        elif op == "JMP":
            s = f"goto {pc + 1 + sbx}"
        elif op in ("EQ", "LT", "LE"):
            sym = dict(EQ="==", LT="<", LE="<=")[op]
            s = f"if ({rk(f, b, pc)} {sym} {rk(f, c, pc)}) ~= {bool(a)} then skip"
        elif op == "TEST":
            s = f"if {'not ' if c else ''}{R(a)} then skip"
        elif op == "TESTSET":
            s = f"if {'' if c else 'not '}{R(b)} then {R(a)} = {R(b)} else skip"
        elif op in ("CALL", "TAILCALL"):
            args = "..." if b == 0 else ", ".join(R(i) for i in range(a + 1, a + b))
            rets = "" if c == 1 else ("... = " if c == 0 else ", ".join(R(i) for i in range(a, a + c - 1)) + " = ")
            s = f"{'return ' if op == 'TAILCALL' else ''}{rets}{R(a)}({args})"
        elif op == "RETURN":
            s = "return " + ("..." if b == 0 else ", ".join(R(i) for i in range(a, a + b - 1)))
        elif op == "FORPREP":
            s = f"for {R(a + 3)} = {R(a)}, {R(a + 1)}, {R(a + 2)} (end at {pc + 1 + sbx})"
        elif op == "FORLOOP":
            s = f"next for -> {pc + 1 + sbx}"
        elif op == "TFORLOOP":
            s = f"{', '.join(R(a + 3 + i) for i in range(c))} = {R(a)}({R(a + 1)}, {R(a + 2)}); loop"
        elif op == "SETLIST":
            s = f"{R(a)}[...] = {b} values"
        elif op == "CLOSE":
            s = f"close upvals >= {R(a)}"
        elif op == "CLOSURE":
            s = f"{R(a)} = closure proto[{bx}]"
        elif op == "TFORCALL":
            s = f"for-in step: call {R(a)} (iterator), {c} vars"
        elif op == "TFORJMP":
            s = f"for-in: loop back to {pc + 1 + sbx} while not done"
        elif op == "VARARG":
            s = f"{R(a)}.. = ..."
        else:
            s = op
        line = f.lines[pc] if pc < len(f.lines) else "?"
        out.append(f"{ind}  [{pc:3}] L{line:<4} {op:9} {s}")
    for i, p in enumerate(f.protos):
        # name nested protos after the field they get stored in, when obvious
        name = f"{path}/proto{i}"
        for pc, ins in enumerate(f.code):
            if OPS[ins & 0x3F] == "CLOSURE" and ins >> 14 == i:
                a = (ins >> 6) & 0xFF
                for nxt in f.code[pc + 1:pc + 1 + 4 + p.nups]:
                    if OPS[nxt & 0x3F] == "SETTABLE" and ((nxt >> 14) & 0x1FF) == a and (nxt >> 23) & 0x100:
                        name = str(f.consts[(nxt >> 23) & 0xFF])
                        break
                    if OPS[nxt & 0x3F] == "SETGLOBAL" and ((nxt >> 6) & 0xFF) == a:
                        name = str(f.consts[nxt >> 14])
                        break
        out.append("")
        disasm(p, out, name, depth + 1)


def main():
    for path in sys.argv[1:]:
        data = open(path, "rb").read()
        assert data[:5] == b"\x1bLuaQ", "not Lua 5.1 bytecode"
        r = Reader(data)
        r.take(12)
        out = []
        disasm(read_proto(r), out)
        dst = path.rsplit(".", 1)[0] + ".lua.txt"
        open(dst, "w", encoding="utf-8").write("\n".join(out) + "\n")
        print(f"{path} -> {dst} ({len(out)} lines)")


if __name__ == "__main__":
    main()
