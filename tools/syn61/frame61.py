"""Lay a lifted 6.1 rule's frame out the way openevv's locations are laid out.

6.1 packs a location as its kind at +0 and the payload straight after it, at
+2: a field number (two bytes), or a long or a token (four), or a double
(eight). openevv's delta_loc, like 4.3's, keeps the field at +2 and the value
at +4, eight bytes in all and twelve for a double. The runtime that fills and
reads these objects is openevv's, so the rule's own accesses have to be made
to agree with it.

Two kinds of access are rewritten:

  - inside the rule's frame, every object handed to the runtime or to another
    rule as a location is found and classed: wide if what it holds is a long,
    a token or a double (from the kind stored in it, the kind get_parm is
    asked for, the width and x87 use of its payload, or a runtime function
    that writes its value), narrow if it holds a statement field. The frame is
    then stretched: bytes are inserted after a wide object's kind, so that its
    payload lands at +4, and after any object short of openevv's size, so that
    the runtime's copy of a whole location (save_var) never reaches a
    neighbour. Everything else keeps its order, so a memset over several
    objects stays one range, and its length becomes the range's new length.

  - through a pointer the rule was handed, which is a location in its
    caller's frame or a variable: a two-byte access at +2 is the field and
    stays; anything wider at +2 is the payload and moves to +4. That is
    exactly how openevv's runtime writes a location, and how 6.1's code reads
    one, so callers, callees and the runtime agree.

Anything that cannot be placed this way is refused, never guessed."""
import collections, os
from frametypes import prototypes, ptype

P = prototypes()
KIND = {-5: 'D', -7: 'D', -3: 'L', -6: 'W', -4: 'S', -1: 'S', -2: 'S'}
# openevv runtime functions that write a location's value word
WRITES_VALUE = {'push_ptr_init', 'savescptr', 'lpta_storep'}
SIZE61 = {'D': 10, 'L': 6, 'W': 6, 'S': 4}
MEMFN = {'memset': (0,), 'memcpy': (0, 1), 'memmove': (0, 1)}


class Refused(Exception):
    pass


def width(op):
    """Bytes the op reads or writes at its memory operand; None for an address."""
    k, mn = op[0], op[1] if len(op) > 1 else None
    if k == 'fpu':
        import fpu_names
        return fpu_names.width(mn)
    if k == 'push':
        return 4
    if not isinstance(mn, str):
        return 4
    if mn in ('movswl', 'movzwl', 'movsww'):
        return 2
    if mn in ('movsbl', 'movzbl', 'movsbw', 'movzbw'):
        return 1
    return {'l': 4, 'w': 2, 'b': 1}.get(mn[-1], 4)


def s16(v):
    v &= 0xffff
    return v - 0x10000 if v & 0x8000 else v


def calls(d):
    """(block index, op index, call op, args) for every call, args first-first."""
    for bi, (_l, _a, b) in enumerate(d.blocks):
        pend = []
        for oi, op in enumerate(b):
            if op[0] == 'push':
                pend.append((oi, op[1]))
            elif op[0] == 'call':
                n = op[2]
                yield bi, oi, op, list(reversed(pend[-n:])) if n else []
                pend = []


CALLEE_SAVED = {'%ebx': '%bx', '%esi': '%si', '%edi': '%di', '%ebp': '%bp'}
HALVES = dict(CALLEE_SAVED, **{'%eax': '%ax', '%ecx': '%cx', '%edx': '%dx'})
CALLER_SAVED = {'%eax', '%ax', '%ecx', '%cx', '%edx', '%dx'}


def const_regs(d):
    """{register: value} for each callee-saved register the rule only ever
    gives one constant: `push imm K' then `popreg', or `load imm K'. MSVC
    keeps a kind it hands get_parm several times in one (fin.syn 1000e1e2
    holds -4 in %edi), and a kind read that way is as good as an immediate.
    Any other write to the register, anywhere, and it is not a constant."""
    vals = collections.defaultdict(set)
    for _l, _a, b in d.blocks:
        last = None
        for op in b:
            k = op[0]
            if k == 'push':
                last = op[1]
                continue
            if k == 'popreg':
                vals[op[1]].add(last[1] if last and last[0] == 'imm' else None)
                last = None
                continue
            if k == 'call':
                last = None
            if k == 'load' and isinstance(op[3], str):
                vals[op[3]].add(op[2][1] if op[2] and op[2][0] == 'imm' else None)
                continue
            if k in ('store', 'push', 'cmp', 'branch', 'jump', 'call', 'popn',
                     'switch', 'return', 'fpu'):
                continue
            # anything else naming a register may write it
            for x in op[1:]:
                r = x[1] if isinstance(x, tuple) and len(x) == 2 and x[0] == 'reg' else x
                if isinstance(r, str) and r.startswith('%'):
                    for full, half in CALLEE_SAVED.items():
                        if r in (full, half):
                            vals[full].add(None)
    out = {}
    for r, v in vals.items():
        if r in CALLEE_SAVED and len(v) == 1 and None not in v:
            out[r] = next(iter(v))
            out[CALLEE_SAVED[r]] = out[r]
    return out


