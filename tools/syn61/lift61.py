"""Lift a .syn's rules into openevv's rule text.

Each rule is decoded by openevv's own decoder (through items61.py) and then
made to mean the same thing in openevv's machine:

  - a variable's offset, and the address of one, goes through the variable
    map from 6.1's packed layout to openevv's (varmap.py);
  - a call to one of 6.1's fused runtime functions keeps its arguments and is
    renamed for the wrapper openevv will have for it (a+b becomes a__b);
  - the activation record ventproc fills in gets the room openevv's record
    needs, which is more than 6.1's: the frame grows and the record's slot
    moves down by the difference.

Anything that cannot be made to mean the same is not guessed: the rule is
reported with why, and left out.

usage: lift61.py <syn> <tag> [--names=<pairs tag>] [--out=<dir>] [--rule=<name>]"""
import collections, json, os, sys
import items61
import frame61
from items61 import dl

ACTREC = 0x5c      # sizeof(delta_actrec) in openevv
AS_61 = {"dur_ass": "dur_ass61"}   # as tools/rules/lift64.py
lower = items61.importlib.util.module_from_spec(
    items61.importlib.util.spec_from_file_location(
        'lower', os.path.join(items61.ROOT, 'tools', 'rules', 'lower.py')))
lower.__spec__.loader.exec_module(lower)


class Untranslatable(Exception):
    pass


class Translate:
    def __init__(self, syn):
        M = json.load(open('%s_varmap.json' % syn))
        self.bytes = {int(k): v for k, v in M['bytes'].items()}
        self.lo = min(self.bytes)
        self.calls = collections.Counter()
        self.syms = collections.Counter()
        self.header = collections.Counter()
        self.state_reg = None
        self.shared_state_reg = None
        self.odd = collections.Counter()
        self.odd_where = []
        self.rule = None

    # The two pointer registers: packed to ten bytes each in 6.1, sixteen in
    # 4.3 and openevv (node +0, field +4, offset +8, flags +0xc).
    HEADER = {0x3c: 0x3c, 0x40: 0x40, 0x44: 0x44, 0x45: 0x48, 0x49: 0x4c,
              0x4a: 0x50, 0x4e: 0x54, 0x4f: 0x58, 0x53: 0x5c}

    def off(self, o, what):
        if o == 0:
            return 0
        if o in self.HEADER:
            self.header[o] += 1
            return self.HEADER[o]
        if o not in self.bytes:
            raise Untranslatable('%s at 0x%x, which is not a variable' % (what, o))
        return self.bytes[o][2]

    def operand(self, o):
        if o is None:
            return o
        k = o[0]
        if k == 'statefld':
            return ('statefld', self.off(o[1], 'a field'))
        if k == 'state':
            return ('state', self.off(o[1], 'an address'))
        if k == 'indirect':
            if o[1] == ('reg', self.state_reg):
                return ('indirect', o[1], self.off(o[2], 'through the state'))
            if o[1][0] == 'reg' and o[1][1] in (self.shared_state_reg or ()) and                     o[2] >= self.lo and o[2] in self.bytes:
                self.header['shared'] = self.header.get('shared', 0) + 1
                return ('indirect', o[1], self.off(o[2], 'through the state'))
            if o[1][0] == 'reg' and o[2] >= self.lo:
                self.odd[o[1][1]] += 1
                self.odd_where.append((self.rule, o))
            return ('indirect', self.operand(o[1]), o[2])
        if k == 'sym':
            self.syms[o[1]] += 1
        return o

    def op(self, op):
        k = op[0]
        if k == 'call':
            name = op[1]
            if name.startswith('fn_'):
                raise Untranslatable('a call to %s, which has no name yet' % name)
            if name in ('exp', 'log', 'pow'):
                # The C library's, with doubles in the argument area and the
                # answer on the x87 stack: an operation on the stack, then.
                self.calls[name] += 1
                return ('fpu', name, None)
            name = name.replace('+', '__')
            # Entries 6.1 kept the name of and changed what they do: ours
            # has 6.1's under its own name, as tools/rules/lift64.py's AS_61.
            name = AS_61.get(name, name)
            self.calls[name] += 1
            return ('call', name) + tuple(op[2:])
        if k in ('push', 'return'):
            return (k, self.operand(op[1]))
        if k == 'setarg':
            return (k, op[1], self.operand(op[2]))
        if k in ('cmp', 'alu', 'store'):
            return (k, op[1], self.operand(op[2]), self.operand(op[3]))
        if k == 'addk' and op[2] == ('reg', self.state_reg):
            return (k, self.off(op[1], 'an address formed in the state'), op[2], op[3])
        if k in ('load', 'map', 'addk'):
            return (k, op[1], self.operand(op[2])) + tuple(op[3:])
        if k in ('scale', 'mul'):
            return (k, op[1], self.operand(op[2]), self.operand(op[3])) + tuple(op[4:])
        if k == 'div':
            return (k, op[1], self.operand(op[2]))
        if k == 'switch':
            return (k, op[1], self.operand(op[2]))
        if k == 'fpu':
            a = op[2]
            if a is not None and a[0] not in ('dbl', 'imm'):
                a = self.operand(a)
            return (k, op[1], a)
        if k == 'ftol':
            steps = tuple((s[0], self.operand(s[1])) if s[0] in ('ld', 'addi') else s
                          for s in op[1])
            return (k, steps, op[2])
        return op


