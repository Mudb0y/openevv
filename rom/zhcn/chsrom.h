/* Mandarin's romanizer: what rom/zhcn/chsrom.c and the tables generated into
 * rom/zhcn/chsdata.c share.
 *
 * The tables are ETI Eloquence 6.1's own, written out of chsrom.dll by
 * tools/module/chsrom.py; that file says where each one lies and how it was
 * named. The names are those Apple's build of the same romanizer kept. */

#ifndef CHSROM_H
#define CHSROM_H

#include <stdint.h>

/* StaticDict's index: one table for each of twenty runs of GB2312's
   hanzi rows, five bytes an entry, the hanzi's pinyin as two bytes (an
   initial and a final with its tone), its part of speech, and where its
   words start in the lexicon of the same number (0xffff for none). */
#define ZH_TABLES 20
extern const uint8_t *const zh_indTB[ZH_TABLES];
extern const int32_t zh_indEntries[ZH_TABLES];
/* The lexicons: for each hanzi with words, fourteen bytes of counts (the
   words of two characters up to eight) and the words themselves, each its
   characters after the first and its part of speech. */
extern const uint8_t *const zh_lexTB[ZH_TABLES];
extern const int32_t zh_lexSize[ZH_TABLES];
/* GB2312's symbols, each two bytes and what it is said as. */
extern const uint8_t zh_symbTB[];
extern const int32_t zh_symbEntries, zh_symbSize;
/* Words whose characters are read otherwise than one by one, by length:
   seven runs of two characters to eight, each entry the characters and
   their pinyin codes. */
extern const uint8_t zh_homoTB[];
extern const int32_t zh_homoEntries[7], zh_homoSize[7];
/* Big5 to GB2312, two bytes a Big5 code. */
extern const uint8_t zh_big5TB[];
extern const int32_t zh_big5Size, zh_big5Chars;

/* The special words and their rules (DictData::ChiSpec10 and the rest):
   the words, how many, the rules and their length. */
typedef struct ZhSpec {
    const uint8_t *words;
    const uint8_t *rules;
    uint16_t       nWord;
    uint16_t       ruleSize;
} ZhSpec;
extern const ZhSpec zh_spec10, zh_spec11, zh_spec12, zh_spec31, zh_spec41,
    zh_spec43, zh_spec46, zh_spec51, zh_spec52, zh_spec61, zh_spec62,
    zh_spec63, zh_spec70, zh_spec71, zh_spec72, zh_spec81;

/* UnicodeConverter's tables, U+0000-9FFF and U+E000-FFFF to GBK, the
   first byte in the low half and nought for none. */
extern const uint16_t zh_uniAI[0xa000];
extern const uint16_t zh_uniR[0x2000];
extern const uint16_t zh_uniLead[0x2284];

#endif