def reg_before(b, oi, r):
    """The constant register r holds at op oi of block b, from the last write
    to it earlier in that block: None if it is not a constant there, and
    False if nothing in the block writes it."""
    # A register and its low half are one register: kor 100099e6 pops -4
    # into %eax and stores %ax as a variable's kind.
    names = {r} | ({HALVES[r]} if r in HALVES else
                   {f for f, h in HALVES.items() if h == r})
    scratch = bool(names & CALLER_SAVED)
    for j in range(oi - 1, -1, -1):
        op = b[j]
        if scratch and op[0] == 'call':
            return None
        if op[0] == 'popreg' and op[1] in names:
            for k in range(j - 1, -1, -1):
                if b[k][0] == 'push':
                    return b[k][1][1] if b[k][1][0] == 'imm' else None
                if b[k][0] in ('popreg', 'call', 'popn'):
                    return None
            return None
        if op[0] == 'load' and op[3] in names:
            return op[2][1] if op[2] and op[2][0] == 'imm' else None
        if op[0] not in ('store', 'push', 'cmp', 'call', 'popn', 'fpu', 'load', 'popreg'):
            for x in op[1:]:
                y = x[1] if isinstance(x, tuple) and len(x) == 2 and x[0] == 'reg' else x
                if y in names:
                    return None
    return False


def as_imm(x, consts, b=None, oi=None):
    if x and x[0] == 'reg':
        if b is not None:
            v = reg_before(b, oi, x[1])
            if v is None:
                return x
            if v is not False:
                return ('imm', v)
        if x[1] in consts:
            return ('imm', consts[x[1]])
    return x


def objects(d):
    """{base: set of evidence}"""
    ev = collections.defaultdict(set)
    consts = const_regs(d)
    for _bi, _oi, op, args in calls(d):
        blk = d.blocks[_bi][2]
        name = op[1]
        pr = P.get(name)
        for i, (_k, a) in enumerate(args):
            if not (a and a[0] == 'slotaddr'):
                continue
            if name.startswith('rule_'):
                ev[a[1]].add('?')
                continue
            t = ptype(pr[i]) if pr and i < len(pr) else None
            if t == 'delta_token':
                ev[a[1]].add('W')
            elif t == 'delta_loc':
                ev[a[1]].add('W' if name in WRITES_VALUE else '?')
        if name == 'get_parm' and len(args) >= 4 and args[1][1] and args[1][1][0] == 'slotaddr':
            k = as_imm(args[3][1], consts, blk, _oi)
            if k and k[0] == 'imm':
                ev[args[1][1][1]].add(KIND.get(s16(k[1]), 'S' if s16(k[1]) >= 0 else '!'))
    for _l, _a, b in d.blocks:
        for oi, op in enumerate(b):
            src = as_imm(op[2], consts, b, oi) if op[0] == 'store' else None
            if op[0] == 'store' and op[1] == 'movw' and op[3] and op[3][0] == 'slot' \
                    and op[3][1] in ev and src and src[0] == 'imm':
                v = s16(src[1])
                ev[op[3][1]].add(KIND.get(v, 'S' if v >= 0 else '!'))
    for _l, _a, b in d.blocks:
        for op in b:
            for x in op[1:]:
                if isinstance(x, tuple) and len(x) == 2 and x[0] == 'slot' and x[1] - 2 in ev:
                    if op[0] == 'fpu' and width(op) == 8:
                        ev[x[1] - 2].add('D')
                    elif width(op) == 4:
                        ev[x[1] - 2].add('w4')
    return ev


def classify(ev):
    """'D', 'L' (wide) or 'S' (narrow), from the evidence."""
    if '!' in ev:
        raise Refused('a location of a kind it cannot place')
    hard = ev & {'D', 'L', 'W', 'S'}
    if 'D' in hard:
        if hard - {'D'}:
            raise Refused('a location both a double and something else')
        return 'D'
    if 'S' in hard and hard & {'L', 'W'}:
        raise Refused('a location both a field and a value')
    if hard & {'L', 'W'}:
        return 'L'
    if 'S' in hard:
        return 'S'
    return 'L' if 'w4' in ev else 'S'


