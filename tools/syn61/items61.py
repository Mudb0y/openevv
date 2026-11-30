"""Feed 6.1 rule code to openevv's own rule decoder (tools/rules/lift.py).

The decoder reads llvm-objdump's view of an IBM object: an item per
instruction with its relocations, a label wherever something can land, and
the jump tables as labelled data regions whose entries are relocations. A
.syn has none of that, so it is made here: labels at every branch target and
table, a REL32 on every call naming what it reaches (from the runtime map),
and a DIR32 on every absolute address, named for what is there. A double
constant is named the way MSVC names one, __real@<bits>, which is how the
decoder already takes the bits from the name.

usage: items61.py <syn> [--rule=<hex address>] [--names=<tag pairs json>]"""
import collections, importlib.util, json, os, re, struct, sys
from synpe import Syn
from rules61 import rules
from names import sig, bounds
import x87

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
E = os.environ.get('EVV_ETI61', os.path.join(ROOT, 'analysis', 'eti61'))
spec = importlib.util.spec_from_file_location('lift', os.path.join(ROOT, 'tools', 'rules', 'lift.py'))
dl = importlib.util.module_from_spec(spec)
sys.argv_saved = sys.argv
spec.loader.exec_module(dl)


class Namer:
    """What a call reaches, by name, in any .syn: through Finnish's
    addresses in the runtime map and the signature they share."""
    def __init__(self, s):
        fin = Syn(os.path.join(E, 'fin.syn'))
        T = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'templates.json')))
        M = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'manual.json')))
        by_fin = {}
        for fa, t in T['templates'].items():
            by_fin[fa] = t['template']
        by_fin.update(T['anchors'])
        for fa, m in M.items():
            if not fa.startswith('_'):
                by_fin[fa] = m['as']
        # A signature masks every relocated field, so two functions that
        # differ only in which global they touch (addfence and remfence) or
        # are otherwise alike share one. Within fin.syn a function is named by
        # its own address; elsewhere a signature two names claim is refused
        # (fn_<addr>) rather than given whichever name came last.
        self.by_sig = {}
        clash = set()
        for fa, nm in by_fin.items():
            try:
                k = sig(fin, int(fa, 16))
            except ValueError:
                continue
            if k in self.by_sig and self.by_sig[k] != nm:
                clash.add(k)
            self.by_sig[k] = nm
        for k in clash:
            del self.by_sig[k]
        self.clash = clash
        self.by_addr = ({int(fa, 16): nm for fa, nm in by_fin.items()
                         if re.fullmatch(r'[0-9a-f]{8}', fa)}
                        if os.path.basename(s.path).lower() == 'fin.syn' else {})
        # A per-module map, where a module's runtime was built apart from
        # Finnish's and its signatures differ: names61_<syn>.txt, one
        # address and name to a line, each checked by reading the code
        # (kor: matched by masked bytes to fin.syn, the rest through the
        # 4.3 twins of Italian's and English's 6.1 rules and by reading).
        own = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           'names61_%s.txt' % os.path.splitext(os.path.basename(s.path))[0].lower())
        if os.path.exists(own):
            for l in open(own):
                w = l.split()
                if len(w) == 2:
                    self.by_addr[int(w[0], 16)] = w[1]
        self.s = s
        self.imps = {imp.address: (imp.name or b'?').decode('latin1')
                     for d in getattr(s.pe, 'DIRECTORY_ENTRY_IMPORT', [])
                     for imp in d.imports}

    def name(self, target):
        raw = self.s.read(target, 6)
        if raw and raw[:2] == b'\xff\x25':
            imp = self.imps.get(struct.unpack_from('<I', raw, 2)[0], '?').lstrip('_')
            return {'ftol': 'ftol2'}.get(imp, imp)
        if target in self.by_addr:
            return self.by_addr[target]
        return self.by_sig.get(sig(self.s, target), 'fn_%x' % target)


