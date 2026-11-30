"""Reading an Eloquence 6.1 .syn: a linked, stripped PE that holds the Delta
runtime and one language's compiled rules. What IBM's objects gave the lifters
by name -- where a function starts, what a call reaches, what an address
operand points at -- has to be recovered here from the code itself and the
base relocations."""
import bisect, collections, struct
import pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_32, CS_OPT_SYNTAX_ATT


class Syn:
    def __init__(self, path):
        self.path = path
        pe = self.pe = pefile.PE(path)
        self.base = pe.OPTIONAL_HEADER.ImageBase
        self.secs = []
        for s in pe.sections:
            name = s.Name.rstrip(b'\0').decode()
            va = self.base + s.VirtualAddress
            data = s.get_data()
            size = max(s.Misc_VirtualSize, len(data))
            data = data[:size] + b'\0' * (size - len(data))
            self.secs.append((name, va, data))
        t = [s for s in self.secs if s[0] == '.text'][0]
        self.text_va, self.text = t[1], t[2]
        self.text_end = self.text_va + len(self.text)
        # every place an absolute address sits, and what it holds
        self.relocs = {}
        for blk in getattr(pe, 'DIRECTORY_ENTRY_BASERELOC', []):
            for e in blk.entries:
                if e.type == 3:
                    va = self.base + e.rva
                    self.relocs[va] = self.u32(va)
        self.md = Cs(CS_ARCH_X86, CS_MODE_32)
        self.md.detail = False
        self.att = Cs(CS_ARCH_X86, CS_MODE_32)
        self.att.syntax = CS_OPT_SYNTAX_ATT

    def sec_of(self, va):
        for name, sva, data in self.secs:
            if sva <= va < sva + len(data):
                return name, sva, data
        return None

    def read(self, va, n):
        s = self.sec_of(va)
        if s is None:
            return None
        o = va - s[1]
        return s[2][o:o + n]

    def u32(self, va):
        b = self.read(va, 4)
        return struct.unpack('<I', b)[0] if b and len(b) == 4 else None

    def in_text(self, va):
        return self.text_va <= va < self.text_end

    def insn(self, va, att=False):
        o = va - self.text_va
        md = self.att if att else self.md
        for i in md.disasm(self.text[o:o + 16], va, 1):
            return i
        return None

    def call_targets(self):
        """Every direct call's target, with how many places call it."""
        c = collections.Counter()
        t = self.text
        for o in range(len(t) - 5):
            if t[o] == 0xE8:
                tgt = self.text_va + o + 5 + struct.unpack_from('<i', t, o + 1)[0]
                if self.in_text(tgt):
                    c[tgt] += 1
        # The scan reads every 0xE8 byte as a call, so a stray one can name an
        # address inside a function. Code never starts a function straight
        # after a five-byte call, which returns there, so a target reached once
        # and sitting just after one is that kind of accident (chs 1003301c,
        # the return from rule_10033005's own setjmp).
        for tgt in [a for a, n in c.items() if n == 1]:
            o = tgt - self.text_va
            if o >= 5 and t[o - 5] == 0xE8:
                del c[tgt]
        return c

    def text_refs_from_data(self):
        """Code addresses held in data: function pointers and tables."""
        out = collections.Counter()
        for at, v in self.relocs.items():
            if not self.in_text(at) and self.in_text(v):
                out[v] += 1
        return out