def relayout(d, state_reg):
    ev = objects(d)
    if not ev:
        return 0
    cls = {x: classify(e) for x, e in ev.items()}
    bases = sorted(cls)
    ins = {}                      # insertion point -> bytes inserted there
    for i, x in enumerate(bases):
        c = cls[x]
        if c == 'S':
            # a field location, or a statement's record held inline: kind,
            # field, and the record from +4, which is openevv's layout too
            continue
        ext = SIZE61[c]
        nxt = bases[i + 1] if i + 1 < len(bases) else None
        if nxt is not None and nxt < x + ext:
            raise Refused('two locations overlap at %d and %d' % (x, nxt))
        if x + ext > 0:
            raise Refused('a location reaching above the frame')
        # the payload moves from +2 to +4; 6 bytes become 8 and 10 become 12
        ins[x + 2] = ins.get(x + 2, 0) + 2
    pts = sorted(ins)
    total = sum(ins.values())

    def new(o):
        return o - sum(n for p, n in ins.items() if p > o)

    def owner(o):
        for x in bases:
            if cls[x] != 'S' and x <= o < x + SIZE61[cls[x]]:
                return x
        return None

    def frame_place(o, w):
        x = owner(o)
        if x is not None and cls[x] != 'S' and o == x + 2 and w == 2:
            if ev[x] & {'L', 'D'}:
                # known to hold a long or a double: a word at +2 is the low
                # half of that payload, and moves with it (kor.syn 100315f8
                # takes a remainder's low word to count digits down)
                return new(o)
            return new(x) + 2        # a wide location's field half
        return new(o)

    def place(x, w, addr):
        if not isinstance(x, tuple) or not x:
            return x
        if x[0] in ('slot', 'slotaddr') and len(x) == 2:
            return (x[0], frame_place(x[1], None if x[0] == 'slotaddr' else w))
        if x[0] == 'indirect':
            base = x[1]
            if base[0] == 'reg' and base[1] != state_reg:
                k = x[2]
                if k == 2 and w is not None and w > 2:
                    k = 4
                elif 4 <= k < 10:
                    raise Refused('an access %d bytes into a location it was handed' % k)
                return ('indirect', base, k)
            return ('indirect', place(base, 4, True), x[2])
        return x

    for bi, (l, a, b) in enumerate(d.blocks):
        out = []
        for op in b:
            w = width(op)
            if op[0] in ('fpu',):
                out.append((op[0], op[1], place(op[2], w, False)))
            elif op[0] == 'ftol':
                steps = tuple((s[0], place(s[1], 4, False)) if s[0] in ('ld', 'addi') else s for s in op[1])
                out.append((op[0], steps, op[2]))
            else:
                out.append((op[0],) + tuple(place(x, w, False) for x in op[1:]))
        b[:] = out
    # memset/memcpy over frame ranges: the length is the range's new length
    consts = const_regs(d)
    for bi, oi, op, args in list(calls(d)):
        if op[1] not in MEMFN or len(args) < 3:
            continue
        n_at, n = args[2]
        # a length held in a register that holds only that constant (chs
        # 10018d88: push 3, popreg %ebx, then push %ebx as the length)
        n = as_imm(n, consts, d.blocks[bi][2], n_at)
        spans = []
        for j in MEMFN[op[1]]:
            a = args[j][1]
            if a and a[0] == 'slotaddr':
                spans.append(a[1])
        if not spans:
            continue
        # the operands are already moved; find each range's old start
        inv = {new(o): o for o in range(-d.frame - 64, 64)}
        if not (n and n[0] == 'imm'):
            # a length the rule computes: safe only if nothing is inserted
            # anywhere between the start and the top of the frame, so no
            # length could reach across a change
            for sp in spans:
                o = inv.get(sp)
                if o is None or any(p > o for p in ins):
                    raise Refused('%s over the frame with a length it cannot see' % op[1])
            continue
        lens = set()
        for s in spans:
            o = inv.get(s)
            if o is None:
                raise Refused('%s at a place that is not in the frame' % op[1])
            lens.add(new(o + n[1]) - new(o))
        if len(lens) != 1:
            raise Refused('%s between ranges laid out differently' % op[1])
        nn = lens.pop()
        if nn != n[1]:
            blk = d.blocks[bi][2]
            blk[n_at] = ('push', ('imm', nn))
    d.frame += total
    return total
