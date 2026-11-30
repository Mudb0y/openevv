"""The bytes a .syn's rules name by address, as openevv's two texts:
<tag>.consts (the stores) and rules/symbols (which store, how far in).

Every address a lifted rule names is in .data and none of the items holds a
pointer (measured: 0 of 1,214 for Finnish), so the bytes are copied as they
are. An item ends where the next thing anything in the image names begins;
items that touch are kept together as one store, so an address a rule forms
inside an item still lands on the same byte.

usage: consts61.py <syn> <tag> [outdir]"""
import bisect, json, os, sys
from synpe import Syn

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
E = os.environ.get('EVV_ETI61', os.path.join(ROOT, 'analysis', 'eti61'))
syn, tag = sys.argv[1], sys.argv[2]
out = sys.argv[3] if len(sys.argv) > 3 else 'out'
s = Syn(os.path.join(E, syn + '.syn'))
S = json.load(open(os.path.join(out, '%s_syms.json' % syn)))
rule = sorted(int(k[2:], 16) for k in S if k.startswith('d_'))
name, sva, data = s.sec_of(rule[0])
end = sva + len(data)
tg = sorted(set(v for v in s.relocs.values() if v and sva <= v < end) | set(rule))
ptrs = set(a for a in s.relocs if sva <= a < end)

runs = []          # [start, end, [addresses]]
for a in rule:
    i = bisect.bisect_right(tg, a)
    e = tg[i] if i < len(tg) else end
    if any(p in ptrs for p in range(a, e)):
        raise SystemExit('%x holds an address; it cannot be copied as bytes' % a)
    if runs and runs[-1][1] == a:
        runs[-1][1] = e
        runs[-1][2].append(a)
    else:
        runs.append([a, e, [a]])

cl = ['# Every store of bytes %s\'s rules name by address, as text.' % tag, '#',
      '# Lifted from ETI-Eloquence 6.1\'s %s.syn by tools/syn61/consts61.py: each' % syn,
      '# store is a run of .data the rules name, copied as it is.', '']
sl = ['# Where each address the rules name falls: which store of the',
      '# language\'s own bytes, and how far into it. Written by',
      '# tools/syn61/consts61.py out of %s.syn.' % syn, '']
for k, (a, e, names) in enumerate(runs):
    st = '%s_evv61_data_%d' % (tag, k)
    raw = s.read(a, e - a)
    cl.append('store %s' % st)
    for i in range(0, len(raw), 32):
        cl.append('bytes ' + ' '.join('%02x' % b for b in raw[i:i + 32]))
    cl.append('')
    sl.append('store %s' % st)
for k, (a, e, names) in enumerate(runs):
    st = '%s_evv61_data_%d' % (tag, k)
    for x in names:
        sl.append('at %s.syn d_%x %s %d' % (syn, x, st, x - a))
open(os.path.join(out, '%s.consts' % tag), 'w', encoding='utf-8', newline='\n').write('\n'.join(cl) + '\n')
open(os.path.join(out, 'symbols'), 'w', encoding='utf-8', newline='\n').write('\n'.join(sl) + '\n')
print('%s: %d addresses in %d stores, %d bytes' % (syn, len(rule), len(runs), sum(e - a for a, e, _ in runs)))