DOUBLE61, DOUBLE = -5, -7


def double_kind(d):
    """6.1's double is kind -5, which openevv gives to the ten-thousandths
    upstream keeps Apple's doubles in; a rule lifted from a Windows .syn holds
    a real double, which is -7 here (DK_DOUBLE). A rule names the kind in two
    places: the word it writes into a location of its own frame, and the kind
    it hands get_parm to expect. Nothing else in a rule is that kind: every
    other -5 is arithmetic."""
    n = 0
    for _l, _a, block in d.blocks:
        pend = []
        for i, op in enumerate(block):
            if op[0] == 'push':
                pend.append(i)
            elif op[0] == 'call':
                if op[1] == 'get_parm':
                    for j in pend:
                        if block[j][1] == ('imm', DOUBLE61):
                            block[j] = ('push', ('imm', DOUBLE))
                            n += 1
                pend = []
            elif op[0] == 'store' and op[1] == 'movw' and \
                    op[2] in (('imm', DOUBLE61 & 0xffff), ('imm', DOUBLE61)) and op[3][0] == 'slot':
                block[i] = (op[0], op[1], ('imm', DOUBLE & 0xffff), op[3])
                n += 1
    return n


def make_room(d):
    """Give the record ventproc is handed the bytes openevv's record takes."""
    rec = None
    for _l, _a, block in d.blocks:
        pend = []
        for op in block:
            if op[0] == 'push':
                pend.append(op[1])
            elif op[0] == 'call':
                if op[1] == 'ventproc' and op[2] == 6:
                    rec = pend[-2]
                pend = []
    if rec is None or rec[0] != 'slotaddr':
        raise Untranslatable('no ventproc record to make room for')
    at = rec[1]
    above = sorted(set(o[1] for _l, _a, b in d.blocks for op in b
                       for o in op[1:] if isinstance(o, tuple) and len(o) == 2
                       and o[0] in ('slot', 'slotaddr') and o[1] > at))
    gap = (above[0] - at) if above else -at
    if gap >= ACTREC:
        return 0
    grow = (ACTREC - gap + 3) & ~3

    def shift(o):
        if isinstance(o, tuple) and len(o) == 2 and o[0] in ('slot', 'slotaddr') \
                and at <= o[1] < at + gap:
            return (o[0], o[1] - grow)
        if isinstance(o, tuple) and o and o[0] == 'indirect':
            return ('indirect', shift(o[1]), o[2])
        return o
    for i, (l, a, block) in enumerate(d.blocks):
        block[:] = [tuple(shift(x) for x in op) for op in block]
    d.frame += grow
    return grow


