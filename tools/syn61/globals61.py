"""Lift a .syn's machine variable list out of its delta_new.

6.1's delta_new has the same shape as 4.3's -- straight-line stores laying
out every variable, a tag beside each -- but the machine is packed (no
alignment) and has a kind 4.3 never had: a tag and an eight-byte double,
written with fldz/fstpl. So rather than reuse tools/module/globals.py's
replay, which refuses anything it does not know, this one records every
store into the block and leaves the reading of kinds to what the tags say.

usage: globals61.py <file.syn> [--dump]"""
import collections, re, sys
from synpe import Syn

FULL = {'ax': 'eax', 'al': 'eax', 'cx': 'ecx', 'cl': 'ecx', 'dx': 'edx', 'dl': 'edx',
        'bx': 'ebx', 'bl': 'ebx', 'si': 'esi', 'di': 'edi', 'bp': 'ebp'}
WIDTH = {'movl': 4, 'movw': 2, 'movb': 1, 'fstpl': 8, 'fstps': 4}


def whole(r):
    r = r.lstrip('%')
    return r if r.startswith('e') else FULL.get(r, r)


def find_delta_new(s):
    st = sorted(set(s.call_targets()) | set(s.text_refs_from_data()))
    b = st + [s.text_end]
    best = None
    for a, e in zip(b, b[1:]):
        if e - a < 8000:
            continue
        o = a - s.text_va
        n = tot = 0
        for i in s.att.disasm(s.text[o:e - s.text_va], a):
            tot += 1
            if i.mnemonic in ('movl', 'movw', 'movb') and ')' in i.op_str.split(',')[-1]:
                n += 1
        if tot > 2000 and (best is None or n > best[2]):
            best = (a, e, n)
    return best


MEM = re.compile(r'^(-?0x[0-9a-f]+|-?\d+)?\((%[a-z]+)\)$')


def replay(s, a, e):
    """Every store into the block, as {offset: (width, value)}, with values
    ('imm', n), ('fz',) for an x87 zero, ('addr', off) for a pointer into the
    block, ('alloc', k) for a call's result, or None if unknown. Stores
    through other bases are kept per base."""
    regs, pushes, nalloc = {}, [], 0
    regs['esi'] = None
    block = {}
    other = collections.defaultdict(dict)
    fpu = []
    unknown = collections.Counter()
    o = a - s.text_va
    for i in s.att.disasm(s.text[o:e - s.text_va], a):
        m, ops = i.mnemonic, i.op_str
        parts = [p.strip() for p in ops.split(', ')] if ops else []
        if m == 'retl':
            break
        if m == 'pushl':
            v = ('imm', int(ops[1:], 16) & 0xffffffff) if ops.startswith('$') else \
                regs.get(whole(ops)) if ops.startswith('%') else None
            pushes.append(v)
            continue
        if m == 'popl':
            v = pushes.pop() if pushes else None
            regs[whole(ops)] = v
            continue
        if m == 'calll':
            pushes = []
            nalloc += 1
            regs['ecx'] = regs['edx'] = None
            regs['eax'] = ('alloc', nalloc)
            continue
        if m == 'fldz':
            fpu.append(('fz',))
            continue
        if m in ('fld1',):
            fpu.append(('f1',))
            continue
        if m == 'xorl' and parts[0] == parts[1]:
            regs[whole(parts[0])] = ('imm', 0)
            continue
        if m == 'leal':
            mm = MEM.match(parts[0])
            if mm and mm.group(2) == '%esi':
                regs[whole(parts[1])] = ('addr', int(mm.group(1) or '0', 16))
            else:
                regs[whole(parts[1])] = None
            continue
        if m in WIDTH:
            if m.startswith('fst'):
                src, dst = None, parts[0]
                val = fpu.pop() if fpu else None
            else:
                src, dst = parts
                if dst.startswith('%'):
                    r = whole(dst)
                    if src.startswith('$'):
                        regs[r] = ('imm', int(src[1:], 16))
                    elif src.startswith('%'):
                        # esi takes the allocation once and keeps it
                        regs[r] = regs.get(whole(src))
                        if r == 'esi':
                            regs[r] = ('block',)
                    else:
                        regs[r] = ('load', src)
                    continue
                val = ('imm', int(src[1:], 16)) if src.startswith('$') else \
                    regs.get(whole(src)) if src.startswith('%') else None
            mm = MEM.match(dst)
            if not mm:
                unknown[m] += 1
                continue
            off = int(mm.group(1) or '0', 16)
            base = mm.group(2)
            w = WIDTH[m]
            if val and val[0] == 'imm':
                val = ('imm', val[1] & ((1 << (8 * w)) - 1) if w < 8 else val[1])
            if base == '%esi':
                block[off] = (w, val)
            else:
                bv = regs.get(whole(base))
                if bv and bv[0] == 'addr':
                    block[bv[1] + off] = (w, val)
                else:
                    other[(base, bv)][off] = (w, val)
            continue
        if m in ('cmpl', 'testl', 'je', 'jne', 'jmp', 'addl', 'nop', 'int3'):
            continue
        unknown[m] += 1
        if parts and parts[-1].startswith('%'):
            regs[whole(parts[-1])] = None
    return block, other, unknown


