#!/bin/sh
# cmp.sh kor|chs <input> [annotated] [lines]: 6.1's romanizer DLL against
# ours, over one input file, and the first differences.
#
# EVV_ETI61 names the directory holding korrom.dll and chsrom.dll. The probes
# are built as tools/syn61/README.md says: korprobe.exe (32-bit, it loads the
# DLL) and ours-kor.exe or ours-chs.exe, in the directory EVV_ROMPROBES names
# (this one if unset). For Mandarin, ROMLANG picks the code set (0x60000, GBK,
# if unset), and the first answer's `ic or `ip is masked: chsrom.dll leaves
# the flag behind it uninitialised, so whether it prints depends on what its
# heap held.
set -eu
which=$1; f=$2; a=${3:-0}
d=${EVV_ROMPROBES:-$(cd "$(dirname "$0")" && pwd)}
case $which in
kor) dll=korrom.dll; first='' ;;
chs) dll=chsrom.dll; first='1s/^\([0-9]*	\)\(`i[cp] \)\{0,1\} */\1/'
     ROMLANG=${ROMLANG:-0x60000}; export ROMLANG ;;
*) echo "usage: cmp.sh kor|chs <input> [annotated] [lines]" >&2; exit 2 ;;
esac
"$d/korprobe.exe" "$EVV_ETI61/$dll" "$f" "$a" 2>/dev/null | tr -d '\r' | sed "$first" > "$f.dll"
"$d/ours-$which.exe" "$f" "$a" | tr -d '\r' | sed "$first" > "$f.ours"
n=$(wc -l < "$f.dll")
if cmp -s "$f.dll" "$f.ours"; then
    echo "$f: same ($n answers)"
elif head -n "$n" "$f.ours" | cmp -s - "$f.dll"; then
    echo "$f: same up to where $dll stopped ($n answers)"
else
    echo "$f: DIFFERENT ($(diff "$f.dll" "$f.ours" | grep -c '^<') of $n)"
    diff "$f.dll" "$f.ours" | head -n "${4:-10}"
fi
