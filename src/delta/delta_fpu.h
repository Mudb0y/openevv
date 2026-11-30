/* The x87, as far as a rule uses it.

   ETI-Eloquence 6.1 compiled its rules with doubles in them -- variables of a
   double kind, constants, arithmetic and comparisons branched on -- and the
   compiler wrote that for the x87: a stack of eight registers, worked in its
   own eighty-bit format. A rule lifted from a 6.1 .syn keeps those
   instructions as they were, one `fpu' operation each, and this is the
   machine they run on. It is the x87's arithmetic rather than any language's,
   and a rule written as C has to make the same operations the same way, so
   it is here, written as inline, for both the interpreter and the C to call
   -- as delta_flags.h is for the flags.

   The registers are long double, for the reason OP_FTOL gives: the
   eighty-bit register is what the original computes in, and the narrower
   type rounds differently often enough to be heard in a truncation.

   The numbering is tools/rules/fpu.py's, which is the bytecode's; the enum
   below is what `python3 tools/rules/fpu.py' prints, and the two have to
   agree. */

#ifndef DELTA_FPU_H
#define DELTA_FPU_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "delta_flags.h"

enum {
    FPU_LD, FPU_LDF, FPU_LDI, FPU_LDH, FPU_LDK, FPU_LDZ, FPU_LD1, FPU_LDST,
    FPU_ST, FPU_STP, FPU_STF, FPU_STPF, FPU_STI, FPU_STPI, FPU_STH, FPU_STPH,
    FPU_STST, FPU_STPST, FPU_STPARG,
    FPU_ADD, FPU_ADDF, FPU_ADDI, FPU_ADDH, FPU_ADDK, FPU_ADD0, FPU_ADDTO,
    FPU_ADDP,
    FPU_MUL, FPU_MULF, FPU_MULI, FPU_MULH, FPU_MULK, FPU_MUL0, FPU_MULTO,
    FPU_MULP,
    FPU_SUB, FPU_SUBF, FPU_SUBI, FPU_SUBH, FPU_SUBK, FPU_SUB0, FPU_SUBTO,
    FPU_SUBP,
    FPU_SUBR, FPU_SUBRF, FPU_SUBRI, FPU_SUBRH, FPU_SUBRK, FPU_SUBR0,
    FPU_SUBRTO, FPU_SUBRP,
    FPU_DIV, FPU_DIVF, FPU_DIVI, FPU_DIVH, FPU_DIVK, FPU_DIV0, FPU_DIVTO,
    FPU_DIVP,
    FPU_DIVR, FPU_DIVRF, FPU_DIVRI, FPU_DIVRH, FPU_DIVRK, FPU_DIVR0,
    FPU_DIVRTO, FPU_DIVRP,
    FPU_COM, FPU_COMF, FPU_COMI, FPU_COMH, FPU_COMK, FPU_COMST,
    FPU_COMP, FPU_COMPF, FPU_COMPI, FPU_COMPH, FPU_COMPK, FPU_COMPST,
    FPU_COMPP, FPU_TST, FPU_CHS, FPU_ABS, FPU_XCH, FPU_SAHF, FPU_TOINT,
    FPU_EXP, FPU_LOG, FPU_POW,
    FPU_COUNT
};

/* The six arithmetic operations, each in eight forms laid out alike: memory
   double, float, long, short; constant; st(0) op st(i) into st(0); st(i) op
   st(0) into st(i); and that popping. */
#define FPU_FORMS 8
enum { FA_ADD, FA_MUL, FA_SUB, FA_SUBR, FA_DIV, FA_DIVR };

/* The condition codes a comparison leaves, where fnstsw puts them in %ah:
   C0 in bit 0, C2 in bit 2, C3 in bit 6. */
#define FPU_C0 0x01
#define FPU_C2 0x04
#define FPU_C3 0x40

typedef struct {
    long double r[8];
    int         top;
    unsigned    cc;
} delta_fpu;

#define FPU_ST(f, i) ((f)->r[((f)->top + (i)) & 7])

static inline void fpu_push(delta_fpu *f, long double v)
{
    f->top = (f->top - 1) & 7;
    f->r[f->top] = v;
}

static inline void fpu_pop(delta_fpu *f)
{
    f->top = (f->top + 1) & 7;
}

/* What a memory operand of each type holds, as the register would. */
static inline long double fpu_read(const void *at, int type)
{
    switch (type) {
    case 0: { double d; memcpy(&d, at, 8); return d; }
    case 1: { float  v; memcpy(&v, at, 4); return v; }
    case 2: { int32_t v; memcpy(&v, at, 4); return v; }
    default: { int16_t v; memcpy(&v, at, 2); return v; }
    }
}

