/* The engine's settings, built into the image.
 *
 * Sections in square brackets, key equals value lines under them, and a byte
 * of 0xff on the end. Lines are separated by a nought rather than a newline,
 * which is why the reader in eci_iniread.c stops on either.
 *
 * Lifted byte for byte out of the original by tools/module/settings.py rather than
 * retyped, because the reader's arithmetic depends on the exact separators.
 */

#include <stdint.h>
#include "eci_synththread.h"
#include "evv_abi.h"

const char zhcn_eciIni[168] = {
    91, 76, 97, 110, 103, 117, 97, 103, 101, 73, 110, 100, 101, 112, 101, 110,
    100, 101, 110, 116, 93, 0, 68, 101, 115, 99, 95, 70, 105, 108, 116, 101,
    114, 48, 61, 73, 66, 77, 32, 83, 83, 77, 76, 32, 70, 105, 108, 116,
    101, 114, 0, 80, 97, 116, 104, 95, 70, 105, 108, 116, 101, 114, 48, 61,
    101, 99, 105, 115, 115, 109, 108, 46, 100, 108, 108, 0, 80, 97, 116, 104,
    95, 67, 97, 116, 51, 49, 61, 101, 99, 105, 99, 116, 116, 115, 46, 100,
    108, 108, 0, 76, 111, 103, 80, 97, 116, 104, 61, 92, 114, 101, 108, 101,
    97, 115, 101, 0, 76, 111, 103, 76, 101, 118, 101, 108, 61, 52, 0, 10,
    10, 10, 10, 91, 54, 46, 48, 93, 0, 80, 97, 116, 104, 61, 101, 99,
    105, 122, 104, 99, 110, 46, 115, 121, 110, 0, 86, 101, 114, 115, 105, 111,
    110, 61, 54, 46, 49, 0, 255, 0,
};

const int32_t zhcn_eciIniSize = 168;

/* Which language this build has in it, and what the engine
   array calls the copy linked into the image. The original
   spells both into getLibraryName, which answers with the
   name only when it is asked about this language; here they
   are data, so that src/eci/api/eci_engarray.c is the same code
   whichever language is built beside it. */
const int32_t zhcn_eci_library_lang = 0x60000;
const char zhcn_eci_library_name[] = "Static Engine CHS";