def signed16(v):
    return v - 0x10000 if v >= 0x8000 else v


def cells(block):
    """The variables, read off the tags: a two-byte store of a small negative
    constant is a tag, and what follows it up to the next tag is the value."""
    tags = sorted((off, signed16(v[1])) for off, (w, v) in block.items()
                  if w == 2 and v and v[0] == 'imm' and -20 <= signed16(v[1]) < 0)
    return tags


if __name__ == '__main__':
    s = Syn(sys.argv[1])
    a, e, _ = find_delta_new(s)
    block, other, unknown = replay(s, a, e)
    t = cells(block)
    print('delta_new %08x; stores into the block %d; other bases %d; unknown %s' % (
        a, len(block), len(other), dict(unknown)))
    print('tag values:', collections.Counter(v for _, v in t).most_common())
    # what width follows each tag, and how far to the next tag
    follow = collections.Counter()
    for (o1, v1), (o2, v2) in zip(t, t[1:]):
        nxt = block.get(o1 + 2)
        follow[(v1, nxt[0] if nxt else None, o2 - o1)] += 1
    for k, n in sorted(follow.items(), key=lambda kv: -kv[1])[:25]:
        print('  tag %3d  next store width %s  stride %4d : %d' % (k[0], k[1], k[2], n))
    print('first tag at 0x%x, last at 0x%x' % (t[0][0], t[-1][0]))
    for (base, bv), d in other.items():
        print('  other base', base, bv, len(d), 'stores, offsets', sorted(d)[:6])


def table(other, at):
    """One index table's entries, in order: what was stored through the
    pointer delta_new keeps at `at' in the block."""
    out = {}
    for (base, bv), d in other.items():
        if bv == ('load', '0x%x(%%esi)' % at):
            out.update(d)
    return [out[k][1] for k in sorted(out)]


def variables(block, other):
    """The declared list: (offset, kind, extra), in order of offset."""
    tags = dict(cells(block))
    kind = {-4: 'S', -6: 'W', -3: 'L', -5: 'D'}
    vs = [(o, kind[v], None) for o, v in tags.items()]
    c = table(other, 0x18)
    comps = []
    # each entry is (where, what kind of item, how many)
    for i in range(len(c) - 2):
        a, k, n = c[i], c[i + 1], c[i + 2]
        if a and a[0] == 'addr' and k and n and k[0] == 'imm' and n[0] == 'imm':
            comps.append((a[1], 'C', (k[1], n[1])))
    seen = set()
    for x in comps:
        if x[0] not in seen and x[0] not in tags:
            seen.add(x[0])
            vs.append(x)
    return sorted(vs)


def runs(vs):
    out = []
    for o, k, x in vs:
        if k == 'C':
            out.append('compound %d %d' % x)
        elif out and out[-1].split()[0] == k:
            n = int(out[-1].split()[1]) + 1
            out[-1] = '%s %d' % (k, n)
        else:
            out.append('%s 1' % k)
    names = {'S': 'short', 'W': 'word', 'L': 'long', 'D': 'double'}
    return [(names[l.split()[0]] + ' ' + l.split()[1]) if l.split()[0] in names else l for l in out]