/* fist rounds to nearest, which is what the control word says and what
   nearbyint does in the default mode. */
static inline void fpu_write(void *at, int type, long double v)
{
    switch (type) {
    case 0: { double d = (double)v; memcpy(at, &d, 8); break; }
    case 1: { float  x = (float)v; memcpy(at, &x, 4); break; }
    case 2: { int32_t x = (int32_t)(int64_t)nearbyintl(v); memcpy(at, &x, 4);
              break; }
    default: { int16_t x = (int16_t)(int64_t)nearbyintl(v); memcpy(at, &x, 2);
               break; }
    }
}

static inline long double fpu_arith(int op, long double a, long double b)
{
    switch (op) {
    case FA_ADD:  return a + b;
    case FA_MUL:  return a * b;
    case FA_SUB:  return a - b;
    case FA_SUBR: return b - a;
    case FA_DIV:  return a / b;
    default:      return b / a;
    }
}

static inline void fpu_compare(delta_fpu *f, long double a, long double b)
{
    if (a > b)
        f->cc = 0;
    else if (a < b)
        f->cc = FPU_C0;
    else if (a == b)
        f->cc = FPU_C3;
    else
        f->cc = FPU_C0 | FPU_C2 | FPU_C3;
}

/* A double handed over in the argument area: the low half in the slot
   nearer the top, the high half in the one below it. */
static inline double fpu_arg(const int32_t *arg, int at)
{
    uint64_t bits = (uint32_t)arg[at] | ((uint64_t)(uint32_t)arg[at - 1] << 32);
    double d;

    memcpy(&d, &bits, 8);
    return d;
}

/* What follows an operation's code in the bytecode: 'm' a place, 'k' a
   constant, 's' a register or an argument slot, 'n' nothing. */
static inline int fpu_class(int code)
{
    if (code >= FPU_ADD && code < FPU_ADD + 6 * FPU_FORMS) {
        int form = (code - FPU_ADD) % FPU_FORMS;

        return form < 4 ? 'm' : form == 4 ? 'k' : 's';
    }
    switch (code) {
    case FPU_LD: case FPU_LDF: case FPU_LDI: case FPU_LDH:
    case FPU_ST: case FPU_STP: case FPU_STF: case FPU_STPF:
    case FPU_STI: case FPU_STPI: case FPU_STH: case FPU_STPH:
    case FPU_COM: case FPU_COMF: case FPU_COMI: case FPU_COMH:
    case FPU_COMP: case FPU_COMPF: case FPU_COMPI: case FPU_COMPH:
        return 'm';
    case FPU_LDK: case FPU_COMK: case FPU_COMPK:
        return 'k';
    case FPU_LDST: case FPU_STST: case FPU_STPST: case FPU_STPARG:
    case FPU_COMST: case FPU_COMPST: case FPU_XCH:
        return 's';
    default:
        return 'n';
    }
}

/* One operation. `at' is the place a memory form reads or writes, `k' the
   constant a constant form uses, `i' the register a stack form names, and
   for the forms that hand over a double, `i' is how far below the top of
   the argument area it goes. %eax is where toint answers. */
