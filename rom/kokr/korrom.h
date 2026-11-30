/* Korean's romanizer: what rom/kokr/korrom.c and the tables generated into
 * rom/kokr/kordata.c share.
 *
 * The tables are ETI Eloquence 6.1's own, written out of korrom.dll by
 * tools/module/korrom.py; that file says what each one is and how it was
 * named. */

#ifndef KORROM_H
#define KORROM_H

#include <stdint.h>

/* A hangul syllable's code, indexed the way hangulCode2Johab indexes it, to
   its Johab code: five bits each of initial, medial and final. */
extern const uint16_t ko_hangul2johab[11176];
/* A hanja's code, rows ca-fd, to the code of its hangul reading. */
extern const uint16_t ko_hanja2hangul[4888];
/* The Latin for each of Johab's initials, medials and finals. */
extern const char ko_firstC[32][3];
extern const char ko_secondV[32][3];
extern const char ko_thirdC[32][4];
/* The same Latin in the order of the syllable block's 19 initials, 21
   medials and 28 finals, and a syllable's number in that block to its code
   (byte-swapped): 65536 entries, since rom2Han's index is not checked and
   what lies past the table in korrom.dll is kept. */
extern const char ko_firstC2[19][3];
extern const char ko_secondV2[21][3];
extern const char ko_thirdC2[28][4];
extern const uint16_t ko_johab2hangul[65536];
/* UnicodeConverter's tables: U+0000-9FFF, U+AC00-D7A3 and U+E000-FFFF to
   KS X 1001, the first byte in the low half and nought where there is
   none. */
extern const uint16_t ko_uniAI[0xa000];
extern const uint16_t ko_uniH[11172];
extern const uint16_t ko_uniR[0x2000];
extern const uint16_t ko_uniBack[];
extern const int32_t  ko_uniBack1, ko_uniBack2;
/* For each character type, its length in bytes and the letter its
   annotation carries (nought for a type that carries none). */
extern const uint8_t ko_korChar[17][2];
/* What each symbol of rows a1-a9 is said as, one flat run, and where in it
   each row starts (minus one for a row with no table). */
extern const char *const ko_rows[682];
extern const int16_t ko_rowAt[9];

#endif
