"""The lookup sets and dictionary actions in a 6.1 .syn, as
tools/module/sets.py's model and text.

6.1 packs both descriptors: a set's 0x24 bytes to 0x1e and an action's 0x28
to 0x22, the same fields in the same order. They are unpacked here to 4.3's
layout, which is what openevv's runtime reads (store at +4, statement at +8,
counts at +0xc/+0x10, key width at +0x18). The counts are data in 6.1, read
by the language's init; its copy of the descriptors overruns them into
whatever follows, which is not part of either table.

usage: sets61.py <syn> <tag> [out.sets]"""
import bisect, importlib.util, os, struct, sys
from synpe import Syn
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
E = os.environ.get('EVV_ETI61', os.path.join(ROOT, 'analysis', 'eti61'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
spec = importlib.util.spec_from_file_location('sets', os.path.join(ROOT, 'tools', 'module', 'sets.py'))
sets = importlib.util.module_from_spec(spec); spec.loader.exec_module(sets)

# (6.1 offset, width, 4.3 offset)
COMMON = [(0x00, 4, 0x00), (0x04, 4, 0x04), (0x08, 1, 0x08), (0x09, 4, 0x0c), (0x0d, 4, 0x10),
          (0x11, 4, 0x14), (0x15, 1, 0x18), (0x16, 4, 0x19), (0x1a, 2, 0x1e), (0x1c, 2, 0x20)]
SET = (0x1e, 0x24, COMMON)
ACT = (0x22, 0x28, COMMON + [(0x1e, 2, 0x22), (0x20, 2, 0x24)])


def unpack(raw, shape):
    n61, n43, fields = shape
    out = bytearray(n43)
    used = sum(w for _o, w, _p in fields)
    assert used == n61, (used, n61)
    for o, w, p in fields:
        out[p:p + w] = raw[o:o + w]
    return bytes(out)


def init_code(s):
    """The language's init: it names the dictionary file."""
    for name, sva, data in s.secs:
        i = data.find(b'.ddl\0')
        if i >= 0:
            st = data.rfind(b'\0', 0, i) + 1
            # a pointer to the name is stored just before it
            nm = sva + st
            while s.read(nm - 4, 4) != struct.pack('<I', nm) and nm < sva + i:
                nm += 1
            ptr = nm - 4
            code = [a for a, v in s.relocs.items() if v == ptr and s.in_text(a)]
            return code[0], s.read(nm, i + 4 - (nm - sva)).decode('latin1')
    raise SystemExit('no dictionary name')


def installs(s, at):
    """(slot, address) for each store a *_dict_new writes, from its first
    `movl $x, (%eax)'."""
    out = []
    for i in s.att.disasm(s.read(at, 0x8000), at):
        if i.mnemonic == 'movl' and i.op_str.startswith('$') and i.op_str.endswith('(%eax)'):
            v, d = i.op_str.split(', ')
            d = d[:-6]
            out.append(((int(d, 0) if d else 0) // 4, int(v[1:], 16)))
        elif i.mnemonic == 'retl':
            break
    return out


def model(s):
    code, dictfile = init_code(s)
    ins = list(s.att.disasm(s.read(code - 0x80, 0x140), code - 0x80))
    # the counts: movw <data>, %ax ; movw %ax, 0x93(%esi) is the set count, 0x99 the action count
    cnt = {}
    for a, b in zip(ins, ins[1:]):
        if a.mnemonic == 'movw' and a.op_str.endswith(', %ax') and b.op_str.startswith('%ax, 0x'):
            cnt[int(b.op_str.split(', ')[1].split('(')[0], 16)] = struct.unpack('<h', s.read(int(a.op_str.split(',')[0], 16), 2))[0]
        if a.mnemonic == 'movl' and a.op_str.startswith('$') and b.op_str and '0x8e(' in a.op_str:
            pass
    nsets, nacts = cnt[0x93], cnt[0x99]
    # the descriptor copies: push <src>; push %eax; call memcpy, after the
    # allocation stored at 0x28 (sets) and 0x2c (actions)
    src = {}
    last_store = None
    for i in ins:
        if i.mnemonic == 'movl' and i.op_str.startswith('%eax, 0x') and i.op_str.endswith('(%esi)'):
            last_store = int(i.op_str.split(', ')[1][:-6], 16)
        if i.mnemonic == 'pushl' and i.op_str.startswith('$0x') and last_store in (0x28, 0x2c):
            src.setdefault(last_store, int(i.op_str[1:], 16))
    streams_at = [int(i.op_str.split(',')[0][1:], 16) for i in ins
                  if i.mnemonic == 'movl' and i.op_str.startswith('$') and '0x8e(%esi)' in i.op_str][0]
    streams = []
    a = streams_at
    while a in s.relocs:
        b = s.read(s.relocs[a], 64); streams.append(b[:b.index(0)].decode('latin1')); a += 4
    streams.append(dictfile)      # 4.3 lists the dictionary as the last stream
    set_table = b''.join(unpack(s.read(src[0x28] + k * SET[0], SET[0]), SET) for k in range(nsets))
    act_table = b''.join(unpack(s.read(src[0x2c] + k * ACT[0], ACT[0]), ACT) for k in range(nacts))
    # the two *_dict_new: an allocation of 4 * count, then the stores
    named = sorted(set(s.relocs.values()))
    def store(n):
        for a, v in s.relocs.items():
            if s.in_text(a) and s.read(a - 2, 2) == b'\xc7\x00':
                got = installs(s, a - 2)
                if len(got) == n and sorted(k for k, _ in got) == list(range(n)):
                    yield got
    out = {}
    for key, n in (('sets', nsets), ('acts', nacts)):
        cands = list(store(n))
        if len(cands) != 1:
            raise SystemExit('%s: %d candidate installers' % (key, len(cands)))
        got = sorted(cands[0])
        lo = min(v for _k, v in got)
        hi = max(v for _k, v in got)
        end = named[bisect.bisect_right(named, hi)]
        out[key] = {'store': s.read(lo, end - lo),
                    'at': [(k, '%s_%x' % (key[:-1], v), v - lo) for k, v in got]}
    return {'set_table': set_table, 'act_table': act_table, 'sets': out['sets'],
            'acts': out['acts'], 'streams': streams, 'dictfile': dictfile,
            'link': link_numbers(s, code)}


def link_numbers(s, code):
    """What link_new allocates, as tools/module/sets.py's `link' line has it:
    the fence's room (a byte at 0x70), its three buffers (the three mallocs
    after it), the statement types (a byte at 0x89), and the room for the set
    and action tables. 6.1 allocates those packed, 0x1e a set and 0x22 an
    action; openevv holds them unpacked, 0x24 and 0x28, so the room is the
    same count of the wider ones."""
    ins = list(s.att.disasm(s.read(code - 0x180, 0x300), code - 0x180))
    got = {}
    pushes = []
    imm = {}
    for k, i in enumerate(ins):
        o = i.op_str
        if i.mnemonic == 'movb' and o.endswith(', 0x70(%esi)'):
            got['fence_room'] = int(o.split(',')[0][1:], 16)
        elif i.mnemonic == 'pushl' and o.startswith('$') and 'statements' not in got:
            # The first of the three is pushed before the fence's room is
            # stored, so the three are the last before the statement count.
            pushes.append(int(o[1:], 16))
        elif i.mnemonic == 'movb' and o.endswith(', 0x89(%esi)'):
            got['statements'] = int(o.split(',')[0][1:], 16)
            got['chars'], got['index'], got['marks'] = pushes[-3:]
        elif i.mnemonic == 'movl' and o.startswith('$') and o.split(', ')[1].startswith('%e'):
            imm[o.split(', ')[1]] = int(o.split(',')[0][1:], 16)
        elif i.mnemonic == 'pushl' and o.startswith('%e') and o in imm and \
                any(x.mnemonic == 'calll' and x.op_str.startswith('*')
                    for x in ins[k + 1:k + 8]):
            # An allocation of a size held in a register, the set table's and
            # then the action table's; the same register is pushed again for
            # the copy that follows, so only the first of each counts.
            n = imm[o]
            if 'set_room' not in got and n % 0x1e == 0 and 'statements' in got:
                got['set_room'] = n // 0x1e * 0x24
            elif 'set_room' in got and 'act_room' not in got and n % 0x22 == 0:
                got['act_room'] = n // 0x22 * 0x28
    want = ('fence_room', 'chars', 'index', 'marks', 'statements', 'set_room', 'act_room')
    missing = [w for w in want if w not in got]
    if missing:
        raise SystemExit('link_new: no %s' % ', '.join(missing))
    return {w: got[w] for w in want}


if __name__ == '__main__':
    syn, tag = sys.argv[1], sys.argv[2]
    s = Syn(os.path.join(E, syn + '.syn'))
    m = model(s)
    p = sys.argv[3] if len(sys.argv) > 3 else os.path.join('out', '%s.sets' % tag)
    sets.write_text(m, p, tag)
    print('link', m['link'])
    print('%s: %d sets (%d bytes of entries), %d actions (%d bytes), streams %s, dictionary %s -> %s' % (
        syn, len(m['set_table']) // 0x24, len(m['sets']['store']), len(m['act_table']) // 0x28,
        len(m['acts']['store']), m['streams'], m['dictfile'], p))
