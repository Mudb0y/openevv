"""Name 6.1's runtime functions from the paired rules of every shared language.

A 4.3 rule's calls are names (with the ZZ thunks expanded into the calls they
make, since 6.1 inlined them); a 6.1 rule's are addresses. In a pair, a name
called k times and an address called k times, each the only one in its rule
with that count, are a vote that they are the same function. Votes from all
eight languages are pooled, by the shared runtime's signature, so an address
in enu.syn and one in ita.syn that are the same function vote together.
Confident names are then taken out and the voting is run again.

usage: names.py [out.json]"""
import collections, glob, json, os, re, struct, sys
from synpe import Syn
from rules61 import rules

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
E = os.environ.get('EVV_ETI61', os.path.join(ROOT, 'analysis', 'eti61'))
LANGS = [('itit', 'ita'), ('enus', 'enu'), ('engb', 'eng'), ('dede', 'deu'),
         ('eses', 'esp'), ('esus', 'esm'), ('frfr', 'fra'), ('frca', 'frc')]


def calls43(tag):
    """Each rule's calls, in order, as names."""
    out = {}
    for f in sorted(glob.glob(os.path.join(ROOT, 'lang', tag, 'rules', '*.dr'))):
        name = None
        for line in open(f, encoding='utf-8'):
            if line.startswith('rule '):
                name = line.split()[1]
                out[name] = []
                continue
            m = re.match(r'\s+call (\S+)', line)
            if m and name:
                out[name].append(m.group(1))
    return out


def family(calls, z, depth=0):
    """A thunk as the run of runtime calls it makes, which is what 6.1 made
    into one function of its own."""
    got = []
    for c in calls.get(z, []):
        if c.startswith('ZZ') and c in calls and depth < 4:
            got.append(family(calls, c, depth + 1))
        else:
            got.append(c)
    return '+'.join(got)


def expand(calls, name, depth=0):
    if FAMILIES:
        return [family(calls, c) if c.startswith('ZZ') and c in calls else c
                for c in calls.get(name, [])]
    got = []
    for c in calls.get(name, []):
        if c.startswith('ZZ') and c in calls and depth < 4:
            got.extend(expand(calls, c, depth + 1))
        else:
            got.append(c)
    return got


FAMILIES = True


def bounds(s):
    st, _ = rules(s)
    allf = sorted(set(st) | set(s.call_targets()) | set(s.text_refs_from_data()))
    return st, allf


def calls61(s, a, allf):
    i = allf.index(a)
    e = allf[i + 1] if i + 1 < len(allf) else s.text_end
    t = s.text
    out = []
    o, end = a - s.text_va, e - s.text_va
    for ins in s.md.disasm(t[o:end], a):
        if ins.mnemonic == 'call' and ins.bytes[0] == 0xE8:
            out.append(ins.address + 5 + struct.unpack('<i', ins.bytes[1:5])[0])
    return out


def sig(s, va, n=8192):
    """The shared runtime's identity: the whole function, with every
    relocated field and call/jump displacement masked. The whole of it,
    because some functions share a long opening -- starttest and startloop
    agree for their first forty-odd bytes and differ only after -- and a
    prefix would make them one. The function ends at a return followed by
    padding or by the start of another function."""
    cache = s.__dict__.setdefault('_sig', {})
    if va in cache:
        return cache[va]
    starts = s.__dict__.get('_starts')
    if starts is None:
        starts = s._starts = set(s.call_targets()) | set(s.text_refs_from_data())
    raw = bytearray(s.read(va, n) or b'')
    # an import thunk is jmp *[slot]: masked, every one is the same, so it is
    # known by the name it imports instead
    if raw[:2] == b'\xff\x25':
        slot = struct.unpack_from('<I', raw, 2)[0]
        imps = s.__dict__.get('_imps')
        if imps is None:
            imps = s._imps = {imp.address: (imp.name or b'?').decode('latin1')
                              for d in getattr(s.pe, 'DIRECTORY_ENTRY_IMPORT', [])
                              for imp in d.imports}
        cache[va] = ('import:' + imps.get(slot, '?')).encode()
        return cache[va]
    for k in range(len(raw)):
        if va + k in s.relocs:
            for j in range(4):
                if k + j < len(raw):
                    raw[k + j] = 0
    o = 0
    for ins in s.md.disasm(bytes(raw), va):
        if ins.bytes[0] in (0xE8, 0xE9) and ins.size == 5:
            for j in range(1, 5):
                raw[ins.address - va + j] = 0
        o = ins.address - va + ins.size
        if ins.mnemonic in ('ret', 'retn', 'jmp'):
            nxt = va + o
            if nxt in starts or (o < len(raw) and raw[o] in (0x90, 0xCC)):
                break
    cache[va] = bytes(raw[:o])
    return cache[va]


def main():
    votes = collections.defaultdict(collections.Counter)   # sig -> name -> n
    where = collections.defaultdict(dict)                   # sig -> lang -> addr
    data = []
    for tag, syn in LANGS:
        s = Syn(os.path.join(E, syn + '.syn'))
        pairs = json.load(open('pairs_%s.json' % tag))
        c43 = calls43(tag)
        st, allf = bounds(s)
        sigs = {}
        for a in s.call_targets():
            sigs[a] = sig(s, a)
            where[sigs[a]][tag] = a
        for a, (name, f, sc) in pairs.items():
            a = int(a, 16)
            if a not in allf:
                continue
            A = collections.Counter(expand(c43, name))
            B = collections.Counter(sigs.get(x) for x in calls61(s, a, allf) if sigs.get(x))
            data.append((tag, A, B))
        print('%s: %d pairs read' % (tag, len(pairs)), file=sys.stderr)

    named = {}
    for rnd in range(6):
        votes = collections.defaultdict(collections.Counter)
        taken_names = set(named.values())
        for tag, A, B in data:
            A2 = {k: v for k, v in A.items() if k not in taken_names}
            B2 = {k: v for k, v in B.items() if k not in named}
            byA = collections.defaultdict(list)
            byB = collections.defaultdict(list)
            for k, v in A2.items():
                byA[v].append(k)
            for k, v in B2.items():
                byB[v].append(k)
            for cnt in byA:
                if len(byA[cnt]) == 1 and len(byB.get(cnt, [])) == 1:
                    votes[byB[cnt][0]][byA[cnt][0]] += 1
        new = 0
        for sg, c in votes.items():
            (nm, n), = c.most_common(1)
            tot = sum(c.values())
            if n >= 3 and n >= 0.8 * tot and nm not in taken_names:
                named[sg] = nm
                taken_names.add(nm)
                new += 1
        print('round %d: %d new names, %d in all' % (rnd, new, len(named)), file=sys.stderr)
        if not new:
            break

    out = {}
    for sg, nm in named.items():
        out[nm] = {t: '%08x' % a for t, a in where[sg].items()}
    print(len(out), 'runtime functions named')
    for nm in sorted(out, key=lambda n: n):
        print('  %-40s %s' % (nm, ' '.join('%s:%s' % kv for kv in sorted(out[nm].items()))[:110]))
    if len(sys.argv) > 1:
        json.dump(out, open(sys.argv[1], 'w'), indent=1)


if __name__ == '__main__':
    main()
