/* Korean's romanizer, transcribed from ETI Eloquence 6.1's korrom.dll.
 *
 * 6.1 reads Korean through korrom: a RomInstance whose thirty-two methods
 * forward to a RomInstParam and to a Romanizer, the Romanizer handing the
 * text to a korTextAnalysis that writes every word as Latin letters for the
 * rules, each run of one script after an annotation saying which it is:
 * `gH for hangul, `gJ for hanja, `gA for Latin letters and so on, with a
 * number saying where in the word the run falls.
 *
 * Windows' korrom.dll (6.1.0.2) is the original and the oracle; Apple's
 * build of the same romanizer kept its symbols, and it is the map. The two
 * hold the same tables to the byte and the same code function for function,
 * and every name below is Apple's. The tables are in rom/kokr/kordata.c,
 * written out of korrom.dll by tools/module/korrom.py.
 *
 * The objects are folded into one record here, since nothing outside reaches
 * any of them on its own: the parameter block, the InputManager with its
 * queue of marks, the ConverterInterface's two flags, the Romanizer's result
 * buffer, and the korTextAnalysis with its list of tokens. Each field says
 * whose it was.
 *
 * Three things are left out and said so. The user dictionary: korrom keeps
 * one, but the manager here never opens it, and with none loaded IBM's
 * lookup is never reached. The conversions from UCS-2, which korrom does
 * with a table it reads from disk: Korean has to arrive as EUC-KR (or
 * CP949). And kana and Cyrillic, which korrom itself says nothing for. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "eci_rom.h"
#include "korrom.h"

extern int32_t th_sleep(int32_t ms, int32_t kind);

/* The character types getCharType answers. */
enum {
    KT_UNKNOWN = 0, KT_HANGUL, KT_LETTER, KT_HANJA, KT_SPACE2, KT_SYMBOL,
    KT_FULLDIGIT, KT_FULLALPHA, KT_FULLOTHER, KT_KANA, KT_RUSSIAN, KT_ALPHA,
    KT_OTHER, KT_DIGIT, KT_PUNCT, KT_SPACE, KT_USER
};

/* The error bits RomInstParam keeps. */
#define KE_MEMORY 1

/* What a mark reads back as when it comes out of the queue. */
static const char USERINDEXSTR[] = "`ui";

typedef struct KoMark {
    struct KoMark *next;
    int32_t        at;          /* the analysis offset it was put at */
    char          *text;        /* nought for an index mark */
    int32_t        len;
} KoMark;

typedef struct KoToken {
    struct KoToken *next;
    char           *text;
    uint16_t        len;
    uint8_t         loc;        /* one if first in the word, two if last */
    int32_t         type;
} KoToken;

typedef struct KoRom {
    EvvRom   base;

    /* RomInstParam */
    int32_t  codeset;           /* +0x10, 0xa0000 */
    uint8_t  wantWordIndex;     /* +0x14 */
    uint8_t  inputType;         /* +0x15, annotations are in the text */
    uint8_t  dictOn;            /* +0x16 */
    int32_t  textMode;          /* +0x18 */
    int32_t  numberMode;        /* +0x1c */
    uint8_t  retroflex;         /* +0x20 */
    int32_t  lastError;         /* +0x24 */
    int32_t  errors;            /* +0x28 */

    /* InputManager */
    const char *waiting;        /* text added and not yet asked for */
    uint32_t    waitingLen;
    int32_t     waitingCodeset;
    char       *join;           /* where two texts are joined */
    KoMark     *head, *tail;

    /* ConverterInterface */
    uint8_t  stopped;           /* +0x20 */
    uint8_t  busy;              /* +0x38 */

    /* Romanizer */
    uint8_t  fresh;             /* +0x50: the next sentence starts a text */
    char    *out;               /* +0x48, the DynaBuf the answer is built in */
    size_t   outLen, outRoom;

    /* korTextAnalysis */
    char    *text;              /* +0x10, its own copy */
    uint32_t pos;               /* +0x24, how far the words have reached */
    uint8_t  ended;             /* +0x20, the last word has been read */
    uint16_t offset;            /* +0x28, characters written this text */
    uint16_t pending;           /* +0x50, characters since an annotation */
    KoToken *tokens;            /* +0x48 */

    /* RomUserDict */
    void    *dict;              /* +0x08, the SkipList in force */

    /* Romanizer +0x51 and +0x151: where mbcs2Rom and rom2Mbcs answer */
    char     romBuf[0x800];
    char     mbcsBuf[0x800];

    /* UnicodeConverter: what UCS2ToMBCS answers in, and its size */
    uint8_t *uni;
    size_t   uniRoom;
    /* and what MBCSToUCS2 answers in, in characters */
    uint16_t *wide;
    size_t    wideRoom;
} KoRom;

static int rud_lookup(KoRom *k, const char *word, uint16_t n, char **out);

/* ---- the C library's character classes, as MSVCRT has them in the C
   locale: nothing above 0x7f is anything. ------------------------------- */

