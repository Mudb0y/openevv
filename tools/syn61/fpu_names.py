import importlib.util, os
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
sp = importlib.util.spec_from_file_location('fpu61', os.path.join(ROOT, 'tools', 'rules', 'fpu.py'))
F = importlib.util.module_from_spec(sp); sp.loader.exec_module(F)
def width(name):
    return F.WIDTH.get(F.CLASS.get(name), 8)
