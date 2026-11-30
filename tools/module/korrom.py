#!/usr/bin/env python3
"""Korean romanizer tables out of ETI Eloquence 6.1's korrom.dll.

    python3 tools/module/korrom.py <korrom.dll> > rom/kokr/kordata.c

korrom.dll (6.1.0.2, Windows, July 2002) carries its tables in .rdata and its
string tables in .data. Apple's build of the same romanizer has symbols, and
its tables are byte for byte these, which is how each one below was named:

  s_anHangul2Johab   11176 u16  a hangul syllable's code (KS X 1001 and the
                                CP949 extension, indexed the way
                                hangulCode2Johab indexes it) to Johab
  s_anHanja2Hangul    4888 u16  a hanja's code to its hangul reading
  s_FirstC/SecondV/ThirdC       the Latin for each Johab initial, medial and
                                final, three, three and four bytes a slot
  s_FirstC2/SecondV2/ThirdC2    the same Latin in the order of the 19
                                initials, 21 medials and 28 finals of
                                Unicode's syllable block, for rom2Han
  s_anJohab2Hangul   11176 u16  a syllable number to its KS X 1001 code
  m_pAITable/HTable/RTable       UnicodeConverter's: U+0000-9FFF, U+AC00-D7A3
                                and U+E000-FFFF to KS X 1001, the first byte
                                in the low half and nought for none
  m_pLeadByteTable1/2           and back, for MBCSToUCS2: CP949's extension
                                (leads 81-c8, 190 a row) and KS X 1001's
                                rows ca-fe, 94 a row. They lie one after the
                                other and MBCSToUCS2 reaches a little before
                                each, so the run from just before the first
                                to the end of the second is kept whole.
  s_apszKorChar         17 x 2  a character type's length in bytes and the
                                letter its annotation carries
  the symbol rows      682 ptr  the Latin said for each symbol of rows a1-a9,
                                one flat run of pointers: handleIdeograhicSymbol
                                indexes a row by the trail byte without
                                checking the row is that long, so a short row
                                runs on into the next one, and the run is kept
                                whole for that reason.

No pefile: the PE is read by hand, so this runs on MSYS2's python3."""

import struct
import sys

TABLES = {
    'hangul2johab': (0x10009250, 11176),
    'hanja2hangul': (0x100140e0, 4888),
    # s_anJohab2Hangul is 11176 entries, but rom2Han indexes it with an
    # unchecked sixteen-bit number, so all of .rdata that index can reach is
    # kept, and an index past the table reads what korrom.dll reads there.
    'johab2hangul': (0x1000e998, 65536),
    # UnicodeConverter's three: U+0000-9FFF, the hangul syllables
    # U+AC00-D7A3, and U+E000-FFFF, each a code to its KS X 1001 bytes,
    # the first of them in the low half.
    'uniAI': (0x1001698c, 0xa000),
    'uniH': (0x1002e98c, 11172),
    'uniR': (0x1002a98c, 0x2000),
}
# MBCSToUCS2 (10004930): the first table, the second, and the run kept
LEAD1, LEAD2 = 0x100340d4, 0x1003abb4
LEAD_FROM, LEAD_N = LEAD1 - 2 * 65, (LEAD2 - (LEAD1 - 2 * 65)) // 2 + 4983
FIRSTC2, SECONDV2, THIRDC2 = 0x10016850, 0x1001688c, 0x100168cc
FIRSTC, SECONDV, THIRDC = 0x10016710, 0x10016770, 0x100167d0
KORCHAR = 0x1001693c
ROWS, ROWS_N = 0x1003e014, 682
# where each row starts in the run, by lead byte: handleIdeograhicSymbol's
# jump table, and handleHangulLetter's row for a4
ROW_AT = {0xa1: 0x1003e014, 0xa2: 0x1003e18c, 0xa4: 0x1003e2a0,
          0xa5: 0x1003e418, 0xa6: 0x1003e57c, 0xa7: 0x1003e690,
          0xa8: 0x1003e7cc, 0xa9: 0x1003e944}


