# tools/syn61

These scripts lift a language out of a 32-bit Windows `.syn` of ETI Eloquence 6.1. They wrote `lang/kokr` out of `kor.syn` and `lang/zhcn` out of `chs.syn`, and run again, they write both back exactly. `tools/module/lift61.py` and `tools/rules/lift64.py` do the same for Apple's 64-bit modules, which is how Finnish and Portuguese were made. Korean and Mandarin have no Apple module, so these read the Windows one.

## Running them

They need Python 3 with `pefile` and `capstone` (both are in `nix develop`). They read the `.syn` from the directory `EVV_ETI61` names (`analysis/eti61` when it is unset). Each one writes into the directory it is run in or the one it is given, and a later step reads what an earlier one wrote there. For Korean:

    mkdir -p /tmp/kokr && cd /tmp/kokr
    export EVV_ETI61=/path/to/eti61       # holds kor.syn and chs.syn
    T=<openevv>/tools/syn61
    python3 $T/varmap.py   kor kokr .                  # kokr.globals, kor_varmap.json
    python3 $T/stmts61.py  kor kokr kokr.statements
    python3 $T/sets61.py   kor kokr kokr.sets
    python3 $T/lift61.py   kor kokr --out=.            # kor.dr, kor_syms.json, kor_calls.json
    python3 $T/consts61.py kor kokr .                  # kokr.consts, symbols

Then `kokr.*` go to `lang/kokr`, and `kor.dr` and `symbols` to `lang/kokr/rules`. Mandarin is the same with `chs zhcn`. Run them with a POSIX Python: `stmts61.py` and `sets61.py` write through `tools/module`, which writes CRLF under a native Windows Python.

## What each does

- `globals61.py` finds `DeltaProc_new` in a `.syn` and replays it to learn every variable the language declares. `varmap.py` maps each one from 6.1's packed layout to openevv's and writes `<tag>.globals`.
- `stmts61.py` reads the statement and field tables, and `sets61.py` the lookup sets and the dictionary's action tables. Both read them out of the code that builds them.
- `lift61.py` translates each rule. `items61.py` decodes it, using `x87.py` for floating point, and `frame61.py` and `frametypes.py` give it openevv's activation record. A rule that cannot be made to mean the same thing is reported and left out, never guessed; none is left out of Korean or Mandarin.
- `consts61.py` writes every store of bytes the rules name by address.
- `synpe.py` reads the PE file, and `rules61.py` its rule table.

## Naming the runtime

Each `.syn` carries its own copy of 6.1's runtime, and a rule calls into it by address. Which function lives at each address is found by signature: two functions with the same bytes, once relocated fields are masked, are the same function.

- `names.py`, with `fpu_names.py` for the floating point, names Finnish's runtime this way.
- `names61_kor.txt` names Korean's. Each name was checked by reading the code.
- `names_from_kor.py` and `names_align.py` carry Korean's names over to another `.syn`. That produced `names61_chs.txt`.

`names61_<syn>.txt` is one address and name to a line, and wins over a signature.

Signatures are not proof. Two functions whose bytes differ only in the function they call look identical once masked. That is how `1016ca50` in `chs.syn` was named `testeq_tvars` when it is `testneq_tvars`, and its comment in `names61_chs.txt` explains it. Counting each primitive's calls in the `.syn` against the lifted rules found no other pair like it in Korean or Mandarin.

## The romanizers' oracle

`rom/` holds 6.1's two romanizer DLLs beside ours, sentence for sentence. It is how `rom/kokr` and `rom/zhcn` were held to `korrom.dll` and `chsrom.dll`. It runs on Windows, where the DLLs do.

- `korprobe.c` drives a 6.1 romanizer DLL directly, as `eci.dll` drives it. `dictcmd.h` is the dictionary script both probes read. Build it 32-bit:

      i686-w64-mingw32-gcc -O1 -o korprobe.exe korprobe.c

- Ours, built from the tree (from `openevv/`):

      gcc -O1 -w -DKORROM_PROBE_MAIN -DKORROM_PROBE_DICT -Isrc/eci/lang -Isrc/eci/dict -Irom/kokr \
          rom/kokr/korrom.c rom/kokr/kordata.c src/eci/dict/eci_key.c src/eci/dict/eci_translation.c \
          src/eci/dict/eci_skipstore.c src/eci/dict/eci_skiplistnode.c src/eci/dict/eci_listnode.c \
          src/eci/dict/eci_arraylistnode.c -o ours-kor.exe
      gcc -O1 -std=gnu11 -DCHSROM_PROBE_MAIN -Isrc/eci/lang -Isrc/eci/dict -Iinclude -Isrc -Irom/zhcn \
          rom/zhcn/chsrom.c rom/zhcn/chsdata.c -o ours-chs.exe

- `cmp.sh kor|chs <input> [annotated]` runs both over one file and prints the first differences.
- `fuzz.py <out> <lines> [seed]` writes random GBK text out of `chsrom.dll`'s own dictionary, for `cmp.sh chs`.

## The data files

- `templates.json`: the runtime functions signatures are anchored on.
- `manual.json`: runtime functions named by reading their code against `src/delta/delta.c`. These override what signatures say.
- `entries61.json`: the rules each module's C++ object calls at the start and end of speaking (`DeltaProc_start` and the like).
