"""A .syn's machine variables, and where each lands in openevv.

6.1 packs its cells; openevv lays the same list out the way IBM's 4.3 did
(tools/module/globals.py and src/eci/bridge/eci_deltaglob.c), starting at
DG_BASE_IBM, which is what offsets in rule text are written against. A
double, which 4.3 never had, is given a word's treatment: four-aligned, the
tag, then the value at +4, twelve bytes in all.

Writes <tag>.globals text in openevv's format (with `double' lines) and
<syn>_varmap.json: for every 6.1 cell byte, (variable index, byte within the
value or -1 for the tag) and openevv's offset for the same byte.

usage: varmap.py <syn> <tag> [outdir]"""
import collections, json, os, sys
from globals61 import Syn, find_delta_new, replay, variables

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
E = os.environ.get('EVV_ETI61', os.path.join(ROOT, 'analysis', 'eti61'))
DG_BASE_IBM = 0xb0
PACK = {'S': (4, 2), 'W': (6, 2), 'L': (6, 2), 'D': (10, 2)}       # size, value at
OURS = {'S': (4, 2, 2), 'W': (8, 4, 4), 'L': (8, 4, 4), 'D': (12, 4, 4)}  # size, value at, align
TEXT = {'S': 'short', 'W': 'word', 'L': 'long', 'D': 'double'}


def lay_ours(vs):
    at = DG_BASE_IBM
    out = []
    for o, k, x in vs:
        if k == 'C':
            at = (at + (3 if x[0] == 6 else 1)) & ~(3 if x[0] == 6 else 1)
            out.append(at)
            at += 4 + ((x[1] + 1) & ~1)
        else:
            size, val, al = OURS[k]
            at = (at + al - 1) & ~(al - 1)
            out.append(at)
            at += size
    return out, at


def build(syn):
    s = Syn(os.path.join(E, syn + '.syn'))
    a, e, _ = find_delta_new(s)
    block, other, _ = replay(s, a, e)
    vs = variables(block, other)
    ours, end = lay_ours(vs)
    bytemap = {}
    for idx, ((o, k, x), u) in enumerate(zip(vs, ours)):
        if k == 'C':
            # header of four, then the body, in both layouts
            for b in range(4 + x[1]):
                bytemap[o + b] = (idx, b - 4, u + b)
        else:
            size, val = PACK[k]
            _s, uval, _al = OURS[k]
            for b in range(size):
                if b < val:
                    bytemap[o + b] = (idx, -1, u + b)          # the tag
                else:
                    bytemap[o + b] = (idx, b - val, u + uval + (b - val))
    return vs, ours, end, bytemap


def text(vs, tag):
    lines = ['# The machine\'s global variables, as %s declares them.' % tag, '#',
             '# Lifted from ETI-Eloquence 6.1\'s %s by tools/syn61/varmap.py: the' % tag,
             '# list delta_new lays out, read off its stores. `double\' is a kind 6.1',
             '# added and 4.3 never had: a tag and an eight-byte value.', '']
    run = None
    for o, k, x in vs:
        if k == 'C':
            if run:
                lines.append('%s %d' % run)
                run = None
            lines.append('compound %d %d' % x)
        elif run and run[0] == TEXT[k]:
            run = (run[0], run[1] + 1)
        else:
            if run:
                lines.append('%s %d' % run)
            run = (TEXT[k], 1)
    if run:
        lines.append('%s %d' % run)
    return '\n'.join(lines) + '\n'


if __name__ == '__main__':
    syn, tag = sys.argv[1], sys.argv[2]
    out = sys.argv[3] if len(sys.argv) > 3 else '.'
    vs, ours, end, bm = build(syn)
    open(os.path.join(out, '%s.globals' % tag), 'w', encoding='utf-8', newline='\n').write(text(vs, tag))
    json.dump({'variables': [[o, k, x, u] for (o, k, x), u in zip(vs, ours)],
               'end_ours': end,
               'bytes': {str(k): v for k, v in bm.items()}},
              open(os.path.join(out, '%s_varmap.json' % syn), 'w'))
    c = collections.Counter(k for _, k, _ in vs)
    print('%s -> %s: %d variables %s; 6.1 cells 0x%x..0x%x, ours 0x%x..0x%x' % (
        syn, tag, len(vs), dict(c), vs[0][0], max(bm) + 1, DG_BASE_IBM, end))