def function_items(s, a, e, namer, rule_names):
    """(name, items) for the function at a, ending before e."""
    t = s.text
    # the code, then whatever tables sit behind it
    insns = []
    tables = {}      # address -> 'jump' | 'byte'
    o = a - s.text_va
    for i in s.att.disasm(t[o:e - s.text_va], a):
        if tables and i.address >= min(tables):
            break
        insns.append(i)
        m = re.search(r'\*?(0x[0-9a-f]+)\(\s*,\s*%e[a-z]{2}\s*,\s*4\)', i.op_str)
        if i.mnemonic == 'jmpl' and m:
            tables[int(m.group(1), 16)] = 'jump'
        m = re.search(r'(0x[0-9a-f]+)\(%e[a-z]{2}\)', i.op_str)
        if i.mnemonic in ('movb', 'movzbl') and m:
            v = int(m.group(1), 16)
            if a < v < e:
                tables[v] = 'byte'
    code_end = min(tables) if tables else (insns[-1].address + insns[-1].size if insns else a)
    labels = {}
    def label(v):
        labels.setdefault(v, '$L%x' % v)
        return labels[v]
    # the jump tables' entries
    tdata = {}
    for ta in sorted(tables):
        nxt = min([x for x in tables if x > ta] + [e])
        ents = []
        if tables[ta] == 'jump':
            p = ta
            while p + 4 <= nxt:
                v = s.u32(p)
                if not (a <= v < code_end):
                    break
                ents.append((p, v))
                p += 4
            for _p, v in ents:
                label(v)
        else:
            ents = [(p, None) for p in range(ta, nxt)]
        tdata[ta] = ents
        label(ta)
    for i in insns:
        if i.mnemonic.startswith('j') and i.op_str.startswith('0x'):
            label(int(i.op_str, 16))
    name = rule_names.get(a, 'rule_%x' % a)
    items = [(0, '_' + name, None, None, [])]
    for i in insns:
        rel = i.address - a
        if i.address in labels and i.address != a:
            items.append((rel, labels[i.address], None, None, []))
        mn, ops = i.mnemonic, i.op_str
        relocs = []
        xd = x87.decode(bytes(i.bytes))
        if xd:
            sub, cls = xd
            mn = 'x87'
            if cls == 's':
                ops = '%s %d' % (sub, x87.stack_index(bytes(i.bytes)))
            elif cls == 'n':
                ops = sub
            else:
                ops = '%s %s %s' % (sub, cls, i.op_str)
        if mn == 'calll' and i.bytes[0] == 0xE8:
            tgt = i.address + 5 + struct.unpack('<i', i.bytes[1:5])[0]
            nm = rule_names.get(tgt) or namer.name(tgt)
            relocs.append(('REL32', '_' + nm))
            ops = '0x%x <%s>' % (tgt - a, nm)
        elif mn.startswith('j') and ops.startswith('0x'):
            v = int(ops, 16)
            ops = '0x%x <%s>' % (v - a, labels[v])
        for k in range(i.size - 3):
            at = i.address + k
            if at in s.relocs:
                v = s.relocs[at]
                if v in tables:
                    relocs.append(('DIR32', labels[v]))
                elif mn == 'x87' and ' m64 ' in ops:
                    bits = struct.unpack('<Q', s.read(v, 8))[0]
                    relocs.append(('DIR32', '__real@%016x' % bits))
                elif mn == 'x87' and ' m32 ' in ops:
                    f = struct.unpack('<f', s.read(v, 4))[0]
                    bits = struct.unpack('<Q', struct.pack('<d', f))[0]
                    relocs.append(('DIR32', '__real@%016x' % bits))
                elif mn.startswith('f') and mn.endswith('l') and not mn.startswith('fi'):
                    bits = struct.unpack('<Q', s.read(v, 8))[0]
                    relocs.append(('DIR32', '__real@%016x' % bits))
                elif mn.startswith('f') and mn.endswith('s') and not mn.startswith('fi'):
                    bits = struct.unpack('<I', s.read(v, 4))[0]
                    relocs.append(('DIR32', '__real@%08x' % bits))
                elif s.in_text(v):
                    relocs.append(('DIR32', '_' + (rule_names.get(v) or namer.name(v))))
                else:
                    relocs.append(('DIR32', '_d_%x' % v))
        items.append((rel, None, mn, ops, relocs))
    for ta in sorted(tdata):
        items.append((ta - a, labels[ta], None, None, []))
        for p, v in tdata[ta]:
            if v is None:
                items.append((p - a, None, '.byte', '0x%02x' % s.read(p, 1)[0], []))
            else:
                items.append((p - a, None, '.long', '0x%x' % (v - a), [('DIR32', labels[v])]))
    return name, items