def image(path):
    d = open(path, 'rb').read()
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    nsec = struct.unpack_from('<H', d, pe + 6)[0]
    opt = struct.unpack_from('<H', d, pe + 20)[0]
    base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
    secs = []
    for k in range(nsec):
        s = pe + 24 + opt + 40 * k
        vsize, va, rsize, raw = struct.unpack_from('<IIII', d, s + 8)
        secs.append((base + va, max(vsize, rsize), raw, rsize))

    def read(va, n):
        for sva, size, raw, rsize in secs:
            if sva <= va and va + n <= sva + size:
                o = va - sva
                b = d[raw + o: raw + min(o + n, rsize)]
                return b + b'\0' * (n - len(b))
        raise ValueError('%08x not in the image' % va)

    def cstr(va):
        b = b''
        while True:
            c = read(va + len(b), 1)
            if c == b'\0':
                return b
            b += c
    return read, cstr


def cbytes(b):
    out = []
    for c in b:
        if c in (0x22, 0x5c):
            out.append('\\' + chr(c))
        elif 0x20 <= c < 0x7f:
            out.append(chr(c))
        else:
            out.append('\\%03o' % c)
    return '"' + ''.join(out) + '"'


def main():
    read, cstr = image(sys.argv[1])
    w = sys.stdout.write
    w('/* Generated by tools/module/korrom.py from ETI Eloquence 6.1\'s korrom.dll\n'
      '   (6.1.0.2). Do not edit. SpeechWorks\' data: see NOTICE. */\n\n'
      '#include <stdint.h>\n#include "korrom.h"\n\n')
    for name, (va, n) in TABLES.items():
        v = struct.unpack('<%dH' % n, read(va, 2 * n))
        w('const uint16_t ko_%s[%d] = {\n' % (name, n))
        for k in range(0, n, 12):
            w('    ' + ','.join('0x%04x' % x for x in v[k:k + 12]) + ',\n')
        w('};\n\n')
    for name, va, n, width in (('firstC', FIRSTC, 32, 3), ('secondV', SECONDV, 32, 3),
                               ('thirdC', THIRDC, 32, 4), ('firstC2', FIRSTC2, 19, 3),
                               ('secondV2', SECONDV2, 21, 3), ('thirdC2', THIRDC2, 28, 4)):
        w('const char ko_%s[%d][%d] = {\n' % (name, n, width))
        for k in range(n):
            b = read(va + width * k, width)
            w('    %s,\n' % cbytes(b.split(b'\0')[0]))
        w('};\n\n')
    kc = read(KORCHAR, 34)
    w('const uint8_t ko_korChar[17][2] = {\n')
    for k in range(17):
        w('    { %d, 0x%02x },\n' % (kc[2 * k], kc[2 * k + 1]))
    w('};\n\n')
    w('const char *const ko_rows[%d] = {\n' % ROWS_N)
    for k in range(ROWS_N):
        p = struct.unpack('<I', read(ROWS + 4 * k, 4))[0]
        w('    %s,\n' % cbytes(cstr(p)))
    w('};\n\n')
    v = struct.unpack('<%dH' % LEAD_N, read(LEAD_FROM, 2 * LEAD_N))
    w('const uint16_t ko_uniBack[%d] = {\n' % LEAD_N)
    for k in range(0, LEAD_N, 12):
        w('    ' + ','.join('0x%04x' % x for x in v[k:k + 12]) + ',\n')
    w('};\nconst int32_t ko_uniBack1 = %d, ko_uniBack2 = %d;\n\n'
      % ((LEAD1 - LEAD_FROM) // 2, (LEAD2 - LEAD_FROM) // 2))
    w('const int16_t ko_rowAt[9] = {')
    w(', '.join(str((ROW_AT[0xa1 + k] - ROWS) // 4) if 0xa1 + k in ROW_AT else '-1'
                for k in range(9)))
    w('};\n')


main()