static inline void delta_fpu_op(delta_fpu *f, delta_flags *fl, int code,
                                void *at, double k, int i,
                                int32_t *arg, int argn, int32_t *eax)
{
    if (code >= FPU_ADD && code < FPU_ADD + 6 * FPU_FORMS) {
        int op = (code - FPU_ADD) / FPU_FORMS;
        int form = (code - FPU_ADD) % FPU_FORMS;

        switch (form) {
        case 0: case 1: case 2: case 3:
            FPU_ST(f, 0) = fpu_arith(op, FPU_ST(f, 0), fpu_read(at, form));
            break;
        case 4:
            FPU_ST(f, 0) = fpu_arith(op, FPU_ST(f, 0), k);
            break;
        case 5:
            FPU_ST(f, 0) = fpu_arith(op, FPU_ST(f, 0), FPU_ST(f, i));
            break;
        case 6:
            FPU_ST(f, i) = fpu_arith(op, FPU_ST(f, i), FPU_ST(f, 0));
            break;
        default:
            FPU_ST(f, i) = fpu_arith(op, FPU_ST(f, i), FPU_ST(f, 0));
            fpu_pop(f);
            break;
        }
        return;
    }

    switch (code) {
    case FPU_LD: case FPU_LDF: case FPU_LDI: case FPU_LDH:
        fpu_push(f, fpu_read(at, code - FPU_LD));
        break;
    case FPU_LDK: fpu_push(f, k); break;
    case FPU_LDZ: fpu_push(f, 0.0L); break;
    case FPU_LD1: fpu_push(f, 1.0L); break;
    case FPU_LDST: { long double v = FPU_ST(f, i); fpu_push(f, v); break; }

    case FPU_ST:   fpu_write(at, 0, FPU_ST(f, 0)); break;
    case FPU_STP:  fpu_write(at, 0, FPU_ST(f, 0)); fpu_pop(f); break;
    case FPU_STF:  fpu_write(at, 1, FPU_ST(f, 0)); break;
    case FPU_STPF: fpu_write(at, 1, FPU_ST(f, 0)); fpu_pop(f); break;
    case FPU_STI:  fpu_write(at, 2, FPU_ST(f, 0)); break;
    case FPU_STPI: fpu_write(at, 2, FPU_ST(f, 0)); fpu_pop(f); break;
    case FPU_STH:  fpu_write(at, 3, FPU_ST(f, 0)); break;
    case FPU_STPH: fpu_write(at, 3, FPU_ST(f, 0)); fpu_pop(f); break;
    case FPU_STST: FPU_ST(f, i) = FPU_ST(f, 0); break;
    case FPU_STPST: FPU_ST(f, i) = FPU_ST(f, 0); fpu_pop(f); break;
    case FPU_STPARG: {
        double d = (double)FPU_ST(f, 0);
        uint64_t bits;
        int lo = argn - 1 - i;

        memcpy(&bits, &d, 8);
        if (lo >= 1) {
            arg[lo] = (int32_t)(uint32_t)bits;
            arg[lo - 1] = (int32_t)(uint32_t)(bits >> 32);
        }
        fpu_pop(f);
        break;
    }

    case FPU_COM: case FPU_COMF: case FPU_COMI: case FPU_COMH:
        fpu_compare(f, FPU_ST(f, 0), fpu_read(at, code - FPU_COM));
        break;
    case FPU_COMK: fpu_compare(f, FPU_ST(f, 0), k); break;
    case FPU_COMST: fpu_compare(f, FPU_ST(f, 0), FPU_ST(f, i)); break;
    case FPU_COMP: case FPU_COMPF: case FPU_COMPI: case FPU_COMPH:
        fpu_compare(f, FPU_ST(f, 0), fpu_read(at, code - FPU_COMP));
        fpu_pop(f);
        break;
    case FPU_COMPK: fpu_compare(f, FPU_ST(f, 0), k); fpu_pop(f); break;
    case FPU_COMPST:
        fpu_compare(f, FPU_ST(f, 0), FPU_ST(f, i));
        fpu_pop(f);
        break;
    case FPU_COMPP:
        fpu_compare(f, FPU_ST(f, 0), FPU_ST(f, 1));
        fpu_pop(f);
        fpu_pop(f);
        break;
    case FPU_TST: fpu_compare(f, FPU_ST(f, 0), 0.0L); break;

    case FPU_CHS: FPU_ST(f, 0) = -FPU_ST(f, 0); break;
    case FPU_ABS: FPU_ST(f, 0) = fabsl(FPU_ST(f, 0)); break;
    case FPU_XCH: {
        long double t = FPU_ST(f, 0);

        FPU_ST(f, 0) = FPU_ST(f, i);
        FPU_ST(f, i) = t;
        break;
    }

    /* fnstsw %ax; sahf. The status word's high byte goes into the flags:
       C0 is the carry and C3 the zero, and its top bit, which is the
       x87's busy flag and nought, is the sign. The overflow is not
       touched. */
    case FPU_SAHF:
        fl->cf = (f->cc & FPU_C0) != 0;
        fl->zf = (f->cc & FPU_C3) != 0;
        fl->sf = 0;
        break;

    /* __ftol2: truncated towards nought, the low half in %eax. */
    case FPU_TOINT:
        *eax = (int32_t)(int64_t)FPU_ST(f, 0);
        fpu_pop(f);
        break;

    case FPU_EXP:
        fpu_push(f, exp(argn >= 2 ? fpu_arg(arg, argn - 1) : 0.0));
        break;
    case FPU_LOG:
        fpu_push(f, log(argn >= 2 ? fpu_arg(arg, argn - 1) : 0.0));
        break;
    case FPU_POW:
        fpu_push(f, pow(argn >= 4 ? fpu_arg(arg, argn - 1) : 0.0,
                        argn >= 4 ? fpu_arg(arg, argn - 3) : 0.0));
        break;
    default:
        break;
    }
}

#endif
