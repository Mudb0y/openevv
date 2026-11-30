"""Name a .syn's runtime entries from kor.syn's, by masked-byte signature.

names61_kor.txt names Korean's runtime, each name checked by reading the code.
A module built from the same runtime sources has the same functions with the
same bytes once relocated fields are masked, so a signature shared with
exactly one of Korean's named functions is that function. Everything the
module's rules call is tried; what matches nothing, or more than one name, is
listed rather than guessed.

usage: names_from_kor.py <syn> > names61_<syn>.txt"""
import collections, os, re, sys
from globals61 import Syn
from items61 import sig

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
E = os.environ.get('EVV_ETI61', os.path.join(ROOT, 'analysis', 'eti61'))
syn = sys.argv[1]
kor = Syn(os.path.join(E, 'kor.syn'))
s = Syn(os.path.join(E, syn + '.syn'))

by_sig = collections.defaultdict(set)
for l in open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'names61_kor.txt')):
    w = l.split()
    if len(w) == 2:
        try:
            by_sig[sig(kor, int(w[0], 16))].add(w[1])
        except ValueError:
            pass

# every direct call target in the module's text
calls = collections.Counter()
for i in s.att.disasm(s.text, s.text_va):
    if i.mnemonic == 'calll' and re.fullmatch(r'0x[0-9a-f]+', i.op_str):
        calls[int(i.op_str, 16)] += 1

named, unmatched, clash = 0, [], []
for a, n in sorted(calls.items()):
    try:
        k = sig(s, a)
    except ValueError:
        continue
    names = by_sig.get(k)
    if not names:
        unmatched.append((a, n))
    elif len(names) > 1:
        clash.append((a, n, sorted(names)))
    else:
        print('%08x %s' % (a, next(iter(names))))
        named += 1
print('named %d; %d targets match nothing, %d match several'
      % (named, len(unmatched), len(clash)), file=sys.stderr)
for a, n, nm in clash:
    print('  several %08x (%d calls): %s' % (a, n, ' '.join(nm)), file=sys.stderr)
