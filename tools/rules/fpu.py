"""The x87 operations a rule can make, one `fpu' op each.

ETI-Eloquence 6.1 compiled its rules with doubles in them: variables of a
double kind, constants, and comparisons branched on. The machine is modelled
as the x87 is, eight registers deep and worked in long double, and each
operation here is one x87 instruction, named the way Intel names it. A name
says what it does to the stack; its class says what follows it:

    m64 m32 i32 i16   a place to read or write, of that type
    k                 a double constant, as its bits
    s                 a stack register, st(i)
    n                 nothing

Arithmetic comes in eight forms: against a double, a float, a long or a short
in memory, against a constant, st(0) op st(i) into st(0) (`0'), st(i) op st(0)
into st(i) (`to'), and the same popping (`p'). `sub' is the destination less
the source and `subr' the other way round, and the same for `div' and `divr'.

The list is the bytecode's numbering, so it only ever grows at the end.
"""

ARITH = ("add", "mul", "sub", "subr", "div", "divr")

OPS = []
OPS += [("ld", "m64"), ("ldf", "m32"), ("ldi", "i32"), ("ldh", "i16"),
        ("ldk", "k"), ("ldz", "n"), ("ld1", "n"), ("ldst", "s")]
OPS += [("st", "m64"), ("stp", "m64"), ("stf", "m32"), ("stpf", "m32"),
        ("sti", "i32"), ("stpi", "i32"), ("sth", "i16"), ("stph", "i16"),
        ("stst", "s"), ("stpst", "s"), ("stparg", "s")]
for _a in ARITH:
    OPS += [(_a, "m64"), (_a + "f", "m32"), (_a + "i", "i32"),
            (_a + "h", "i16"), (_a + "k", "k"), (_a + "0", "s"),
            (_a + "to", "s"), (_a + "p", "s")]
for _c in ("com", "comp"):
    OPS += [(_c, "m64"), (_c + "f", "m32"), (_c + "i", "i32"),
            (_c + "h", "i16"), (_c + "k", "k"), (_c + "st", "s")]
OPS += [("compp", "n"), ("tst", "n"), ("chs", "n"), ("abs", "n"),
        ("xch", "s"), ("sahf", "n"), ("toint", "n")]
# Three of the C library's, which a rule calls with its doubles in the
# argument area and which answer on the stack: exp(x), log(x), pow(x, y).
OPS += [("exp", "n"), ("log", "n"), ("pow", "n")]

CLASS = dict(OPS)
CODE = {name: i for i, (name, _c) in enumerate(OPS)}
NAME = [name for name, _c in OPS]

# What a memory class reads or writes: its width in bytes, and how.
WIDTH = {"m64": 8, "m32": 4, "i32": 4, "i16": 2}


def c_enum():
    """The numbering as C, for src/delta/delta_fpu.h."""
    lines = ["    FPU_%s," % n.upper() for n in NAME]
    return "enum {\n" + "\n".join(lines) + "\n    FPU_COUNT\n};\n"


if __name__ == "__main__":
    print(c_enum(), end="")
