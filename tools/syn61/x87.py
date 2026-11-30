"""x87 instructions decoded from their bytes, into the sub-operations of
openevv's `fpu' rule op. Not from either syntax's mnemonics: the register
forms of fsub/fsubr/fdiv/fdivr are spelt the other way round by GAS (and by
capstone's AT&T printer), and a swapped subtraction is a wrong answer that
sounds plausible.

decode(bytes) -> (sub, argclass) or None, where argclass is
  'm64' 'm32' 'i32' 'i16'  a memory operand of that type (the instruction's
                           one memory operand, as the disassembler prints it)
  's'                      a stack register index, in the sub's name as st<i>
  'n'                      nothing
"""

ARITH = ['add', 'mul', 'com', 'comp', 'sub', 'subr', 'div', 'divr']
# DC/DE register forms name the operation from st(i)'s side: reg field 4 is
# FSUBR st(i),st(0) -- st(i) = st(0) - st(i) -- and 5 is FSUB, st(i) - st(0);
# the same for 6/7 with division (Intel SDM, FSUB/FSUBR/FDIV/FDIVR).
TO = {0: 'add', 1: 'mul', 4: 'subr', 5: 'sub', 6: 'divr', 7: 'div'}


def decode(b):
    i = 0
    while b[i] in (0x66, 0x9b):
        if b[i] == 0x66:
            return None
        i += 1
    op = b[i]
    if not 0xd8 <= op <= 0xdf:
        return None
    m = b[i + 1]
    mod, reg, rm = m >> 6, (m >> 3) & 7, m & 7
    if mod != 3:
        if op == 0xd8:
            return ARITH[reg] + 'f', 'm32'
        if op == 0xdc:
            return ARITH[reg], 'm64'
        if op == 0xda:
            return ARITH[reg] + 'i', 'i32'
        if op == 0xde:
            return ARITH[reg] + 'h', 'i16'
        if op == 0xd9:
            return {0: ('ldf', 'm32'), 2: ('stf', 'm32'), 3: ('stpf', 'm32')}.get(reg)
        if op == 0xdd:
            return {0: ('ld', 'm64'), 2: ('st', 'm64'), 3: ('stp', 'm64')}.get(reg)
        if op == 0xdb:
            return {0: ('ldi', 'i32'), 2: ('sti', 'i32'), 3: ('stpi', 'i32')}.get(reg)
        if op == 0xdf:
            return {0: ('ldh', 'i16'), 2: ('sth', 'i16'), 3: ('stph', 'i16')}.get(reg)
        return None
    if op == 0xd8:
        # st(0) = st(0) op st(i); com/comp compare st(0) with st(i)
        n = ARITH[reg]
        return (n + 'st', 's') if n in ('com', 'comp') else (n + '0', 's')
    if op == 0xdc and reg in TO:
        return TO[reg] + 'to', 's'
    if op == 0xde:
        if m == 0xd9:
            return 'compp', 'n'
        if reg in TO:
            return TO[reg] + 'p', 's'
        return None
    if op == 0xd9:
        if reg == 0:
            return 'ldst', 's'
        if reg == 1:
            return 'xch', 's'
        return {0xe0: ('chs', 'n'), 0xe1: ('abs', 'n'), 0xe4: ('tst', 'n'),
                0xe8: ('ld1', 'n'), 0xee: ('ldz', 'n')}.get(m)
    if op == 0xdd:
        if reg == 2:
            return 'stst', 's'
        if reg == 3:
            return 'stpst', 's'
        return None
    if op == 0xdf and m == 0xe0:
        return 'nstsw', 'n'
    return None


def stack_index(b):
    i = 0
    while b[i] == 0x9b:
        i += 1
    return b[i + 1] & 7