def main():
    syn, tag = sys.argv[1], sys.argv[2]
    opts = dict(a[2:].split('=', 1) for a in sys.argv[3:] if a.startswith('--'))
    s, fs = items61.all_rules(syn, opts.get('names'))
    tr = Translate(syn)
    why = collections.Counter()
    ex = {}
    out = ['# The rules of %s, lifted from ETI-Eloquence 6.1 by tools/syn61/lift61.py.' % syn,
           '# One operation to a line. See docs/rules.md.', '']
    done = 0
    for a, name, items in fs:
        if opts.get('rule') and opts['rule'] not in (name, '%x' % a):
            continue
        data, tables = dl.find_data(items)
        d = dl.Decoder(name, items, data, tables).run()
        try:
            if d.holes:
                raise Untranslatable('holes: ' + '; '.join(d.holes[:2]))
            # the register the state lives in: loaded once and never
            # written with anything else
            loads = [op for _l, _a, b in d.blocks for op in b if op[0] == 'load']
            sr = set(op[3] for op in loads if op[2] == ('state', 0))
            other = set(op[3] for op in loads if op[2] != ('state', 0))
            tr.state_reg = None
            tr.shared_state_reg = None
            tr.rule = name
            if len(sr) == 1 and not (sr & other):
                tr.state_reg = sr.pop()
            elif sr:
                # Loaded with the state and with other things too (kor
                # 10051cab keeps a table's address in %esi between uses of
                # it as the state). What it is reached through at a
                # variable's offset it holds the state for: every other use
                # is a record's field, well below the first variable.
                tr.shared_state_reg = sr
            for i, (l, ad, block) in enumerate(d.blocks):
                block[:] = [tr.op(op) for op in block]
            double_kind(d)
            make_room(d)
            try:
                frame61.relayout(d, tr.state_reg)
            except frame61.Refused as e:
                raise Untranslatable(str(e))
            lines = []
            lower.write_rule(name, syn + '.syn', d, {}, lines)
        except Untranslatable as e:
            k = str(e).split(',')[0][:48] if 'state at' in str(e) else str(e).split(',')[0].split(' at ')[0][:40]
            why[k] += 1
            ex.setdefault(k, (name, str(e)))
            continue
        except ValueError as e:
            why['writer: ' + str(e)[:30]] += 1
            ex.setdefault('writer: ' + str(e)[:30], (name, str(e)))
            continue
        out.extend(lines)
        out.append('')
        done += 1
    if opts.get('rule'):
        print('\n'.join(out))
    print('%s: rules %d, lifted %d' % (syn, len(fs), done), file=sys.stderr)
    for k, n in why.most_common():
        print('  not lifted %5d  %-40s e.g. %s: %s' % (n, k, ex[k][0], ex[k][1][:80]), file=sys.stderr)
    for w in tr.odd_where:
        print('  odd:', w, file=sys.stderr)
    print('header fields translated: %s; indirect through other registers at variable offsets: %s' % (
        dict(tr.header), dict(tr.odd)), file=sys.stderr)
    print('distinct entries called: %d; fused: %s' % (
        len(tr.calls), sorted(c for c in tr.calls if '__' in c)), file=sys.stderr)
    # the entry rules the engine drives a machine through, by 4.3's names
    ent = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'entries61.json'))).get(syn, {})
    if ent and not opts.get('rule'):
        import re as _re
        ren = {'rule_' + a: n for a, n in ent.items()}
        pat = _re.compile(r'\b(' + '|'.join(_re.escape(k) for k in ren) + r')\b')
        out = [pat.sub(lambda m: ren[m.group(1)], l) for l in out]
        if 'DeltaProc_main' not in ent.values():
            out += MAIN_RULE.split('\n')
    if opts.get('out'):
        p = os.path.join(opts['out'], '%s.dr' % syn)
        open(p, 'w', encoding='utf-8', newline='\n').write('\n'.join(out) + '\n')
        json.dump(dict(tr.calls), open(os.path.join(opts['out'], '%s_calls.json' % syn), 'w'), indent=0)
        json.dump(dict(tr.syms), open(os.path.join(opts['out'], '%s_syms.json' % syn), 'w'), indent=0)


# 6.1 has no DeltaProc_main; openevv's debugger entry (deltaMain) is the only
# thing that calls one, and a speaking engine never does.
MAIN_RULE = """rule DeltaProc_main from lift61
shape frame 196 argbase 8 params 1
label L0 was _DeltaProc_main
  alu andl imm 0 slot -4
  load movl slotaddr -104 into r0
  push imm 0
  push slotaddr -104
  call setjmp3 arity 2 depth 2
  cmp testl reg r0 reg r0
  load movl state 0 into r6
  popreg r1
  popreg r1
  branch jne to L1
  load movl slotaddr -104 into r0
  push slotaddr -104
  load movl slotaddr -40 into r0
  push slotaddr -40
  load movl slotaddr -28 into r0
  push slotaddr -28
  load movl slotaddr -16 into r0
  push slotaddr -16
  load movl slotaddr -196 into r0
  push slotaddr -196
  push state 0
  call ventproc arity 6 depth 6
  popn 6
  cmp testl reg r0 reg r0
  branch je to L2
label L1 was at_0x46
  push imm 94
  push reg r6
  call vretproc arity 2 depth 2
  popreg r1
  popreg r1
  load movl imm 94 into r0
  jump to L3
label L2 was at_0x55
  push reg r6
  call succeed arity 1 depth 1
  popreg r1
  load movl imm 0 into r0
label L3 was at_0x65
  return reg r0
end
"""

if __name__ == '__main__':
    main()
