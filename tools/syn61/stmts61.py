"""The statement table in a 6.1 .syn, as tools/module/link.py's model.

4.3's 0x40-byte entry is packed to 0x39 in 6.1 (u1c, the fourth mark byte
and u3c shrank to what they hold), and its 0x18-byte field record to 0x15,
each array aligned to eight. The readers and writers are the same code as
4.3's, so link.py's own matchers read them. 6.1 declares nine types: F0 is
gone.

usage: stmts61.py <syn> <tag> [out.statements]"""
import bisect, importlib.util, os, sys
from synpe import Syn
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
E = os.environ.get('EVV_ETI61', os.path.join(ROOT, 'analysis', 'eti61'))
spec = importlib.util.spec_from_file_location('link', os.path.join(ROOT, 'tools', 'module', 'link.py'))
link = importlib.util.module_from_spec(spec); spec.loader.exec_module(link)

ENTRY = [(0x00, 4, 'name'), (0x04, 4, 'fields'), (0x08, 4, 'get'), (0x0c, 4, 'put'),
         (0x10, 4, 'variants'), (0x14, 4, 'deflt'), (0x18, 4, 'u18'), (0x1c, 1, 'u1c'),
         (0x1d, 4, 'nfields'), (0x21, 4, 'length'), (0x25, 4, 'stride'), (0x29, 4, 'varlen'),
         (0x2d, 4, 'whole'), (0x31, 3, 'marks'), (0x34, 4, 'u38'), (0x38, 1, 'u3c')]
AT43 = {o: o43 for (o, _w, _n), o43 in zip(ENTRY, (0, 4, 8, 0xc, 0x10, 0x14, 0x18, 0x1c, 0x20,
                                                     0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c))}
SIZE, FIELD = 0x39, 0x15


class Code:
    """Just what link.py's matchers ask of an object, over a .syn."""
    def __init__(self, s):
        self.s = s
        self.section = {1: None}
        self.symbol = {}
        self.reloc = {}

    def sym(self, va):
        name = 'f_%x' % va
        self.symbol[name] = (name, 0)
        self.section[name] = self.s.read(va, 64)
        return name


def setter(s, va):
    """(width, offset) for a writer: load (%eax) at some width, store it
    at disp(%ecx), in either order of the two argument loads."""
    ins = [(i.mnemonic, i.op_str) for i in s.att.disasm(s.read(va, 32), va)][:5]
    if [m for m, _ in ins[:5]] == ['movl', 'fldl', 'movl', 'fstpl', 'retl']             and ins[0][1] == '8(%esp), %eax' and ins[1][1] == '(%eax)'             and ins[2][1] == '4(%esp), %eax' and ins[3][1].endswith('(%eax)'):
        d = ins[3][1][:-len('(%eax)')]
        return 8, int(d, 0) if d else 0
    args = sorted(ins[:2])
    if args != [('movl', '4(%esp), %ecx'), ('movl', '8(%esp), %eax')]:
        return None
    W = {'movl': 4, 'movw': 2, 'movb': 1}
    (lm, lo), (sm, so), (rm, _r) = ins[2], ins[3], ins[4]
    if rm != 'retl' or lm != sm or lm not in W or not lo.startswith('(%eax), %'):
        return None
    dst = so.split(', ')[1]
    if not dst.endswith('(%ecx)'):
        return None
    d = dst[:-len('(%ecx)')]
    return W[lm], int(d, 0) if d else 0


def find(s):
    for name, sva, data in s.secs:
        i = data.find(b'char_count\0')
        if i >= 0:
            h = sva + i
            return [a for a, v in s.relocs.items() if v == h][0]


def cstr(s, a):
    b = s.read(a, 256)
    return b[:b.index(0)].decode('latin1')


