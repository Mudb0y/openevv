/* zhwords: every word of two to eight hanzi in chsrom's lexicon, in GBK, one
   to a line, with the part of speech after a tab. tools/measure/zhwords.py
   picks test/cases/words-zhcn.txt out of what this prints.

   cc -I rom/zhcn tools/module/zhwords.c rom/zhcn/chsdata.c -o zhwords */
#include <stdio.h>
#include <stdint.h>
#include "chsrom.h"
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

int main(void)
{
    int t, i, n, j, k, idx = 0;

#ifdef _WIN32
    _setmode(1, _O_BINARY);
#endif

    for (t = 0; t < ZH_TABLES; t++) {
        for (i = 0; i < zh_indEntries[t]; i++, idx++) {
            const uint8_t *e = zh_indTB[t] + 5 * i, *lex;
            unsigned off = e[3] | e[4] << 8;
            int pos = 14;

            if (off == 0xffff)
                continue;
            lex = zh_lexTB[t] + off;
            for (n = 2; n <= 8; n++) {
                int count = lex[2 * (n - 2)] | lex[2 * (n - 2) + 1] << 8;
                int width = 2 * n - 1;

                for (j = 0; j < count; j++) {
                    const uint8_t *w = lex + pos + j * width;

                    putchar(0xb0 + idx / 0x5e);
                    putchar(0xa1 + idx % 0x5e);
                    for (k = 0; k < 2 * (n - 1); k++)
                        putchar(w[k]);
                    printf("\t%c\n", w[2 * (n - 1)]);
                }
                pos += width * count;
            }
        }
    }
    return 0;
}
