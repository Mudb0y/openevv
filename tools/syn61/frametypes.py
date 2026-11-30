"""Which frame slots the lifted rules hand to runtime functions, and the C
type of the parameter each lands in (from openevv's declarations)."""
import collections, os, re, sys
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools')); sys.path.insert(0, os.path.join(ROOT, 'tools', 'rules'))
import importlib.util
def load(n, p):
    sp = importlib.util.spec_from_file_location(n, p); m = importlib.util.module_from_spec(sp); sys.modules[n] = m; sp.loader.exec_module(m); return m
lower = load('lower61b', os.path.join(ROOT, 'tools', 'rules', 'lower.py'))

def prototypes():
    P = {}
    src = ''
    for d in ('src/delta', 'src/eci/bridge'):
        for f in os.listdir(os.path.join(ROOT, d)):
            if f.endswith('.h'):
                src += open(os.path.join(ROOT, d, f), encoding='utf-8', errors='replace').read()
    src = re.sub(r'/\*.*?\*/', '', src, flags=re.S)
    for m in re.finditer(r'\b([A-Za-z_][\w ]*?\**)\s*\b(\w+)\s*\(([^;{)]*)\)\s*;', src):
        params = [p.strip() for p in m.group(3).split(',')]
        P[m.group(2)] = params
    return P

def ptype(p):
    m = re.match(r'(?:const\s+)?(\w+)\s*\*', p)
    return m.group(1) if m else None

if __name__ == '__main__':
    P = prototypes()
    rules, _t = lower.read_rules(open(sys.argv[1], encoding='utf-8'))
    use = collections.Counter(); ex = {}
    for name, d, obj in rules:
        for _l, _a, b in d.blocks:
            pend = []
            for op in b:
                if op[0] == 'push':
                    pend.append(op[1])
                elif op[0] == 'call':
                    n = op[2]
                    args = list(reversed(pend[-n:])) if n else []
                    params = P.get(op[1])
                    for i, a in enumerate(args):
                        if a and a[0] == 'slotaddr' and params and i < len(params):
                            t = ptype(params[i])
                            use[(t, op[1])] += 1
                            ex.setdefault((t, op[1]), name)
    by_t = collections.Counter()
    for (t, f), n in use.items():
        by_t[t] += n
    print(by_t.most_common())
    for (t, f), n in sorted(use.items(), key=lambda kv: -kv[1])[:40]:
        print('  %-14s %-28s %d' % (t, f, n))
