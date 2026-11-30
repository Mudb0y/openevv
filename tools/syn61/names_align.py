"""Name a .syn's runtime entries from kor.syn's by aligning the two runtimes.

The runtime is the same sources in the same order in every module, but its
functions do not all sit the same distance apart, and some differ in their
bytes (a different build of the same code), so neither one offset nor exact
signatures name all of them. This walks both modules' functions in address
order from the first of Korean's named ones, aligns the two sequences on
their masked signatures, and pairs the functions in a stretch between two
anchors by position when both stretches have the same number of functions.

Each name is printed with how it was found: `sig' (same masked bytes) or
`pos' (paired between anchors, and the two functions' sizes are given so a
doubtful pairing shows); `names61_<syn>.txt' takes the address and name.

usage: names_align.py <syn>"""
import difflib, os, sys
from globals61 import Syn
from names import sig

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
E = os.environ.get('EVV_ETI61', os.path.join(ROOT, 'analysis', 'eti61'))
syn = sys.argv[1]
kor = Syn(os.path.join(E, 'kor.syn'))
s = Syn(os.path.join(E, syn + '.syn'))

named = {}
for l in open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'names61_kor.txt')):
    w = l.split()
    if len(w) == 2:
        named[int(w[0], 16)] = w[1]


def funcs(m, lo, hi):
    st = sorted(set(m.call_targets()) | set(m.text_refs_from_data()))
    return [a for a in st if lo <= a < hi]


klo, khi = min(named), max(a for a in named if a < 0x1018e000) + 1
kf = funcs(kor, klo, khi)
# Chinese's runtime: from what its first anchor matches, to its last
ks = [sig(kor, a) for a in kf]
allc = sorted(set(s.call_targets()) | set(s.text_refs_from_data()))
csig = {}
for a in allc:
    try:
        csig[a] = sig(s, a)
    except Exception:
        csig[a] = None
index = {}
for a, k in csig.items():
    index.setdefault(k, []).append(a)
anchors = [index[k][0] for k in ks if k in index and len(index[k]) == 1]
clo, chi = min(anchors), max(anchors) + 1
cf = [a for a in allc if clo <= a < chi]
cs = [csig[a] for a in cf]

sm = difflib.SequenceMatcher(None, ks, cs, autojunk=False)
out = {}
for tag, i1, i2, j1, j2 in sm.get_opcodes():
    if tag == 'equal':
        for k in range(i2 - i1):
            out[cf[j1 + k]] = (kf[i1 + k], 'sig')
    elif tag == 'replace' and i2 - i1 == j2 - j1:
        for k in range(i2 - i1):
            out[cf[j1 + k]] = (kf[i1 + k], 'pos')


def size(m, lst, a):
    i = lst.index(a)
    return (lst[i + 1] - a) if i + 1 < len(lst) else 0


n = {'sig': 0, 'pos': 0}
for c in sorted(out):
    ka, how = out[c]
    if ka not in named:
        continue
    n[how] += 1
    extra = '' if how == 'sig' else '  # pos: sizes kor %d %s %d' % (
        size(kor, kf, ka), syn, size(s, cf, c))
    print('%08x %s%s' % (c, named[ka], extra))
print('named %d by signature, %d by position; %d of Korean\'s names unplaced'
      % (n['sig'], n['pos'], len(named) - n['sig'] - n['pos']), file=sys.stderr)