def model(s):
    base = find(s)
    named = sorted(set(v for v in s.relocs.values()))
    def extent(a):
        i = bisect.bisect_right(named, a)
        return named[i] - a
    code = Code(s)
    stmts = []
    at = base
    while at in s.relocs:
        r = {}
        for o, w, n in ENTRY:
            raw = s.read(at + o, w)
            r[n] = list(raw) + [0] if n == 'marks' else int.from_bytes(raw, 'little')
        e = {'name': cstr(s, r['name'])}
        for k in ('u18', 'u1c', 'nfields', 'length', 'stride', 'varlen', 'whole', 'u38', 'u3c'):
            e[k] = r[k]
        e['marks'] = r['marks']
        e['field'] = []
        for k in range(e['nfields']):
            fa = r['fields'] + k * FIELD
            f = {}
            nm, fmt, vals = s.u32(fa), s.u32(fa + 4), s.u32(fa + 8)
            f['name'] = cstr(s, nm) if nm else None
            f['format'] = cstr(s, fmt) if fmt else None
            f['u0c'] = s.u32(fa + 0xc)
            nvalues = int.from_bytes(s.read(fa + 0x10, 2), 'little')
            f['kind'] = int.from_bytes(s.read(fa + 0x12, 2), 'little', signed=True)
            # 6.1's double is -5, which is openevv's fixed ten-thousandths;
            # a real double is -7 here (DK_DOUBLE in src/delta/delta.h).
            if f['kind'] == -5:
                f['kind'] = -7
            f['flag'] = s.read(fa + 0x14, 1)[0]
            g = s.u32(r['get'] + 4 * k)
            f['read'] = link.accessor_offset(code, code.sym(g))
            if f['read'] is None:
                raise ValueError('%s.%d: reader at %x is not plain' % (e['name'], k, g))
            p = s.u32(r['put'] + 4 * k)
            if p:
                sh = setter(s, p)
                if sh is None:
                    raise ValueError('%s.%d: writer at %x is not plain' % (e['name'], k, p))
                f['write'] = (sh[1], sh[0])
            else:
                f['write'] = None
            if vals:
                f['values'] = [cstr(s, s.u32(vals + 4 * j)) if s.u32(vals + 4 * j) else None
                               for j in range(nvalues)]
            else:
                f['values'] = None
                if nvalues:
                    f['nvalues'] = nvalues
            e['field'].append(f)
        e['fresh'] = s.read(r['deflt'], e['length'])
        e['variants'] = s.read(r['variants'], extent(r['variants'])) if r['variants'] else None
        stmts.append(e)
        at += SIZE
    # what viasizes writes: immediate moves into the table
    sizes = []
    refs = sorted(a for a, v in s.relocs.items() if base <= v < at and s.in_text(a)
                  and (v - base) % SIZE in (0x25, 0x29))
    if refs:
        # the function begins with a push of an immediate and its decode
        # reaches the first store exactly
        for start in range(refs[0] - 12, refs[0]):
            ins = list(s.att.disasm(s.read(start, 80), start))
            if ins and ins[0].mnemonic == 'pushl' and ins[0].op_str.startswith('$')                     and any(i.address == refs[0] - 1 for i in ins):
                break
        else:
            raise ValueError('viasizes not found')
        held, acc = [], None
        for i in ins:
            if i.mnemonic == 'pushl' and i.op_str.startswith('$'):
                held.append(int(i.op_str[1:], 0))
            elif i.mnemonic == 'popl' and i.op_str == '%eax':
                acc = held.pop()
            elif i.mnemonic == 'movl' and i.op_str.startswith('%eax, 0x'):
                off = int(i.op_str.split(', ')[1], 16) - base
                sizes.append((off // SIZE, AT43[off % SIZE], acc))
            elif i.mnemonic == 'retl':
                break
            else:
                raise ValueError('viasizes: %s %s' % (i.mnemonic, i.op_str))
    return stmts, sizes


if __name__ == '__main__':
    syn, tag = sys.argv[1], sys.argv[2]
    s = Syn(os.path.join(E, syn + '.syn'))
    stmts, sizes = model(s)
    link.NSTMT = len(stmts)
    out = sys.argv[3] if len(sys.argv) > 3 else os.path.join('out', '%s.statements' % tag)
    n = link.write_text(stmts, sizes, out, tag)
    print('%s: %d statement types, %d fields; sizes %s -> %s' % (syn, len(stmts), n, sizes, out))