static int c_alpha(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static int c_digit(int c) { return c >= '0' && c <= '9'; }
static int c_space(int c) { return c == ' ' || (c >= 9 && c <= 13); }
static int c_punct(int c) { return c > 0x20 && c < 0x7f && !c_alpha(c) && !c_digit(c); }

/* ---- the result buffer ---------------------------------------------- */

static void out_reset(KoRom *k)
{
    k->outLen = 0;
    if (k->out)
        k->out[0] = 0;
}

static void out_add(KoRom *k, const char *s)
{
    size_t n = strlen(s);

    if (k->outLen + n + 1 > k->outRoom) {
        size_t room = (k->outLen + n + 1) * 2;
        char  *p    = realloc(k->out, room < 0x400 ? 0x400 : room);

        if (!p) {
            k->lastError = KE_MEMORY;
            k->errors |= KE_MEMORY;
            return;
        }
        k->out     = p;
        k->outRoom = room < 0x400 ? 0x400 : room;
    }
    memcpy(k->out + k->outLen, s, n + 1);
    k->outLen += n;
}

/* ---- korUtil -------------------------------------------------------- */

/* Whether two bytes are one character: a KS X 1001 pair, or one of CP949's
   extension. */
static int isMBCS(uint8_t a, uint8_t b)
{
    if ((uint8_t)(a + 0x5f) <= 0x5d && (uint8_t)(b + 0x5f) < 0x5e)
        return 1;
    if ((uint8_t)(a + 0x7f) <= 0x1f &&
        ((uint8_t)(b + 0x7f) < 0x7e || (uint8_t)((b & 0xdf) - 0x41) < 0x1a))
        return 1;
    if ((uint8_t)(a + 0x5f) <= 0x25 &&
        ((uint8_t)(b + 0x7f) < 0x20 || (uint8_t)((b & 0xdf) - 0x41) < 0x1a))
        return 1;
    return 0;
}

static int isDoubleSpace(uint8_t a, uint8_t b) { return a == 0xa1 && b == 0xa1; }
static int isSingleSpace(uint8_t a) { return a < 0x80 && c_space(a); }

/* ---- han2Rom -------------------------------------------------------- */

/* What kind of character the text starts with. A lone byte above 0x7f at
   the end of the text is taken as a byte rather than as half of a pair. */
static int getCharType(const uint8_t *p)
{
    uint8_t b = p[0], c;

    if (b < 0x80 || strlen((const char *)p) <= 1) {
        if (c_alpha(b))
            return KT_ALPHA;
        if (c_digit(b))
            return KT_DIGIT;
        if (c_space(b))
            return KT_SPACE;
        return c_punct(b) ? KT_PUNCT : KT_OTHER;
    }
    c = p[1];

    /* CP949's extension: lead 81-a0 and b0-c5 take every trail; a1-af take
       Latin letters and 81-a0 as trails, and are KS X 1001 above that. */
    if ((uint8_t)(b + 0x7f) < 0x20 || (uint8_t)(b + 0x50) <= 0x15) {
        if ((uint8_t)((c & 0xdf) - 0x41) < 0x1a || (uint8_t)(c + 0x7f) < 0x7e)
            return KT_HANGUL;
        goto rows;
    }
    if ((uint8_t)(b + 0x5f) <= 0x0e) {
        if ((uint8_t)((c & 0xdf) - 0x41) < 0x1a || (uint8_t)(c + 0x7f) < 0x20)
            return KT_HANGUL;
        goto rows;
    }
    if (b == 0xc6) {
        if ((uint8_t)(c - 0x41) < 0x12)
            return KT_HANGUL;
        return (uint8_t)(c + 0x5f) < 0x5e ? KT_HANGUL : KT_UNKNOWN;
    }
    if ((uint8_t)(b + 0x39) <= 1) {                 /* c7, c8 */
        if ((uint8_t)(c + 0x5f) < 0x5e)
            return KT_HANGUL;
        goto rows;
    }
    if ((uint8_t)(b + 0x36) <= 0x33) {              /* ca-fd */
        if ((uint8_t)(c + 0x5f) < 0x5e)
            return KT_HANJA;
        goto rows;
    }
    if (b == 0xc9)
        return (uint8_t)(c + 0x5f) < 0x5e ? KT_USER : KT_UNKNOWN;
    return KT_UNKNOWN;

rows:
    /* KS X 1001's non-hangul rows, a1-ac. */
    switch (b) {
    case 0xa1:
        if ((uint8_t)(c + 0x5f) > 0x5d)
            return KT_UNKNOWN;
        return c == 0xa1 ? KT_SPACE2 : KT_SYMBOL;
    case 0xa2: case 0xa5: case 0xa6: case 0xa7: case 0xa8: case 0xa9:
        return (uint8_t)(c + 0x5f) < 0x5e ? KT_SYMBOL : KT_UNKNOWN;
    case 0xa3:
        if ((uint8_t)(c + 0x5f) > 0x5d)
            return KT_UNKNOWN;
        if ((uint8_t)(c + 0x50) < 0x0a)
            return KT_FULLDIGIT;
        if ((uint8_t)(c + 0x3f) < 0x1a || (uint8_t)(c + 0x1f) < 0x1a)
            return KT_FULLALPHA;
        return KT_FULLOTHER;
    case 0xa4:
        return (uint8_t)(c + 0x5f) < 0x5e ? KT_LETTER : KT_UNKNOWN;
    case 0xaa: case 0xab:
        return (uint8_t)(c + 0x5f) < 0x5e ? KT_KANA : KT_UNKNOWN;
    case 0xac:
        return (uint8_t)(c + 0x5f) < 0x5e ? KT_RUSSIAN : KT_UNKNOWN;
    default:
        return KT_UNKNOWN;
    }
}

/* A syllable's code to Johab. The index runs over CP949's syllables in its
   own order: the extension's rows of 178 (or 84) trails first, then each
   KS X 1001 row's 94. */
static uint16_t hangulCode2Johab(uint8_t b, uint8_t c)
{
    uint16_t at;

    if (b <= 0xc5) {
        if (b <= 0xa0)
            at = (uint16_t)(b * 0xb2 - 0x59b2);
        else if (b <= 0xaf)
            at = (uint16_t)(b * 0x54 - 0x1e94);
        else
            at = (uint16_t)(b * 0xb2 - 0x5f34);
        if (c <= 0x5a)
            at = (uint16_t)(at + c - 0x41);
        else if (c <= 0x7a)
            at = (uint16_t)(at + c - 0x47);
        else
            at = (uint16_t)(at + c - 0x4d);
    } else if (b == 0xc6) {
        at = (uint16_t)(c <= 0xa1 ? c + 0x2a37 : c + 0x29e9);
    } else {
        at = (uint16_t)(b * 0x5e + c - 0x1ecb);
    }
    return at < 11176 ? ko_hangul2johab[at] : 0;
}

static void johabCode2Roman(uint16_t j, char *out)
{
    const char *f = ko_firstC[(j >> 10) & 0x1f];
    const char *m = ko_secondV[(j >> 5) & 0x1f];
    const char *l = ko_thirdC[j & 0x1f];

    out[0] = 0;
    if (*f)
        strncat(out, f, 3);
    if (*m)
        strncat(out, m, 3);
    if (*l)
        strncat(out, l, 4);
}

/* A letter of row a4 by its name: kiyEK, niUN and so on. */
static void handleHangulLetter(uint8_t c, char *out)
{
    strcpy(out, ko_rows[ko_rowAt[3] + (uint8_t)(c + 0x5f)]);
}

static uint16_t hanjaCode2Hangul(uint8_t b, uint8_t c)
{
    int16_t at = (int16_t)(b * 0x5e + c - 0x4acd);

    return at >= 0 && at < 4888 ? ko_hanja2hangul[at] : 0;
}

/* A full-width ASCII character as its half-width self. */
static void full2Half(uint8_t c, char *out)
{
    out[0] = (char)(c - 0x80);
    out[1] = 0;
}

/* A symbol of rows a1, a2 or a5-a9 by what it is said as. A row is indexed
   by the trail byte whatever its length, which runs on into the next row:
   that is korrom's, and the run in ko_rows is kept whole for it. */
static void handleIdeograhicSymbol(uint8_t b, uint8_t c, char *out)
{
    uint8_t r = (uint8_t)(b + 0x5f);

    if (r > 8 || !((0x1f3 >> r) & 1))
        return;
    strcpy(out, ko_rows[ko_rowAt[r] + (uint8_t)(c + 0x5f)]);
}

/* ---- the parameter block -------------------------------------------- */

static void setError(KoRom *k, int32_t e)
{
    k->lastError = e;
    k->errors |= e;
}

static int32_t ko_setParam(EvvRom *r, int32_t which, int32_t value)
{
    KoRom  *k   = (KoRom *)r;
    int32_t old = 0;

    switch (which) {
    case 0x13:
        if (value == 0)
            k->dictOn = 0;
        else if (value == 1)
            k->dictOn = 1;
        else
            old = -6;
        break;
    case 1:
        old = k->numberMode;
        k->numberMode = value != 0;
        break;
    case 2:
        if (value == 0 || value == 0xa0800 || value == 0xa0000) {
            old = k->codeset;
            k->codeset = value ? value : 0xa0000;
        }
        break;
    case 0xe:
        old = k->wantWordIndex;
        k->wantWordIndex = (uint8_t)value;
        break;
    case 0xf:
        old = k->retroflex;
        k->retroflex = (uint8_t)value;
        break;
    case 0:
        old = k->textMode;
        k->textMode = (uint32_t)value < 4 ? value : 0;
        break;
    default:
        break;
    }
    return old;
}

static int32_t ko_getParam(EvvRom *r, int32_t which)
{
    KoRom *k = (KoRom *)r;

    switch (which) {
    case 0x13: return k->dictOn;
    case 2:    return k->codeset;
    case 0xe:  return k->wantWordIndex;
    case 0xf:  return k->retroflex;
    case 0:    return k->inputType;
    default:   return -1;
    }
}

static void ko_clearErrors(EvvRom *r)
{
    ((KoRom *)r)->lastError = 0;
    ((KoRom *)r)->errors    = 0;
}

static uint32_t ko_progStatus(EvvRom *r)
{
    return (uint32_t)((KoRom *)r)->errors;
}

static void ko_errorMessage(EvvRom *r, char *out)
{
    const char *m;

    switch (((KoRom *)r)->lastError) {
    case 0:    m = "No Error"; break;
    case 1:    m = "Dynamic memory allocation failed."; break;
    case 2:    m = "Dictionary file not found."; break;
    case 4:    m = "Incompatible dictionary found."; break;
    case 8:    m = "Error reading dictionary file."; break;
    case 0x20: m = "Error Unicode conversion."; break;
    case 0x40: m = "Unknown character found."; break;
    default:   m = ""; break;
    }
    strcat(out, m);
}

/* ---- the InputManager ----------------------------------------------- */

static void im_remove(KoRom *k)
{
    k->waiting    = 0;
    k->waitingLen = 0;
}

/* What there is to speak: the waiting text with the new one joined to it.
   The numbers are IBM's: nought when there is text, one when there is none
   and no marks either, two when there is none but marks are waiting, four
   when the codeset has changed under waiting text, minus one when the join
   could not be allocated. The join puts the new text in front, which is
   IBM's and is only reached when text is added twice without speaking. */
static int32_t im_getText(KoRom *k, const char **outText, uint32_t *outLen,
                          const char *text, uint32_t len)
{
    *outText = len ? text : 0;
    *outLen  = len;

    if (k->waitingLen == 0) {
        if (len == 0)
            return k->head ? 2 : 1;
        return 0;
    }
    if (k->codeset != k->waitingCodeset) {
        if (len)
            return 4;
        ko_setParam(&k->base, 2, k->waitingCodeset);
    }
    if (len == 0) {
        *outText = k->waiting;
        *outLen  = k->waitingLen;
        im_remove(k);
        return 0;
    }

    *outLen = k->waitingLen + len;
    {
        char *buf = malloc(*outLen + 1);

        if (!buf) {
            setError(k, KE_MEMORY);
            return -1;
        }
        memcpy(buf, text, len);
        memcpy(buf + len, k->waiting, k->waitingLen);
        buf[*outLen] = 0;
        free(k->join);
        k->join = buf;
    }
    *outText = k->join;
    im_remove(k);
    return 0;
}

static int32_t im_push(KoRom *k, const char *text, int32_t len)
{
    KoMark *e = calloc(1, sizeof *e);

    if (!e) {
        setError(k, KE_MEMORY);
        return 0;
    }
    if (text) {
        e->text = malloc((size_t)len + 1);
        if (!e->text) {
            free(e);
            setError(k, KE_MEMORY);
            return 0;
        }
        memcpy(e->text, text, (size_t)len);
        e->text[len] = 0;
        e->len = len;
    }
    /* Romanizer::getOffset: how far the words have reached. */
    e->at = (int32_t)k->pos;
    if (k->tail)
        k->tail->next = e;
    else
        k->head = e;
    k->tail = e;
    return 1;
}

static void im_pop(KoRom *k)
{
    KoMark *e = k->head;

    if (!e)
        return;
    k->head = e->next;
    if (!k->head)
        k->tail = 0;
    free(e->text);
    free(e);
}

/* Every mark that belongs at or before `at', each after a space. */
static int32_t outputIndexOrParam(KoRom *k, char *out, int32_t at)
{
    while (k->head) {
        if (k->head->at > at)
            return 1;
        strcat(out, " ");
        if (k->head->text)
            strncat(out, k->head->text, (size_t)k->head->len);
        else
            strcat(out, USERINDEXSTR);
        im_pop(k);
    }
    return 0;
}

/* ---- korToken ------------------------------------------------------- */

static void tokens_removeall(KoRom *k)
{
    while (k->tokens) {
        KoToken *t = k->tokens;

        k->tokens = t->next;
        free(t->text);
        free(t);
    }
}

static int tokens_add(KoRom *k, const char *text, int32_t type, uint16_t len)
{
    KoToken *t = calloc(1, sizeof *t), **at;

    if (!t)
        return 0;
    t->text = strdup(text);
    t->type = type;
    t->len  = len;
    for (at = &k->tokens; *at; at = &(*at)->next)
        ;
    *at = t;
    return 1;
}

/* ---- korTextAnalysis ------------------------------------------------ */

/* A copy of the text, as far as its length or its first nought. */
static void kta_setText(KoRom *k, const char *text, uint32_t len)
{
    free(k->text);
    k->text = 0;
    if (text) {
        k->text = malloc(len + 1);
        if (k->text) {
            size_t n = strnlen(text, len);

            memcpy(k->text, text, n);
            k->text[n] = 0;
        }
    }
    k->pos   = 0;
    k->ended = 0;
}

/* The next word, by whitespace: an ASCII space or an ideographic one (a1a1).
 * With no dictionary loaded this only finds the word; the dictionary's
 * answer would have stood in its place.
 *
 * What is handed back runs from where the text was, leading spaces and all,
 * to one byte past the word, which is the separator or the text's end. The
 * count goes up once a character and once a space, and at eighty-one the
 * word is cut where it has got to. */
static void kta_lookupUserDict(KoRom *k, const char *text, char *out,
                               uint16_t *cnt)
{
    const uint8_t *start = (const uint8_t *)text, *p = start;
    int            seen  = 0;
    uint8_t        cut, c;
    uint16_t       from = 0;   /* where the word starts, past leading spaces */
    char          *val  = 0;
    uint16_t       n;

    *out = 0;
    *cnt = 0;
    cut  = 0;
    for (;;) {
        (*cnt)++;
        if (*cnt >= 0x51)
            cut = 1;
        n = (uint16_t)((p - start) + (*cnt < 0x51));
        c = *p;
        if (c && !cut && !isSingleSpace(c) && !isDoubleSpace(p[0], p[1])) {
            p += isMBCS(p[0], p[1]) ? 2 : 1;
            seen = 1;
            cut  = 0;
            continue;
        }
        if (k->dict && !rud_lookup(k, (const char *)start + from,
                                   (uint16_t)((p - start) - from), &val)) {
            strncpy(out, (const char *)start, n);
            out[n] = 0;
            k->pos += n;
            /* korrom does not look for the end of the text on this path, so
               a last word that cannot be a key sends it reading on past the
               end into whatever follows. Ours stops there. */
            if (c == 0)
                k->ended = 1;
            return;
        }
        if (val) {
            strcat(out, val);
            strcat(out, " ");
        } else {
            strncpy(out, (const char *)start, n);
            out[n] = 0;
        }
        if (c == 0) {
            k->ended = 1;
            return;
        }
        if (isSingleSpace(c)) {
            if (seen) {
                k->pos += n;
                return;
            }
            p += 1;
            from += 1;
            continue;
        }
        if (cut) {
            k->pos += n;
            return;
        }
        if (seen) {
            k->pos += n + 1;
            return;
        }
        p += 2;
        from += 2;
        cut = 0;
    }
}

/* A word into tokens, one for each run of characters of one type. A space
   ends the word once it has something in it, and how much of the word was
   taken is said in *used. Only the first token carries the word's count. */
static int kta_parseText(KoRom *k, const char *word, uint16_t len,
                         uint16_t *used)
{
    char           got[0x400], cur[0x100];
    const uint8_t *p     = (const uint8_t *)word;
    int            prev  = 0, type;
    int            ended = 0;

    got[0] = 0;
    cur[0] = 0;
    tokens_removeall(k);

    while (*p) {
        type = getCharType(p);
        switch (type) {
        case KT_HANGUL:
            johabCode2Roman(hangulCode2Johab(p[0], p[1]), cur);
            break;
        case KT_LETTER:
            handleHangulLetter(p[1], cur);
            break;
        case KT_HANJA: {
            uint16_t h = hanjaCode2Hangul(p[0], p[1]);

            johabCode2Roman(hangulCode2Johab((uint8_t)(h >> 8), (uint8_t)h), cur);
            break;
        }
        case KT_SPACE2:
        case KT_SPACE:
            if (got[0])
                ended = 1;
            break;
        case KT_SYMBOL:
            handleIdeograhicSymbol(p[0], p[1], cur);
            break;
        case KT_FULLDIGIT:
        case KT_FULLALPHA:
        case KT_FULLOTHER:
            full2Half(p[1], cur);
            break;
        case KT_KANA:
        case KT_RUSSIAN:
            cur[0] = 0;
            break;
        case KT_ALPHA:
        case KT_DIGIT:
        case KT_PUNCT:
            cur[0] = (char)p[0];
            cur[1] = 0;
            if (p[0] == '\\')
                strcat(cur, "\\\\\\");
            break;
        default:
            break;
        }

        if (prev && prev != type && got[0]) {
            if (!tokens_add(k, got, prev, len))
                return 0;
            strcpy(got, cur);
            len = 0;
        } else {
            strcat(got, cur);
        }
        p += ko_korChar[type][0];
        if (ended && k->tokens) {
            *used = (uint16_t)(p - (const uint8_t *)word);
            return 1;
        }
        cur[0] = 0;
        prev   = type;
    }
    if (got[0] && !tokens_add(k, got, prev, len))
        return 0;
    *used = (uint16_t)strlen(word);
    return 1;
}

/* Whether a run of this type is said after an annotation. A symbol is only
   when it is said as letters. */
static int needAnnotation(int type, const char *text)
{
    uint8_t a = ko_korChar[type][1];

    if (!a)
        return 0;
    if (a == 'S')
        return text[0] && c_alpha((uint8_t)text[0]);
    return 1;
}

/* A caret and a bar are the two characters the rules would take for their
   own, and they go over escaped. */
static void convertSpecial(const char *in, char *out)
{
    size_t i = 0;

    for (; *in; in++) {
        if (*in == '^') {
            out[i++] = '\\';
            out[i++] = '\\';
        } else if (*in == '|') {
            out[i++] = '\\';
        }
        out[i++] = *in;
    }
    out[i] = 0;
}

/* The tokens from `from' up to `to', as one run of `type', appended to out
 * after the marks that belong before it and, where `annotate' says, after
 * the annotation: `g, the type's letter, where the run falls in the word
 * (one first, two last), and with word indices on how many characters it
 * stands for.
 *
 * A run of Latin letters, digits or punctuation that starts with a
 * backquote is an annotation the caller wrote. It goes over as it is where
 * the input says annotations are in the text and it is not `g or `ui;
 * otherwise it goes over behind two backslashes. */
static uint16_t kta_printTokens(KoRom *k, KoToken *from, KoToken *to,
                                int type, char *out, int annotate)
{
    char     buf[0x400], esc[0x800], tag[0x40];
    char    *say = buf;
    uint16_t len = 0;
    uint8_t  loc = 0;
    KoToken *t;

    buf[0] = 0;
    for (t = from; t != to; t = t->next) {
        len = (uint16_t)(len + t->len);
        loc |= t->loc;
        strcat(buf, t->text);
    }
    convertSpecial(buf, esc);
    strcpy(buf, esc);

    k->offset = (uint16_t)(k->offset + len);
    len = (uint16_t)(len + k->pending);
    outputIndexOrParam(k, out, k->offset);
    strcat(out, " ");

    if (buf[0] == '`' && (type == KT_ALPHA || type == KT_DIGIT || type == KT_PUNCT)) {
        if (!k->inputType || (buf[1] == 'g') || !memcmp(buf, USERINDEXSTR, 3))
            strcat(out, "\\\\");
    } else if (annotate == 1) {
        if (out[0])
            strcat(out, " ");
        if (k->wantWordIndex)
            sprintf(tag, "`g%c%d.%d_", (char)ko_korChar[type][1], loc, len);
        else
            sprintf(tag, "`g%c%d_", (char)ko_korChar[type][1], loc);
        strcat(out, tag);
        if (buf[0] == '`' && !c_space((uint8_t)buf[1]))
            say = buf + 1;
        len = 0;
    }
    strcat(out, say);
    k->pending = len;
    return len;
}

/* A word into Latin, each run of one script after its annotation. A run
   that needs none goes with the run before it, and a word that has none at
   all goes out unannotated. */
static int kta_hanWord2Rom(KoRom *k, const char *word, uint16_t len,
                           char *out, uint16_t *used)
{
    KoToken *t, *from;
    int      kind = 0, type = 0;

    if (!kta_parseText(k, word, len, used))
        return 0;

    /* setLocInfo */
    for (t = k->tokens; t; t = t->next)
        t->loc = (uint8_t)((t == k->tokens) | (t->next ? 0 : 2));

    from = k->tokens;
    for (t = k->tokens; t; t = t->next) {
        type = t->type;
        if (!needAnnotation(type, t->text))
            continue;
        if (kind && kind != type) {
            kta_printTokens(k, from, t, kind, out, 1);
            from = t;
        }
        kind = type;
    }
    if (from) {
        if (kind)
            type = kind;
        kta_printTokens(k, from, 0, type, out, needAnnotation(type, from->text));
    }
    return 1;
}

/* The whole text, word by word, into the result. Nought at the end of the
   text, one if it was stopped, minus one on a failure. */
static int kta_processSentence(KoRom *k)
{
    char     word[0x100], out[0x1000];
    uint16_t cnt, used;
    const char *w;

    k->offset  = 0;
    k->pending = 0;
    if (!k->text)
        return 0;
    for (;;) {
        if (k->stopped)
            return 1;
        word[0] = 0;
        kta_lookupUserDict(k, k->text + k->pos, word, &cnt);
        used = 0;
        w    = word;
        while (w[used]) {
            w += used;
            out[0] = 0;
            if (!kta_hanWord2Rom(k, w, cnt, out, &used))
                return -1;
            if (out[0]) {
                strcat(out, " ");
                out_add(k, out);
            }
            cnt = 0;
        }
        if (k->ended)
            return 0;
    }
}

/* ---- the Romanizer -------------------------------------------------- */

static void generateResult(KoRom *k, int flag)
{
    char buf[0x1000];

    if (!flag)
        return;
    buf[0] = 0;
    outputIndexOrParam(k, buf, 0);
    out_add(k, buf);
}

static void sendResult(KoRom *k, char **out)
{
    if (!k->out)
        out_add(k, "");
    *out = k->out;
    if (k->ended) {
        k->fresh = 1;
        kta_setText(k, 0, 0);
    }
}

/* Two with a result in *out, nought with none, three when it was stopped,
   minus one on a failure. A text is taken from the InputManager only when
   the last one was finished, or when the caller says the text carries
   annotations. */
static int32_t ko_processSentence(EvvRom *r, char **out, int32_t annotated)
{
    KoRom      *k   = (KoRom *)r;
    int32_t     result;
    int         ann = (uint8_t)annotated;
    int         rc;

    if (k->stopped)
        return 3;
    k->busy = 1;
    out_reset(k);

    if (k->fresh || ann) {
        const char *t;
        uint32_t    n;

        rc = im_getText(k, &t, &n, k->text, k->text ? (uint32_t)strlen(k->text) : 0);
        switch (rc) {
        case -1:
            result = -1;
            goto done;
        case 1:
            result = 0;
            goto done;
        case 2:
            generateResult(k, 1);
            sendResult(k, out);
            result = 2;
            goto done;
        case 4:
            ann = 1;
            /* fall through */
        default:
            if (k->fresh) {
                kta_setText(k, t, n);
                k->fresh  = 0;
                k->offset = 0;
            }
            break;
        }
    } else {
        ann = 0;
    }

    rc = kta_processSentence(k);
    if (rc == 1) {
        result = 3;
    } else if (rc) {
        result = -1;
    } else {
        generateResult(k, ann);
        sendResult(k, out);
        result = 2;
    }

done:
    k->busy = 0;
    if (k->stopped) {
        k->stopped = 0;
        return 3;
    }
    return result;
}

/* ---- UnicodeConverter ---------------------------------------------- */

/* UTF-16 down to KS X 1001, as korrom.dll's UnicodeConverter::UCS2ToMBCS
   has it (0x10004c30, and Apple's alike). Each code's table entry is
   appended the way strncat appends two bytes: the low one, then the high one
   if the low one was not nought, so an entry whose low byte is nought adds
   nothing. A backslash is itself unless `n' asks for the table's, a code in
   none of the three ranges (U+A000-ABFF, U+D7A4-DFFF) is a space, and so is
   an entry of nought. The buffer is the converter's own and is kept between
   calls, grown when the text needs more. */
static int32_t ko_UCS2ToMBCS(EvvRom *r, const uint16_t *in, char **out,
                             int32_t n)
{
    KoRom   *k = (KoRom *)r;
    uint8_t *o;
    size_t   len = 0, need;

    if (!out)
        return 0;
    if (!in) {
        *out = 0;
        return 0;
    }
    while (in[len])
        len++;
    need = 2 * len + 1;
    if (!k->uni || k->uniRoom < need) {
        free(k->uni);
        k->uniRoom = need;
        k->uni = malloc(need);
        if (!k->uni) {
            setError(k, KE_MEMORY);
            return 1;
        }
    }
    memset(k->uni, 0, k->uniRoom);
    o = k->uni;
    for (; *in; in++) {
        uint16_t u = *in, v;

        if (u == 0x5c && !(uint8_t)n)
            v = 0x5c;
        else if (u < 0xa000)
            v = ko_uniAI[u];
        else if (u >= 0xac00 && u <= 0xd7a3)
            v = ko_uniH[u - 0xac00];
        else if (u >= 0xe000)
            v = ko_uniR[u - 0xe000];
        else
            v = ' ';
        if (v == 0)
            v = ' ';
        if (v & 0xff) {
            *o++ = (uint8_t)(v & 0xff);
            if (v >> 8)
                *o++ = (uint8_t)(v >> 8);
        }
    }
    *out = (char *)k->uni;
    return 0;
}

/* And back, CP949 to UTF-16, as UnicodeConverter::MBCSToUCS2 has it
   (0x10004930, and Apple's alike): ASCII is itself, a lead of 81-c8 is the
   extension's, 190 to a row, and one of ca-fe is KS X 1001's, 94 to a row,
   both read without looking at the trail byte. Two faults of korrom's are
   not kept: a lead of 80, c9 or ff is never stepped over, so the call never
   ends, and here it is stepped over; and a lead byte with nothing after it
   steps over the nought into whatever follows, and here it ends the text. */
static int32_t ko_MBCSToUCS2(EvvRom *r, const char *in, uint16_t **out)
{
    KoRom         *k = (KoRom *)r;
    const uint8_t *p = (const uint8_t *)in;
    uint16_t      *o;
    size_t         need;

    if (!in) {
        *out = 0;
        return 0;
    }
    need = strlen(in) + 1;
    if (!k->wide || k->wideRoom < need) {
        free(k->wide);
        k->wideRoom = need;
        if (!(k->wide = malloc(2 * need))) {
            setError(k, KE_MEMORY);
            return 1;
        }
    }
    memset(k->wide, 0, 2 * need);
    for (o = k->wide; *p; ) {
        uint8_t c = p[0];

        if (c < 0x80) {
            *o++ = c;
            p++;
        } else if (c >= 0x81 && c <= 0xc8) {
            if (!p[1])
                break;
            *o++ = ko_uniBack[ko_uniBack1 + c * 0xbe - 0x5fff + p[1]];
            p += 2;
        } else if (c >= 0xca && c <= 0xfe) {
            if (!p[1])
                break;
            *o++ = ko_uniBack[ko_uniBack2 + c * 0x5e + p[1] - 0x4acd];
            p += 2;
        } else {
            p++;
        }
    }
    *out = k->wide;
    return 0;
}

/* ---- the two conversions the dictionary calls use ------------------- */

static int isValidSPR(const char *s)
{
    return s[0] == '`' && s[1] == '[';
}

/* han2Rom::translate: a word of hangul and hanja into Latin. ASCII letters,
   digits, punctuation and spaces are copied, and a word with any of them is
   only taken when what comes out is an SPR, `[...]; any other kind of
   character refuses the word. */
static int han2Rom_translate(const char *in, char *out)
{
    const uint8_t *p = (const uint8_t *)in;
    char           cur[0x100];
    int            ascii = 0, type;

    out[0] = 0;
    while (*p) {
        cur[0] = 0;
        type = getCharType(p);
        switch (type) {
        case KT_HANGUL:
            johabCode2Roman(hangulCode2Johab(p[0], p[1]), cur);
            break;
        case KT_HANJA: {
            uint16_t h = hanjaCode2Hangul(p[0], p[1]);

            johabCode2Roman(hangulCode2Johab((uint8_t)(h >> 8), (uint8_t)h), cur);
            break;
        }
        case KT_ALPHA:
        case KT_DIGIT:
        case KT_PUNCT:
        case KT_SPACE:
            cur[0] = (char)p[0];
            cur[1] = 0;
            ascii  = 1;
            break;
        default:
            return 0;
        }
        strcat(out, cur);
        p += ko_korChar[type][0];
    }
    return ascii ? isValidSPR(out) : 1;
}

/* rom2Han's letter classes. They are memchr over strings counted with their
   nought, so a nought is an onset, a glide, a nucleus and a coda alike, as
   in korrom: a syllable can run on past the end of the text. */
static int isOnset(char c)   { return memchr("kntrmpsch", c, 10) != 0; }
static int isGlide(char c)   { return memchr("wy", c, 3) != 0; }
static int isNucleus(char c) { return memchr("aAeEiIoOuU", c, 11) != 0; }
static int isCoda(char c)    { return memchr("KNTLMPSCHG", c, 11) != 0; }

typedef struct Syllable {
    char onset[0x40];
    char nucleus[4];
    char coda[0x40];
} Syllable;

/* One syllable of Latin from `at': the onset letters, then a glide and a
   vowel or a vowel alone, then the coda letters. The answer is how many
   bytes that took, as a signed byte. */
static int8_t getSyll(const char *in, int8_t at, Syllable *s)
{
    int8_t p = at, q, k = 0;

    s->onset[0] = s->nucleus[0] = s->coda[0] = 0;
    while (in[p] && isOnset(in[p]) && k < 0x3f)
        s->onset[k++] = in[p++];
    s->onset[k] = 0;
    q = p;
    if (isGlide(in[p]) && isNucleus(in[p + 1])) {
        s->nucleus[0] = in[p];
        s->nucleus[1] = in[p + 1];
        s->nucleus[2] = 0;
        q = (int8_t)(p + 2);
    } else if (isNucleus(in[p])) {
        s->nucleus[0] = in[p];
        s->nucleus[1] = 0;
        q = (int8_t)(p + 1);
    }
    k = 0;
    while (in[q + k] && isCoda(in[q + k]) && k < 0x3f) {
        s->coda[k] = in[q + k];
        k++;
    }
    s->coda[k] = 0;
    return (int8_t)((q - at) + k);
}

/* A syllable's number in Unicode's block: initial by 588, medial by 28.
   With no initial it takes the silent one (11), or, with no vowel either,
   the coda lowercased and counted among s_FirstC's filled slots. Nothing is
   range-checked, and the sum is cut to sixteen bits. */
static uint16_t romanCode2JohabTableIdx(const Syllable *s)
{
    int  f = -1, v = -1, c = 0, i, n;
    char low[0x40];

    for (i = 0; i < 19; i++)
        if (!strcmp(ko_firstC2[i], s->onset)) { f = i; break; }
    for (i = 0; i < 21; i++)
        if (!strcmp(ko_secondV2[i], s->nucleus)) { v = i; break; }
    for (i = 0; i < 28; i++)
        if (!strcmp(ko_thirdC2[i], s->coda)) { c = i; break; }
    if (f < 0 && v >= 0) {
        f = 11;
    } else if (f < 0) {
        for (i = 0; s->coda[i]; i++)
            low[i] = (char)(s->coda[i] >= 'A' && s->coda[i] <= 'Z' ? s->coda[i] + 32 : s->coda[i]);
        low[i] = 0;
        for (i = 0, n = 0; i < 32; i++) {
            if (!strcmp(ko_firstC[i], low)) { f = n; break; }
            if (ko_firstC[i][0])
                n++;
        }
    }
    return (uint16_t)(f * 0x24c + v * 0x1c + c);
}

/* Latin back into hangul, a syllable at a time; a byte that starts none is
   copied. The place in the text is a signed byte, as korrom's is, so it is
   good for 127 bytes; korrom then reads before the text, and ours stops. */
static void rom2Han_translate(const char *in, char *out)
{
    int8_t   i = 0, n;
    Syllable s;

    while (i >= 0 && in[i]) {
        n = getSyll(in, i, &s);
        if (n) {
            uint16_t h = ko_johab2hangul[romanCode2JohabTableIdx(&s)];

            *out++ = (char)(h >> 8);
            *out++ = (char)(h & 0xff);
            i = (int8_t)(i + n);
        } else {
            *out++ = in[i];
            i = (int8_t)(i + 1);
        }
    }
    *out = 0;
}

static int32_t ko_mbcs2Rom(EvvRom *r, const char *in, char **out)
{
    KoRom *k = (KoRom *)r;

    if (!han2Rom_translate(in, k->romBuf))
        return 0;
    *out = k->romBuf;
    return 1;
}

/* An SPR goes back as it is; anything else is read as Latin, from a copy
   with noughts after it, since a syllable may run past its end. */
static int32_t ko_rom2Mbcs(EvvRom *r, const char *in, char **out)
{
    KoRom *k = (KoRom *)r;
    char   pad[0x200];
    size_t n = strlen(in);

    if (isValidSPR(in)) {
        *out = (char *)in;
        return 1;
    }
    if (n > sizeof pad - 0x80)
        n = sizeof pad - 0x80;
    memset(pad, 0, sizeof pad);
    memcpy(pad, in, n);
    rom2Han_translate(pad, k->mbcsBuf);
    *out = k->mbcsBuf;
    return 1;
}

/* ---- RomUserDict and the dictionary calls --------------------------- */

#ifndef KORROM_PROBE
#include <sys/stat.h>
#include "eci_key.h"

extern void   *cpp_new(uint32_t n);
extern void    cpp_delete(void *p);
extern int32_t fileFindInPath(const char *name, char *out);

/* A word as a key: hangul and the other pairs as they are, and a printable
   ASCII character as its full-width self (a3 and the byte with its top bit
   set), so that one word written either way is one key. A space of either
   width, a control character or a lone byte above 0x7f refuses the word. */
static int rud_makeKey(const uint8_t *in, int32_t n, char *out, int32_t *len)
{
    int32_t i = 0, o = 0;

    while (i < n) {
        if (isMBCS(in[i], in[i + 1])) {
            if (isDoubleSpace(in[i], in[i + 1]))
                return 0;
            out[o] = (char)in[i];
            out[o + 1] = (char)in[i + 1];
            i += 2;
        } else {
            if (in[i] >= 0x80 || c_space(in[i]) || in[i] < 0x20 || in[i] == 0x7f
                || in[i] == ' ')
                return 0;
            out[o] = (char)0xa3;
            out[o + 1] = (char)(in[i] + 0x80);
            i += 1;
        }
        o += 2;
    }
    o &= ~1;
    out[o] = 0;
    *len = o;
    return 1;
}

/* What the word reading asks: nought when the word cannot be a key, one
   otherwise, with *out the entry's text or nought. */
static int rud_lookup(KoRom *k, const char *word, uint16_t n, char **out)
{
    char        buf[0x110];
    int32_t     len = 0;
    Key         key;
    Translation *t;

    if (n == 0) {
        *out = 0;
        return 1;
    }
    if (n > 0x7f || !rud_makeKey((const uint8_t *)word, n, buf, &len))
        return 0;
    key_ctor(&key, buf, len);
    if (!key.bytes)
        return 0;
    t = sl_search(k->dict, &key);
    *out = t ? t->extra : 0;
    key_dtor(&key);
    return 1;
}

static int validCodeset(int32_t c)
{
    return c == 0 || c == 0xa0800 || c == 0xa0000;
}

static void *ko_newDict(EvvRom *r)
{
    SkipList *l = cpp_new(sizeof *l);

    (void)r;
    if (l)
        sl_ctor(l);
    if (l && !l->head) {
        sl_dtor(l);
        cpp_delete(l);
        l = 0;
    }
    return l;
}

/* The one in force is let go whether or not it was this one: IBM's. */
static void ko_deleteDict(EvvRom *r, void *dict)
{
    if (dict) {
        sl_dtor(dict);
        cpp_delete(dict);
    }
    ((KoRom *)r)->dict = 0;
}

static void ko_setDict(EvvRom *r, void *dict)
{
    ((KoRom *)r)->dict = dict;
}

/* Looked for along the path, then loaded by the name it was given. */
static int32_t ko_loadDict(EvvRom *r, void *dict, int32_t which,
                           const char *name)
{
    char        found[0x1000];
    struct stat st;
    int32_t     n;

    (void)r;
    (void)which;
    if (!fileFindInPath(name, found) || stat(found, &st) != 0 || st.st_size <= 0)
        return -3;
    n = sl_load(dict, name);
    if (n >= 0)
        return 0;
    return n == -1 ? -2 : n == -2 ? -1 : -3;
}

static int32_t ko_saveDict(EvvRom *r, void *dict, int32_t which,
                           const char *name)
{
    int32_t n = sl_save(dict, name);

    (void)r;
    (void)which;
    if (n >= 0)
        return 0;
    return n == -1 ? -2 : n == -2 ? -1 : -3;
}

static int32_t ko_lookupDictExt(EvvRom *r, void *dict, int32_t which,
                                void *word, int32_t wordLen, void **value,
                                int32_t *valueLen, int32_t *pos,
                                int32_t codeset)
{
    char         buf[0x110];
    int32_t      len = 0, rc;
    Key          key;
    Translation *t;

    (void)r;
    (void)which;
    /* The length goes down cut to a byte, and nothing bounds it after. */
    wordLen = validCodeset(codeset) ? (uint8_t)wordLen : 0;
    if (!rud_makeKey(word, wordLen, buf, &len))
        return -15;
    key_ctor(&key, buf, len);
    if (!key.bytes)
        return -2;
    t = sl_search(dict, &key);
    if (t) {
        *value    = t->extra;
        *valueLen = t->extraLen;
        *pos      = t->pos;
        rc = 0;
    } else {
        *value    = 0;
        *valueLen = 0;
        *pos      = 0;
        rc = 5;
    }
    key_dtor(&key);
    return rc;
}

/* An entry put in, or taken out when there is no text for it. The key is
   stored as the word and the text as the extra; the text's length is not
   read. */
static int32_t ko_updateDictExt(EvvRom *r, void *dict, int32_t which,
                                void *word, int32_t wordLen, void *value,
                                int32_t valueLen, int32_t pos,
                                int32_t codeset)
{
    char        buf[0x110];
    int32_t     len = 0, rc;
    Key         key;
    Translation t;

    (void)r;
    (void)which;
    (void)valueLen;
    if (!validCodeset(codeset))
        wordLen = 0;
    if (wordLen > 0x7f)
        return -2;
    if (!rud_makeKey(word, wordLen, buf, &len))
        return -15;
    key_ctor(&key, buf, len);
    if (!key.bytes)
        return -2;
    if (!value) {
        sl_remove(dict, &key);
        key_dtor(&key);
        return 0;
    }
    tr_ctor(&t, "", 1, buf, value, pos);
    rc = t.ok && sl_insert(dict, &key, &t) >= 0 ? 0 : -2;
    tr_dtor(&t);
    key_dtor(&key);
    return rc;
}

static int32_t readEntry(int got, Translation *t, void **word,
                         int32_t *wordLen, void **value, int32_t *valueLen,
                         int32_t *pos)
{
    if (!got) {
        *value = 0;
        *valueLen = 0;
        *pos = 0;
        return 5;
    }
    *word     = t->word;
    *wordLen  = t->wordLen;
    *value    = t->extra;
    *valueLen = t->extraLen;
    *pos      = t->pos;
    return 0;
}

static int32_t ko_findFirstDictExt(EvvRom *r, void *dict, int32_t which,
                                   void **word, int32_t *wordLen,
                                   void **value, int32_t *valueLen,
                                   int32_t *pos, int32_t codeset)
{
    Key *k = 0;
    Translation *t = 0;
    int got;

    (void)r; (void)which; (void)codeset;
    got = sl_getFirst(dict, &k, &t);
    return readEntry(got, t, word, wordLen, value, valueLen, pos);
}

static int32_t ko_findNextDictExt(EvvRom *r, void *dict, int32_t which,
                                  void **word, int32_t *wordLen,
                                  void **value, int32_t *valueLen,
                                  int32_t *pos, int32_t codeset)
{
    Key *k = 0;
    Translation *t = 0;
    int got;

    (void)r; (void)which; (void)codeset;
    got = sl_getNext(dict, &k, &t);
    return readEntry(got, t, word, wordLen, value, valueLen, pos);
}
#define KO_DICT_OPS ko_newDict, ko_deleteDict, ko_setDict, ko_loadDict, \
    ko_saveDict, ko_lookupDictExt, ko_updateDictExt, ko_findFirstDictExt, \
    ko_findNextDictExt, ko_mbcs2Rom, ko_rom2Mbcs
#else
static int rud_lookup(KoRom *k, const char *word, uint16_t n, char **out)
{
    (void)k; (void)word; (void)n;
    *out = 0;
    return 1;
}
#define KO_DICT_OPS 0
#endif

/* ---- the RomInstance ------------------------------------------------ */

static int32_t ko_addText(EvvRom *r, const char *text, int32_t len,
                          int32_t flag)
{
    KoRom *k = (KoRom *)r;

    if (!text || !len)
        return 1;
    k->inputType = (uint8_t)flag;
    if (k->codeset != 0 && k->codeset != 0xa0800 && k->codeset != 0xa0000)
        return 0;
    if (len < 0)
        len = (int32_t)strlen(text);
    if (len) {
        k->waiting        = text;
        k->waitingLen     = (uint32_t)len;
        k->waitingCodeset = k->codeset;
    }
    return 1;
}

static int32_t ko_insertIndex(EvvRom *r)
{
    return im_push((KoRom *)r, 0, 0);
}

static int32_t ko_addParam(EvvRom *r, const char *text, int32_t len)
{
    if (!text || !len)
        return 1;
    return im_push((KoRom *)r, text, len);
}

static int32_t ko_stop(EvvRom *r)
{
    ((KoRom *)r)->stopped = 1;
    return 1;
}

/* Waits for a sentence in progress to come out, then drops the text and
   lets speech start again. */
static int32_t ko_resume(EvvRom *r)
{
    KoRom *k = (KoRom *)r;

    while (k->busy)
        th_sleep(100, 0);
    im_remove(k);
    kta_setText(k, 0, 0);
    k->stopped = 0;
    return 1;
}

static void ko_release(EvvRom *r)
{
    KoRom *k = (KoRom *)r;

    while (k->head)
        im_pop(k);
    tokens_removeall(k);
    free(k->text);
    free(k->join);
    free(k->out);
    free(k->uni);
    free(k->wide);
    free(k);
}

static const EvvRomOps KO_OPS = {
    ko_release, ko_addText, ko_insertIndex, ko_processSentence, ko_stop,
    ko_resume, ko_UCS2ToMBCS, ko_setParam, ko_getParam, ko_clearErrors,
    ko_progStatus, ko_errorMessage, ko_addParam, KO_DICT_OPS,
    /* 6.1 romanizes the root volume's words and no other's */
    .rootOnly = 1,
    .MBCSToUCS2 = ko_MBCSToUCS2,
};

EvvRom *ko_rom_new(const char *dir)
{
    KoRom *k = calloc(1, sizeof *k);

    (void)dir;
    if (!k)
        return 0;
    k->base.ops = &KO_OPS;
    k->codeset  = 0xa0000;
    k->dictOn   = 1;
    k->fresh    = 1;
    return &k->base;
}

#ifdef KORROM_PROBE_DICT
static EvvRom *g_r;
#define DICT_NEW() g_r->ops->newDict(g_r)
#define DICT_SET(d) g_r->ops->setDict(g_r, d)
#define DICT_LOAD(d, w, f) g_r->ops->loadDict(g_r, d, w, f)
#define DICT_SAVE(d, w, f) g_r->ops->saveDict(g_r, d, w, f)
#define DICT_LOOKUP(d, w, k, kl, v, vl, p, c) g_r->ops->lookupDictExt(g_r, d, w, k, kl, v, vl, p, c)
#define DICT_UPDATE(d, w, k, kl, v, vl, p, c) g_r->ops->updateDictExt(g_r, d, w, k, kl, v, vl, p, c)
#define DICT_FIRST(d, w, k, kl, v, vl, p, c) g_r->ops->findFirstDictExt(g_r, d, w, k, kl, v, vl, p, c)
#define DICT_NEXT(d, w, k, kl, v, vl, p, c) g_r->ops->findNextDictExt(g_r, d, w, k, kl, v, vl, p, c)
#define DICT_M2R(i, o) g_r->ops->mbcs2Rom(g_r, i, o)
#define DICT_R2M(i, o) g_r->ops->rom2Mbcs(g_r, i, o)
#define DICT_U2M(i, o, f) g_r->ops->UCS2ToMBCS(g_r, i, o, f)
#include "../../tools/syn61/rom/dictcmd.h"
#endif

#ifdef KORROM_PROBE_MAIN
/* The same driving as tools/syn61/rom/korprobe.c gives korrom.dll, so the
   two can be diffed line for line. */
int main(int argc, char **argv)
{
    static char line[65536];
    EvvRom     *r;
    FILE       *f;
    int         n = 0, flag = 1, annotated = argc > 2 ? atoi(argv[2]) : 0;

    if (argc < 2 || !(f = fopen(argv[1], "rb")))
        return 2;
    r = ko_rom_new("");
    r->ops->setParam(r, 2, 0xa0000);
#ifdef KORROM_PROBE_DICT
    g_r = r;
#endif
    while (fgets(line, sizeof line, f)) {
        size_t len = strlen(line);

        n++;
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        if (!len)
            continue;
#ifdef KORROM_PROBE_DICT
        if (line[0] == '@' && strchr("NDECULWVOMRX", line[1])) {
            dict_cmd(n, line, (int)len);
            fflush(stdout);
            continue;
        }
#endif
        if (line[0] == '@') {
            if (line[1] == 'I')
                r->ops->insertIndex(r);
            else if (line[1] == 'P')
                r->ops->addParam(r, line + 2, (int32_t)len - 2);
            else if (line[1] == 'F')
                flag = atoi(line + 2);
            else if (line[1] == 'A')
                annotated = atoi(line + 2);
            if (line[1] != 'S')
                continue;
        } else
            r->ops->addText(r, line, (int32_t)len, flag);
        for (int i = 0; i < 1000; i++) {
            char *out = 0;

            if (r->ops->processSentence(r, &out, annotated) != 2)
                break;
            printf("%d\t%s\n", n, out ? out : "");
        }
    }
    return 0;
}

int32_t th_sleep(int32_t ms, int32_t kind)
{
    (void)ms;
    (void)kind;
    return 0;
}

#ifdef KORROM_PROBE_DICT
void *cpp_new(uint32_t n) { return malloc(n ? n : 1); }
void cpp_delete(void *p) { free(p); }
int32_t fileFindInPath(const char *name, char *out)
{
    FILE *f = fopen(name, "rb");

    if (!f)
        return 0;
    fclose(f);
    strcpy(out, name);
    return 1;
}
#endif
#endif