def all_rules(syn, pairs_tag=None):
    s = Syn(os.path.join(E, syn + '.syn'))
    st, allf = bounds(s)
    namer = Namer(s)
    rule_names = {}
    if pairs_tag:
        for k, v in json.load(open('pairs_%s.json' % pairs_tag)).items():
            rule_names[int(k, 16)] = v[0]
    for x in st:
        rule_names.setdefault(x, 'rule_%x' % x)
    out = []
    rs = set(st)
    for k, a in enumerate(st):
        i = allf.index(a)
        # The next function start is only where this rule ends if the
        # rule's own instructions land on it. A prologue-looking run of
        # bytes in the middle of a rule is not a function, and ending the
        # rule there cut it short.
        j = i + 1
        while j < len(allf) and allf[j] not in rs and not lands_on(s, a, allf[j]):
            j += 1
        e = allf[j] if j < len(allf) else s.text_end
        # Nor is it where the rule ends if the rule dispatches through a jump
        # table that lies beyond it (kor 1008b786, whose table at 1008bdd2 is
        # past a start at 1008bb63 that is only a jump target).
        while j < len(allf) and allf[j] not in rs:
            far = [t for t in jump_tables(s, a, e) if t >= e]
            if not far:
                break
            while j < len(allf) and allf[j] <= max(far):
                j += 1
            e = allf[j] if j < len(allf) else s.text_end
        out.append((a,) + function_items(s, a, e, namer, rule_names))
    return s, out


def jump_tables(s, a, e):
    """The jump tables a dispatch between a and e names."""
    o = a - s.text_va
    out = []
    for i in s.att.disasm(s.text[o:e - s.text_va], a):
        m = re.search(r'\*?(0x[0-9a-f]+)\(\s*,\s*%e[a-z]{2}\s*,\s*4\)', i.op_str)
        if i.mnemonic == 'jmpl' and m:
            out.append(int(m.group(1), 16))
    return out


def lands_on(s, a, f):
    """Whether decoding straight on from a reaches f on an instruction."""
    o = a - s.text_va
    for i in s.att.disasm(s.text[o:f - s.text_va + 16], a):
        if i.address >= f:
            return i.address == f
    return False


def main():
    syn = sys.argv[1]
    want = None
    tag = None
    for x in sys.argv[2:]:
        if x.startswith('--rule='):
            want = x.split('=', 1)[1]
        if x.startswith('--names='):
            tag = x.split('=', 1)[1]
    s, fs = all_rules(syn, tag)
    holes = collections.Counter()
    ex = {}
    clean = 0
    calls = collections.Counter()
    for a, name, items in fs:
        if want and want not in ('%x' % a, name):
            continue
        data, tables = dl.find_data(items)
        d = dl.Decoder(name, items, data, tables).run()
        if want:
            print('%s at %x: %d params, frame %d' % (name, a, d.params, d.frame))
            for lab, _st, block in d.blocks:
                print('  %s:' % lab)
                for op in block:
                    print('    %s' % dl.show(op))
            print('  holes:', d.holes)
            return
        if d.holes:
            for h in d.holes:
                k = h.split()[0]
                holes[k] += 1
                ex.setdefault(k, (name, h))
        else:
            clean += 1
        for _l, _s, block in d.blocks:
            for op in block:
                if op[0] == 'call':
                    calls[op[1]] += 1
    print('%s: rules %d, decoded with no holes %d' % (syn, len(fs), clean))
    unnamed = sum(n for c, n in calls.items() if c.startswith('fn_'))
    print('calls %d, to unnamed functions %d' % (sum(calls.values()), unnamed))
    for k, n in holes.most_common(25):
        print('  %-10s %6d  e.g. %s: %s' % (k, n, ex[k][0], ex[k][1][:90]))


if __name__ == '__main__':
    main()
