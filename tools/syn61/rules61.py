"""Find the rule functions in a .syn: every function that calls _setjmp3
(through its import thunk) and then the 6-argument ventproc."""
import struct, sys, collections
from synpe import Syn

def setjmp_thunks(s):
    iat = set()
    for d in s.pe.DIRECTORY_ENTRY_IMPORT:
        for imp in d.imports:
            if imp.name and b'setjmp' in imp.name:
                iat.add(imp.address)
    out = set()
    t = s.text
    for o in range(len(t) - 6):
        if t[o] == 0xFF and t[o+1] == 0x25 and struct.unpack_from('<I', t, o+2)[0] in iat:
            out.add(s.text_va + o)
    return out

def rules(s):
    th = setjmp_thunks(s)
    t = s.text
    starts = []
    for o in range(len(t) - 5):
        if t[o] == 0xE8:
            tgt = s.text_va + o + 5 + struct.unpack_from('<i', t, o+1)[0]
            if tgt in th:
                # back to the prologue: push ebp; mov ebp,esp
                p = t.rfind(b'\x55\x8b\xec', max(0, o - 64), o)
                if p >= 0:
                    starts.append(s.text_va + p)
    # ventproc: the most common call target in the 40 bytes after setjmp
    return sorted(set(starts)), th

if __name__ == '__main__':
    for p in sys.argv[1:]:
        s = Syn(p)
        r, th = rules(s)
        print('%-8s rules %5d  setjmp thunks %s' % (p.replace(chr(92), '/').split('/')[-1], len(r), ['%x' % x for x in th]))
