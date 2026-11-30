/* Mandarin's romanizer, transcribed from ETI Eloquence 6.1's chsrom.dll.
 *
 * 6.1 reads Mandarin through chsrom: a RomInstance whose methods forward to
 * a RomInstParam and to a Romanizer. The Romanizer cuts the text into
 * sentences (SentenceUtil, TextFilter), cuts each sentence into words with
 * the dictionary (TextProcessor, ChiDict, SpecDict), and writes each word as
 * pinyin with its tones for the rules, after an annotation giving its part
 * of speech (PinYinOutput): `gb_jin1tian1 for 今天.
 *
 * Windows' chsrom.dll (6.1.0.2) is the original and the oracle; Apple's
 * build of the same romanizer kept its symbols, and it is the map. The two
 * hold the same tables (Windows packs the index entries into five bytes
 * where Apple pads them to six) and every name below is Apple's. The tables
 * are in rom/zhcn/chsdata.c, written out of chsrom.dll by
 * tools/module/chsrom.py.
 *
 * The objects are folded into one record, ZhRom, since nothing outside
 * reaches any of them on its own; each field says whose it was. The code
 * that is the same as korrom's -- RomInstParam, the InputManager, the queue
 * of marks -- is written the same way as rom/kokr/korrom.c has it.
 *
 * The C library is MSVCRT's in the C locale, which is what chsrom.dll calls:
 * nothing above 0x7f is a letter, a digit, a space or punctuation, and
 * bsearch probes the way Microsoft's does, which decides which of two equal
 * keys is found.
 *
 * It answers as chsrom.dll does, sentence for sentence, over the four code
 * sets, both annotation modes, index marks, parameters and text cut
 * anywhere, and UCS2ToMBCS does over every code point; tools/syn61/rom's
 * fuzz.py and cmp.sh hold the two against each other, with the probe at the
 * end of this file built with CHSROM_PROBE_MAIN. Where it is not chsrom.dll:
 *
 *   - exchangeProperty keeps the list's tail right when the two words it
 *     swaps are the whole list. chsrom leaves the tail where it was, and a
 *     money sign before a number that is all of a sentence ("$5", "＄８",
 *     "￥3") then crashes it in annotated mode.
 *   - Parameters waiting to be written go straight onto the output, where
 *     chsrom gathers them in 97 bytes of stack and crashes when enough wait
 *     in pinyin-input mode.
 *   - The flag behind `ic and `ip starts set. chsrom never sets it, so
 *     whether its first sentence begins `ic depends on what its heap held;
 *     under 6.1's own eci.dll it is set, and an instance's first Chinese
 *     sentence goes to the rules as `ic. Driven bare, the DLL can as well
 *     come up with it clear. And `ic goes out only with text, where chsrom
 *     would spend it on parameters alone: 6.1's interface gives it none
 *     before the first sentence, and ours gives it its settings.
 *   - Three places that would read or write outside a buffer on input no
 *     test has reached (spec31 with no pinyin, AA after a word with none,
 *     a doubled verb with none) do nothing instead. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "eci_rom.h"
#include "eci_key.h"
#include "chsrom.h"

extern int32_t th_sleep(int32_t ms, int32_t kind);

typedef struct ZhRom ZhRom;

/* The error bits RomInstParam keeps. */
#define ZE_MEMORY      1
#define ZE_UNKNOWNCHAR 0x40

static void setError(ZhRom *z, int32_t e);

/* ---- the C library ------------------------------------------------- */

static int c_alpha(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static int c_digit(int c) { return c >= '0' && c <= '9'; }
static int c_space(int c) { return c == ' ' || (c >= 9 && c <= 13); }
static int c_punct(int c) { return c > 0x20 && c < 0x7f && !c_alpha(c) && !c_digit(c); }
static int c_lower(int c) { return c >= 'a' && c <= 'z'; }
static int c_tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; }

/* MSVCRT's bsearch, whose order of probes is what decides between equal
   keys. */
static const void *ms_bsearch(const void *key, const void *base, size_t num,
                              size_t width,
                              int (*cmp)(const void *, const void *))
{
    const char *lo = base, *hi = (const char *)base + (num - 1) * width, *mid;
    size_t      half;
    int         r;

    if (num == 0)
        return 0;
    while (lo <= hi) {
        if ((half = num / 2) != 0) {
            mid = lo + (num & 1 ? half : half - 1) * width;
            if ((r = cmp(key, mid)) == 0)
                return mid;
            if (r < 0) {
                hi  = mid - width;
                num = num & 1 ? half : half - 1;
            } else {
                lo  = mid + width;
                num = half;
            }
        } else if (num) {
            return cmp(key, lo) ? 0 : lo;
        } else {
            break;
        }
    }
    return 0;
}

/* ---- the character classes (chiutil) -------------------------------- */

/* What getCharType answers. */
enum {
    CT_NONE = 0, CT_QUOTE = 1, CT_SPACE = 2, CT_ALPHA = 3, CT_DIGIT = 4,
    CT_PUNCT = 5, CT_HIGH = 8, CT_HALF = 9, CT_GBSYMB = 0x3f, CT_HANZI = 0x40
};

/* getAnsiCharType: a backquote, or a backslash before one, starts an
   annotation. */
static int getAnsiCharType(const uint8_t *p)
{
    uint8_t c = p[0];

    if (c & 0x80)
        return CT_HIGH;
    if (c == '`' || (c == '\\' && p[1] == '`'))
        return CT_QUOTE;
    if (c_alpha(c))
        return CT_ALPHA;
    if (c_digit(c))
        return CT_DIGIT;
    if (c_space(c))
        return CT_SPACE;
    return c_punct(c) ? CT_PUNCT : CT_NONE;
}

/* A GB2312 symbol is lead a1-af, a hanzi lead b0-fe, both with a trail of
   a1 or more; a lead with a trail below 0x80 is half a character, and
   anything else above 0x7f is a byte of its own. */
static int getCharType(const char *s)
{
    const uint8_t *p = (const uint8_t *)s;
    uint8_t        b = p[0], c;

    if (!b)
        return CT_NONE;
    if (!(b & 0x80))
        return getAnsiCharType(p);
    c = p[1];
    if (!(c & 0x80))
        return CT_HALF;
    if ((uint8_t)(b - 0xa1) <= 0x0e && c > 0xa0)
        return CT_GBSYMB;
    if (c < 0xa1 || (uint8_t)(b - 0xb0) >= 0x4f)
        return CT_HIGH;
    return CT_HANZI;
}

static int charLen(const char *s)
{
    return (unsigned)(getCharType(s) - CT_GBSYMB) < 2 ? 2 : 1;
}


static int isReturn(const char *s)
{
    uint8_t c = (uint8_t)s[0];

    if (!c)
        return 0;
    if (c == '\r' && s[1] == '\n')
        return 2;
    return c == '\n' || c == '\r';
}

/* Spaces, ASCII or ideographic (a1a1), from s for at most n bytes: the
   answer is the bytes, *chars the spaces. */
static int countChiSpace(const char *s, int *chars, int n)
{
    int i = 0;

    *chars = 0;
    while (i < n) {
        uint8_t c = (uint8_t)*s;

        if (!(c & 0x80)) {
            if (!c_space(c))
                break;
            i++;
            s++;
        } else if (c == 0xa1 && (uint8_t)s[1] == 0xa1) {
            i += 2;
            s += 2;
        } else {
            break;
        }
        (*chars)++;
    }
    return i;
}

static const char ansiSeperator[] = ",.;!?";
static const char chiSeperator2[9][3] = {
    "\xa1\xa3", "\xa3\xbf", "\xa3\xa1", "\xa3\xac", "\xa3\xae", "\xa3\xbb",
    "\xa1\xa2", "\xa1\xad", "\xa3\xba"
};

/* One for an ASCII sentence end, two for a GB2312 one. */
static int isChiSentSeptor(const char *s)
{
    int i;

    if (!*s)
        return 0;
    if (!(*s & 0x80))
        return memchr(ansiSeperator, *s, 6) != 0;
    for (i = 0; i < 9; i++)
        if (!strncmp(s, chiSeperator2[i], 2))
            return 2;
    return 0;
}

/* The tone is the last digit; the answer points at it, or at the last
   character if the one before that is a digit. */
static const char *getToneFromPinyin(const char *s)
{
    int n = (int)strlen(s);

    if (!((uint8_t)s[n - 2] & 0x80) && c_digit((uint8_t)s[n - 2]))
        return s + n - 2;
    return s + n - 1;
}

static const char *prevChar(const char *p, const char *start)
{
    const char *q;

    if (p <= start)
        return 0;
    q = (p[-1] & 0x80) ? p - 2 : p - 1;
    if (p - 1 == start)
        q = p - 1;
    return q;
}

static const char *nextChar(const char *p, const char *start)
{
    if (start + strlen(start) < p)
        return 0;
    return p + ((*p & 0x80) ? 2 : 1);
}

/* ---- PinYin --------------------------------------------------------- */

static const char consonantTB[23][3] = {
    "zh", "ch", "sh", "b", "p", "m", "f", "d", "t", "n", "l", "z", "c", "s",
    "r", "j", "q", "x", "g", "k", "h", "y", "w"
};
static const char vowelTB[35][5] = {
    "iang", "iong", "uang", "ang", "eng", "ing", "iao", "ian", "ong", "uan",
    "uai", "uei", "uue", "ai", "ao", "an", "er", "ei", "en", "ia", "ie", "in",
    "iu", "ou", "ua", "uo", "ui", "uu", "un", "ue", "a", "e", "i", "o", "u"
};

/* A run of two-byte codes as pinyin: an initial (0xff for none), then a
   final and its tone as one byte, the tone fifty to a step. A tone of five
   or more ends in a bare 5. */
static void Code2Pinyin(const uint8_t *code, char *out, int n)
{
    int i;

    for (i = 0; i < (n > 0 ? n : 0); i++) {
        uint8_t c = code[2 * i], v = code[2 * i + 1];
        uint8_t tone = (uint8_t)((v / 50) | '0');

        if (c != 0xff) {
            strcpy(out, consonantTB[c]);
            out += strlen(consonantTB[c]);
        }
        if (tone >= '5') {
            out[0] = '5';
            out[1] = 0;
            out += 1;
        } else {
            out += sprintf(out, "%s%c", vowelTB[v % 50], tone);
        }
    }
}

/* ---- WordProperty, WordsPropertyList, PinYinBuffer ------------------ */

/* A word: its type is the character type it began with, 2 for spaces, and
   0 for nothing yet. */
typedef struct WordProp WordProp;
struct WordProp {
    uint8_t     len;     /* its characters, as the dictionary counts them */
    char        gcat;    /* its part of speech */
    uint16_t    bytes;   /* how many bytes of the text it covers */
    uint16_t    chars;   /* and how many characters */
    int         type;
    uint32_t    flags;
    const char *src;     /* where in the text it starts */
    char       *pinyin;  /* what it is said as, in PinYinBuffer */
    WordProp   *prev, *next;
};

#define WP_SPECDIGIT 0x100000u
#define WP_USERDICT  0x10000000u

/* Five blocks, the first 0x500 bytes and each after it 0x500 longer, given
   out in order and taken back all at once. */
typedef struct PinYinBuffer {
    char *block[5];
    int   cur, used;
} PinYinBuffer;

static void pyb_init(PinYinBuffer *b)
{
    memset(b, 0, sizeof *b);
    b->block[0] = calloc(1, 0x500);
}

static void pyb_free(PinYinBuffer *b)
{
    int i;

    for (i = 0; i < 5; i++)
        free(b->block[i]);
}

static void pyb_reset(PinYinBuffer *b)
{
    int i;

    b->cur = b->used = 0;
    for (i = 1; i < 5; i++) {
        free(b->block[i]);
        b->block[i] = 0;
    }
    memset(b->block[0], 0, 0x500);
}

/* Room for n more bytes after old, which grows where it stands when it was
   the last thing given out and there is room; otherwise a new place big
   enough for old and n. */
static char *pyb_get(PinYinBuffer *b, int n, const char *old)
{
    int used = b->used, extra = 0, len, total, cur;

    if (old && (len = (int)strlen(old)) != 0) {
        extra = len;
        if (old + len - b->block[b->cur] + 1 == used
            && 0x500 + b->cur * 0x500 - used > n - len) {
            b->used = used + n;
            return (char *)old;
        }
    }
    total   = n + extra;
    b->used = used + total + 1;
    cur     = b->cur;
    if (b->used < (cur + 1) * 0x500)
        return b->block[cur] + used;
    b->cur = cur + 1;
    if (cur > 3)
        return 0;
    b->used           = total + 1;
    b->block[cur + 1] = calloc(1, (cur + 2) * 0x500);
    return b->block[cur + 1];
}

#define WPL_PROPS 128

typedef struct WordsPropertyList {
    WordProp     prop[WPL_PROPS];
    WordProp    *head, *tail;
    PinYinBuffer pyb;
    int          count, maxIdx;
} WordsPropertyList;

static void wpl_reset(WordsPropertyList *l)
{
    l->count = 0;
    memset(l->prop, 0, sizeof l->prop);
    l->head = l->tail = 0;
    l->maxIdx = -1;
    pyb_reset(&l->pyb);
}

/* The next slot free: past the highest used while there is one, then the
   first whose prev is empty (as chsrom has it, the head's among them). */
static int wpl_nextIndex(WordsPropertyList *l)
{
    int i, n = l->maxIdx + 1;

    if (l->maxIdx <= 0x7e && n != -1)
        return n;
    if (l->count == n)
        return -1;
    for (i = 0; i < WPL_PROPS; i++)
        if (!l->prop[i].prev)
            return i;
    return WPL_PROPS;
}

static WordProp *wpl_newProp(WordsPropertyList *l)
{
    WordProp *p;
    int       i = 0;

    if (!l->head)
        l->head = &l->prop[0];
    else if ((i = wpl_nextIndex(l)) == -1)
        return 0;
    p = &l->prop[i];
    if (l->tail)
        l->tail->next = p;
    p->prev = l->tail;
    l->tail = p;
    if (l->maxIdx < i)
        l->maxIdx = i;
    l->count++;
    return p;
}

static WordProp *wpl_insertProp(WordsPropertyList *l, WordProp *after)
{
    WordProp *p;
    int       i;

    if (!after)
        return 0;
    if (l->tail == after)
        return wpl_newProp(l);
    if ((i = wpl_nextIndex(l)) == -1)
        return 0;
    p             = &l->prop[i];
    p->next       = after->next;
    after->next   = p;
    p->prev       = after;
    p->next->prev = p;
    if (l->maxIdx < i)
        l->maxIdx = i;
    l->count++;
    return p;
}

static void wpl_deleteProp(WordsPropertyList *l, WordProp *p)
{
    if (!p)
        return;
    if (l->head == p) {
        if (l->tail == p) {
            wpl_reset(l);
            return;
        }
        l->head       = p->next;
        l->head->prev = 0;
    } else if (l->tail == p) {
        l->tail       = p->prev;
        l->tail->next = 0;
    } else {
        p->prev->next = p->next;
        p->next->prev = p->prev;
    }
    memset(p, 0, sizeof *p);
    l->count--;
}

/* How getTypeLevel ranks a word's type when two become one: hanzi above
   ASCII text above digits above symbols above the rest. */
static int getTypeLevel(int t)
{
    switch (t) {
    case 1: case 3: case 0x3e: return 4;
    case 0x40: return 5;
    case 0x3f: return 1;
    case 4: return 2;
    default: return 0;
    }
}

static void wpl_mergeType(WordProp *a, const WordProp *b)
{
    if (getTypeLevel(a->type) < getTypeLevel(b->type)) {
        a->type = b->type;
        a->gcat = b->gcat;
    }
}

/* Adds n bytes of s to what p is said as (all of it for n of -1). */
static int wpl_addPinyin(WordsPropertyList *l, WordProp *p, const char *s,
                         int n)
{
    char *b;

    if (!s)
        return 1;
    if (n == -1)
        n = (int)strlen(s);
    if (p->pinyin) {
        if (!(b = pyb_get(&l->pyb, n, p->pinyin)))
            return 0;
        if (b != p->pinyin)
            strcpy(b, p->pinyin);
        strncat(b, s, n);
    } else {
        if (!(b = pyb_get(&l->pyb, n, 0)))
            return 0;
        strncpy(b, s, n);
    }
    p->pinyin = b;
    return 1;
}

/* p and the word after it as one word. */
static int wpl_mergeProp(WordsPropertyList *l, WordProp *p)
{
    WordProp   *n = p ? p->next : 0;
    const char *s;
    int         len;

    if (!p->pinyin && p->type != 2 && !(p->src[0] & 0x80))
        wpl_addPinyin(l, p, p->src, p->bytes);
    if (!n)
        return 0;
    if (n->pinyin) {
        s   = n->pinyin;
        len = (int)strlen(s);
    } else if (n->type != 2 && !(n->src[0] & 0x80)) {
        s   = n->src;
        len = n->bytes;
    } else {
        return 0;
    }
    if (!wpl_addPinyin(l, p, s, len))
        return 0;
    p->bytes += n->bytes;
    p->chars += n->chars;
    p->len   += n->len;
    p->flags |= n->flags;
    wpl_mergeType(p, n);
    p->next = n->next;
    wpl_deleteProp(l, n);
    return 1;
}

static void wpl_exchangeProperty(WordsPropertyList *l, WordProp *a,
                                 WordProp *b)
{
    WordProp *an, *bn, *ap;

    /* chsrom moves the tail only when neither word is the head, so that
       two words that are the whole list ("$5") leave it on the word now
       first, and the merge that follows dies on it in chsrom.dll. Both
       ends are kept right here. */
    if (l->head == a)
        l->head = b;
    else if (l->head == b)
        l->head = a;
    if (l->tail == a)
        l->tail = b;
    else if (l->tail == b)
        l->tail = a;
    an = a->next;
    if (an == b) {
        b->prev = a->prev;
        a->prev = b;
        a->next = b->next;
        b->next = a;
        if (a->next)
            a->next->prev = a;
        if (b->prev)
            b->prev->next = b;
        return;
    }
    bn = b->next;
    if (bn == a) {
        a->prev = b->prev;
        b->prev = a;
        b->next = an;
        a->next = b;
        if (b->next)
            b->next->prev = b;
        if (a->prev)
            a->prev->next = a;
        return;
    }
    ap      = a->prev;
    a->prev = b->prev;
    b->prev = ap;
    a->next = bn;
    b->next = an;
    if (a->next)
        a->next->prev = a;
    if (a->prev)
        a->prev->next = a;
    if (b->prev)
        b->prev->next = b;
    if (b->next)
        b->next->prev = b;
}

/* Whether a word of part of speech gcat comes before p (dir '1'), after it
   (dir '2'), or on either side (anything else). */
static int wpl_lookupGcat(WordProp *p, char gcat, char dir)
{
    WordProp *q;

    if (dir != '2') {
        for (q = p; q && (q = q->prev) != 0;)
            if (q->gcat == gcat)
                return 1;
        if (dir == '1')
            return 0;
    }
    for (q = p; q && (q = q->next) != 0;)
        if (q->gcat == gcat)
            return 1;
    return 0;
}

static int wpl_changePinyin(WordsPropertyList *l, WordProp *p, const char *s)
{
    int   n   = (int)strlen(s);
    char *old = p->pinyin;

    if ((old ? (int)strlen(old) : 0) < n) {
        p->pinyin = 0;
        return wpl_addPinyin(l, p, s, -1);
    }
    strncpy(old, s, n);
    old[n] = 0;
    return 1;
}

static int wpl_clearPropsAfter(WordsPropertyList *l, WordProp *p)
{
    if (!p)
        return 0;
    while (l->tail != p) {
        WordProp *t = l->tail->prev;

        memset(l->tail, 0, sizeof *l->tail);
        l->tail = t;
        l->count--;
    }
    p->next = 0;
    return 1;
}

static WordProp *getPrevNoSpace(WordProp *p)
{
    while (p && (p = p->prev) != 0)
        if (p->type != 2)
            return p;
    return 0;
}

static WordProp *getNextNoSpace(WordProp *p)
{
    while (p && (p = p->next) != 0)
        if (p->type != 2)
            return p;
    return 0;
}


/* ---- more of chiutil ------------------------------------------------ */

/* Pinyin written in the text, letters and a tone of 0 to 4 after any
   spaces: the answer is its length with the spaces and the tone, or -1.
   As chsrom has it, the letters it checks are copied from where the
   spaces began. */
static int isPinYin(const char *s)
{
    int   k = 0, n = 0, i, cl, found;
    char *buf;
    uint8_t c;

    while (!((uint8_t)s[k] & 0x80) && c_space((uint8_t)s[k]))
        k++;
    while (!((uint8_t)s[k + n] & 0x80) && c_alpha((uint8_t)s[k + n]))
        n++;
    c = (uint8_t)s[k + n];
    if ((uint8_t)(c - 0x35) < 0xfb || n <= 0)
        return -1;
    buf = malloc(n + 1);
    for (i = 0; i < n; i++)
        buf[i] = (char)c_tolower((uint8_t)s[i]);
    buf[n] = 0;
    cl = 0;
    for (i = 0; i < 23; i++) {
        int l = (int)strlen(consonantTB[i]);

        if (!strncmp(buf, consonantTB[i], l)) {
            cl = l;
            break;
        }
    }
    if (n == cl) {
        int r = (n == 1 && buf[0] == 'm') ? k + 1 + n : -1;

        free(buf);
        return r;
    }
    found = 0;
    for (i = 0; i < 35; i++)
        if (!strncmp(buf + cl, vowelTB[i], n - cl)) {
            found = 1;
            break;
        }
    free(buf);
    return found ? k + 1 + n : -1;
}

static int isChiDigit(const char *s)
{
    return (uint8_t)s[0] == 0xa3 && (uint8_t)((uint8_t)s[1] + 0x50) < 10;
}

static int isChiSpace(const char *s)
{
    uint8_t c = (uint8_t)s[0];

    if (!(c & 0x80))
        return c_space(c);
    return c == 0xa1 && (uint8_t)s[1] == 0xa1;
}




/* binaryLookupWord: the entry of width bytes among count whose first cmp
   bytes are key's. */
static const uint8_t *lookupKey;
static int            lookupLen;

static int CJKStrComparator(const void *a, const void *b)
{
    (void)a;
    return strncmp((const char *)lookupKey, b, lookupLen);
}

static const uint8_t *binaryLookupWord(const char *key, const uint8_t *base,
                                       int cmp, int count, int width)
{
    lookupKey = (const uint8_t *)key;
    lookupLen = cmp;
    return ms_bsearch(key, base, count, width, CJKStrComparator);
}

/* ---- ChiDict -------------------------------------------------------- */

/* The first hanzi of each of the twenty index tables, counted from b0a1. */
static int indexRange[ZH_TABLES + 1];

static void initDicts(void)
{
    int i, s = 0;

    indexRange[0] = 0;
    for (i = 0; i < ZH_TABLES; i++)
        indexRange[i + 1] = (s += zh_indEntries[i]);
}

static int getGBIndexFromKey(const char *k)
{
    uint8_t b0 = (uint8_t)k[0], b1 = (uint8_t)k[1];

    if (b0 < 0xb0)
        return -1;
    return (uint16_t)(b0 - 0xb0) * 0x5e + (uint16_t)(b1 - 0xa1);
}

static int WhichLexTB(int idx)
{
    int i;

    if (idx < 0 || indexRange[ZH_TABLES] <= idx)
        return -1;
    for (i = ZH_TABLES - 1; i >= 0; i--)
        if (indexRange[i] <= idx)
            return i;
    return -1;
}

/* A hanzi's five bytes: its pinyin code, its part of speech, and where its
   words are in its lexicon. */
static const uint8_t *getGBIndexEntryFromKey(const char *k)
{
    int idx = getGBIndexFromKey(k), t = WhichLexTB(idx);

    if (t == -1)
        return 0;
    return zh_indTB[t] + 5 * (idx - indexRange[t]);
}

static unsigned entryOffset(const uint8_t *e)
{
    return e[3] | e[4] << 8;
}

enum { CD_INDEX = 1, CD_SYMB = 2, CD_HOMO = 3 };

/* What the dictionary has for the n characters at key: for CD_INDEX the
   hanzi's entry (n of 1) or the word in its lexicon, which is its
   characters after the first and its part of speech; for CD_SYMB a
   symbol; for CD_HOMO a word read otherwise than one by one. */
static const uint8_t *wordLookup(int type, const char *key, unsigned n)
{
    const uint8_t *e, *lex, *base;
    int            i, t, count, width, pos;

    n &= 0xffff;
    if (type == CD_HOMO) {
        base = zh_homoTB;
        for (i = 0; i < (int)n - 2; i++)
            base += zh_homoSize[i] * zh_homoEntries[i];
        return binaryLookupWord(key, base, 2 * n, zh_homoEntries[n - 2],
                                zh_homoSize[n - 2]);
    }
    if (type == CD_SYMB)
        return binaryLookupWord(key, zh_symbTB, 2, zh_symbEntries,
                                zh_symbSize);
    if (type != CD_INDEX)
        return 0;
    e = getGBIndexEntryFromKey(key);
    if (n == 1)
        return e;
    if (!e || entryOffset(e) == 0xffff)
        return 0;
    t = WhichLexTB(getGBIndexFromKey(key));
    if (t == -1 || n < 2 || n > 8)
        return 0;
    lex = zh_lexTB[t] + entryOffset(e);
    /* Lexicon::getLexicon: seven counts, then the lists in order. */
    pos = 14;
    for (i = 0; i < (int)n - 2; i++)
        pos += (2 * i + 3) * (lex[2 * i] | lex[2 * i + 1] << 8);
    count = lex[2 * (n - 2)] | lex[2 * (n - 2) + 1] << 8;
    if (!count)
        return 0;
    width = 2 * n - 1;
    return binaryLookupWord(key + 2, lex + pos, 2 * (n - 1), count, width);
}

/* A word's part of speech: its own for one hanzi ('U' if it has none), the
   lexicon's for more, and 0 for none or for text too short. */
static int getWordGcat(ZhRom *z, const char *w, unsigned n)
{
    const uint8_t *e;

    n &= 0xffff;
    if (strlen(w) < 2 * (size_t)n)
        return 0;
    if (n == 1) {
        if (!(e = getGBIndexEntryFromKey(w))) {
            setError(z, ZE_UNKNOWNCHAR);
            return 0;
        }
        return (signed char)(e[2] ? e[2] : 'U');
    }
    if (!(e = wordLookup(CD_INDEX, w, n)))
        return 0;
    return (signed char)e[2 * n - 2];
}

static void getPinyinFromKey(const char *k, char *out)
{
    const uint8_t *e = getGBIndexEntryFromKey(k);

    if (e && (e[2] || e[0])) {
        Code2Pinyin(e, out, 1);
        out[7] = 0;
    }
}

/* Big5 to GB2312: a Big5 character's place in the table, -2 for a lead
   byte below a1, -3 for a trail outside 40-7e and a1-fe, -1 past the
   table. */
static int getBIG5IndexFromKey(const uint8_t *k)
{
    uint8_t b = k[0], c = k[1];
    int     d, i;

    if ((uint8_t)(b + 1) < 0xa2)
        return -2;
    if ((uint8_t)(c - 0x40) < 0x3f)
        d = -0x40;
    else if ((uint8_t)(c + 0x5f) <= 0x5d)
        d = -0x62;
    else
        return -3;
    i = b * 0x9e + d + c - 0x635e;
    return i < zh_big5Size ? i : -1;
}

static int BIG5ToGBConverter(const char *in, unsigned n, char *out)
{
    unsigned i = 0;

    memset(out, 0, n);
    while (i < n && *in) {
        unsigned step;

        if ((uint8_t)*in < 0xa1) {
            *out++ = *in++;
            step   = 1;
        } else {
            int off = getBIG5IndexFromKey((const uint8_t *)in);

            step = (unsigned)(off + 3) < 2 ? 1 : 2;
            if (off >= 0)
                strncpy(out, (const char *)zh_big5TB + 2 * off, 2);
            else
                *out = ' ';
            in  += step;
            out += strlen(out);
        }
        i += step;
    }
    return 1;
}

/* ---- ThreeWordProperty and its list --------------------------------- */

/* Three words in a row as findFirstWord tries them, each its length and
   part of speech, and which came from the user dictionary. */
typedef struct ThreeWord {
    uint8_t w[3][2];
    uint8_t ud;
} ThreeWord;

typedef struct ThreeWordList {
    ThreeWord e[30];
    int       last;
    uint8_t   empty;
} ThreeWordList;

static void twp_setWord(ThreeWord *t, int i, uint8_t len, uint8_t gcat,
                        uint8_t ud)
{
    uint8_t f = t->ud, bit;

    t->w[i][0] = len;
    t->w[i][1] = gcat;
    if (f | ud) {
        bit   = (uint8_t)(1 << (2 - i));
        t->ud = f & (uint8_t)~bit;
        if (ud)
            t->ud = f | bit;
    }
}

static void twl_init(ThreeWordList *l)
{
    memset(l->e, 0, sizeof l->e);
    l->empty = 1;
    l->last  = -1;
}

static void twl_reset(ThreeWordList *l)
{
    if (!l->empty)
        twl_init(l);
}

static void twl_addValue(ThreeWordList *l, const ThreeWord *t)
{
    if (l->last > 0x1b)
        return;
    l->e[++l->last] = *t;
    l->empty        = 0;
}

/* The best of the tries: the most characters in three words, then whoever
   leaves no third word, then the two first words nearest in length, then
   the longer first word, then the user dictionary's. */
static void twl_getWord(ThreeWordList *l, WordProp *out)
{
    int     i, bestSum = 0, bestLen1 = 0;
    uint8_t b1 = 0, b2 = 0, b3 = 0, bud = 0, bgcat = 0;

    for (i = 0; i <= l->last; i++) {
        const ThreeWord *e = &l->e[i];
        uint8_t l1 = e->w[0][0], l2 = e->w[1][0], l3 = e->w[2][0];
        int     sum = l1 + l2 + l3, take = 0;

        if (bestSum < sum) {
            bestLen1 = l1;
            bestSum  = sum;
            take     = 1;
        } else if (sum == bestSum) {
            if (b3 && !l3) {
                take = 1;
            } else if (b3 == l3) {
                int dn = l1 >= l2 ? l1 - l2 : l2 - l1;
                int db = b1 - b2 < 0 ? b2 - b1 : b1 - b2;

                if (dn < db || bestLen1 < l1)
                    take = 1;
                else
                    take = bud < e->ud;
            } else {
                take = bud < e->ud;
            }
            if (take)
                bestLen1 = l1;
        }
        if (take) {
            b1    = l1;
            b2    = l2;
            b3    = l3;
            bud   = e->ud;
            bgcat = e->w[0][1];
        }
    }
    if (bestLen1) {
        out->gcat = (char)bgcat;
        out->len  = (uint8_t)bestLen1;
    }
}

static int twl_matchPattern(const ThreeWordList *l, int a, int b, int c)
{
    int i, m = 0;

    for (i = 0; i <= l->last; i++) {
        const ThreeWord *e = &l->e[i];

        if (m) {
            if (e->w[0][0])
                return 0;
        } else if (e->w[0][0] != a) {
            continue;
        }
        m = 1;
        if (e->w[1][0] >= b && e->w[2][0] >= c)
            return 1;
    }
    return 0;
}

/* ---- the romanizer -------------------------------------------------- */

typedef struct ZhMark {
    struct ZhMark *next;
    int32_t        at;
    char          *text;
    int32_t        len;
} ZhMark;

/* SentenceUtil's map from the filtered sentence back to the text: for
   each character kept, the characters and bytes of the text it stands
   for. */
typedef struct CharMap {
    uint16_t chars, bytes;
} CharMap;

#define MAP_ENTRIES 0xa00

struct ZhRom {
    EvvRom base;

    /* RomInstParam */
    int32_t codeset;            /* +0x10, 0x60000 */
    uint8_t wantWordIndex;      /* +0x14 */
    uint8_t inputType;          /* +0x15, annotations are in the text */
    uint8_t dictOn;             /* +0x16 */
    int32_t textMode;           /* +0x18 */
    int32_t numberMode;         /* +0x1c */
    uint8_t retroflex;          /* +0x20 */
    int32_t lastError;          /* +0x24 */
    int32_t errors;             /* +0x28 */

    /* InputManager, as korrom's */
    const char *waiting;
    uint32_t    waitingLen;
    int32_t     waitingCodeset;
    char       *join;
    ZhMark     *head, *tail;

    /* ConverterInterface */
    uint8_t stopped;            /* +0x20 */
    uint8_t busy;               /* +0x38 */
    char   *big5;               /* +0x28, the text as GB2312 */

    /* SentenceUtil */
    const char *suText;         /* +0x18, the sentence filtered */
    const char *suSrc;          /* +0x20, where it came from */
    int32_t     suLen;          /* +0x28 */
    int32_t     suStatus;       /* +0x2c */
    uint8_t     suPending;      /* +0x30, more of the sentence is waiting */
    CharMap     map[MAP_ENTRIES];
    int32_t     suOffset;       /* +0x40, map entries already spoken */

    /* TextFilter */
    const char *tfCur;          /* +0x20 */
    int32_t     tfRemain;       /* +0x28 */
    char       *tfBuf;          /* +0x30 */
    int32_t     tfBufSize;      /* +0x38 */
    char       *tfCopy;         /* +0x40, the text left from last time */
    int32_t     tfCopySize;     /* +0x48 */
    int32_t     tfState;        /* +0x58 */

    /* SentParam */
    uint8_t     spWantWordIndex, spAnnotations;
    int32_t     spCodeset;
    const char *spText;

    /* RomUserDict: the user dictionary in force, a SkipList, or nought */
    void         *dict;

    /* TextProcessor */
    char          tpBuf[0x101];     /* +0x30; its last byte says in use */
    const char   *tpText;           /* +0x138 */
    uint8_t       tpFailed;         /* +0x140 */
    ThreeWordList three;            /* +0x150 */
    ThreeWord     tw;               /* +0x22c */

    /* SpecDict */
    char sdBuf[0x101];              /* +0x20; its last byte says in use */

    /* PinYinOutput */
    char   *poBuf;                  /* +0x18 */
    int32_t poSize;                 /* +0x20 */
    int32_t poLen;                  /* +0x24, what appendText has added */
    int32_t poOffset;               /* +0x28, the characters said */
    uint8_t poWant;                 /* +0x2c, word indexes */
    uint8_t poAnn;                  /* +0x2d, annotations */
    uint8_t poIndexOn;              /* +0x2e */
    uint8_t poEnglish;              /* +0x2f, the last word was letters */
    uint8_t poNoPause;              /* +0x30 */
    uint8_t poInputType;            /* +0x31, `ip given last */

    /* UnicodeConverter */
    char    *uni;
    uint32_t uniSize;
    uint16_t *wide;             /* UnicodeConverter +0x10, MBCSToUCS2's */
    uint32_t  wideSize;         /* +0x18, in characters */

    WordsPropertyList wpl;          /* Romanizer +0x78 */
};

static void setError(ZhRom *z, int32_t e)
{
    z->lastError = e;
    z->errors |= e;
}

/* ---- the parameter block -------------------------------------------- */

static int checkCodeSet(int32_t c)
{
    return c == 0 || c == 0x60000 || c == 0x60100 || c == 0x60800
        || c == 0x60200;
}

static int32_t zh_setParam(EvvRom *r, int32_t which, int32_t value)
{
    ZhRom  *z   = (ZhRom *)r;
    int32_t old = 0;

    switch (which) {
    case 0x13:
        if (value == 0)
            z->dictOn = 0;
        else if (value == 1)
            z->dictOn = 1;
        else
            old = -6;
        break;
    case 1:
        old = z->numberMode;
        z->numberMode = value != 0;
        break;
    case 2:
        if (checkCodeSet(value)) {
            old = z->codeset;
            z->codeset = value ? value : 0x60000;
        }
        break;
    case 0xe:
        old = z->wantWordIndex;
        z->wantWordIndex = (uint8_t)value;
        break;
    case 0xf:
        old = z->retroflex;
        z->retroflex = (uint8_t)value;
        break;
    case 0:
        old = z->textMode;
        z->textMode = (uint32_t)value < 4 ? value : 0;
        break;
    default:
        break;
    }
    return old;
}

static int32_t zh_getParam(EvvRom *r, int32_t which)
{
    ZhRom *z = (ZhRom *)r;

    switch (which) {
    case 0x13: return z->dictOn;
    case 2:    return z->codeset;
    case 0xe:  return z->wantWordIndex;
    case 0xf:  return z->retroflex;
    case 0:    return z->inputType;
    default:   return -1;
    }
}

static void zh_clearErrors(EvvRom *r)
{
    ((ZhRom *)r)->lastError = 0;
    ((ZhRom *)r)->errors    = 0;
}

static uint32_t zh_progStatus(EvvRom *r)
{
    return (uint32_t)((ZhRom *)r)->errors;
}

static void zh_errorMessage(EvvRom *r, char *out)
{
    const char *m;

    switch (((ZhRom *)r)->lastError) {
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

/* ---- the InputManager, korrom's to the instruction ------------------ */

static void im_remove(ZhRom *z)
{
    z->waiting    = 0;
    z->waitingLen = 0;
}

static int32_t im_getText(ZhRom *z, const char **outText, uint32_t *outLen,
                          const char *text, uint32_t len)
{
    *outText = len ? text : 0;
    *outLen  = len;

    if (z->waitingLen == 0) {
        if (len == 0)
            return z->head ? 2 : 1;
        return 0;
    }
    if (z->codeset != z->waitingCodeset) {
        if (len)
            return 4;
        zh_setParam(&z->base, 2, z->waitingCodeset);
    }
    if (len == 0) {
        *outText = z->waiting;
        *outLen  = z->waitingLen;
        im_remove(z);
        return 0;
    }

    *outLen = z->waitingLen + len;
    {
        char *buf = malloc(*outLen + 1);

        if (!buf) {
            setError(z, ZE_MEMORY);
            return -1;
        }
        memcpy(buf, text, len);
        memcpy(buf + len, z->waiting, z->waitingLen);
        buf[*outLen] = 0;
        free(z->join);
        z->join = buf;
    }
    *outText = z->join;
    im_remove(z);
    return 0;
}

static int32_t im_push(ZhRom *z, const char *text, int32_t len)
{
    ZhMark *e = calloc(1, sizeof *e);

    if (!e) {
        setError(z, ZE_MEMORY);
        return 0;
    }
    if (text) {
        e->text = malloc((size_t)len + 1);
        if (!e->text) {
            free(e);
            setError(z, ZE_MEMORY);
            return 0;
        }
        memcpy(e->text, text, (size_t)len);
        e->text[len] = 0;
        e->len = len;
    }
    /* Romanizer::getOffset: SentenceUtil's length. */
    e->at = z->suLen;
    if (z->tail)
        z->tail->next = e;
    else
        z->head = e;
    z->tail = e;
    return 1;
}

static void im_pop(ZhRom *z)
{
    ZhMark *e = z->head;

    if (!e)
        return;
    z->head = e->next;
    if (!z->head)
        z->tail = 0;
    free(e->text);
    free(e);
}

/* ---- SentenceUtil ---------------------------------------------------- */

static void tf_reset(ZhRom *z)
{
    z->tfState  = 4;
    z->tfRemain = 0;
    memset(z->tfBuf, 0, z->tfBufSize);
}

static void su_clear(ZhRom *z)
{
    z->suText    = 0;
    z->suSrc     = 0;
    z->suLen     = 0;
    z->suStatus  = 4;
    z->suPending = 0;
    z->suOffset  = 0;
    memset(z->map, 0, sizeof z->map);
}

static void su_reset(ZhRom *z, int filter)
{
    su_clear(z);
    if (filter)
        tf_reset(z);
}

/* The first n bytes of the sentence are spoken, with m map entries. */
static void su_processedSentence(ZhRom *z, int n, int m)
{
    if (!z->suText || strlen(z->suText) == (size_t)n) {
        su_clear(z);
        return;
    }
    z->suPending = 1;
    z->suText += n;
    z->suOffset += m;
}

/* The bytes of the text spoken before what is left of the sentence. */
static int su_getInitOffset(ZhRom *z)
{
    int i, n = 0;

    for (i = 0; i < z->suOffset; i++)
        n += z->map[i].bytes;
    return n;
}

static int su_reMapChars(ZhRom *z, int start, int n)
{
    int i, r = 0;

    for (i = 0; i < n; i++)
        r += z->map[z->suOffset + start + i].chars;
    return r;
}

static int su_reMapBytes(ZhRom *z, int start, int n)
{
    int i, r = 0;

    for (i = 0; i < n; i++)
        r += z->map[z->suOffset + start + i].bytes;
    return r;
}

/* ---- TextFilter ------------------------------------------------------ */

static int tf_checkTextBufferSize(ZhRom *z, int n)
{
    if (z->tfBufSize < n || !z->tfBuf) {
        free(z->tfBuf);
        z->tfBuf     = calloc(1, n >= -1 ? n + 1 : 1);
        z->tfBufSize = n;
    }
    memset(z->tfBuf, 0, z->tfBufSize);
    return 1;
}

static int tf_copyRemainText(ZhRom *z, const char *s, int n)
{
    if (!z->tfCopy || z->tfCopySize < n) {
        free(z->tfCopy);
        z->tfCopy     = calloc(1, n >= -1 ? n + 1 : 1);
        z->tfCopySize = n;
    }
    strncpy(z->tfCopy, s, n);
    z->tfCopy[n] = 0;
    z->tfCur     = z->tfCopy;
    return 1;
}

static int tf_checkRemainingSpace(const char *p, int *n)
{
    int len;

    *n  = 0;
    len = (int)strlen(p);
    return len ? countChiSpace(p, n, len) : 0;
}

/* Whether the symbol after p (dir 2), before it (dir 0), both (dir 4), or
   p itself is a GB2312 digit. */
static int tf_isCharChiDigit(const char *p, const char *start, int dir)
{
    const char *q;

    if (dir == 4) {
        if (tf_isCharChiDigit(p, start, 0) && tf_isCharChiDigit(p, start, 2))
            return 1;
        q = p;
    } else if (dir == 0) {
        for (;;) {
            uint8_t c;

            if (p <= start)
                return 0;
            q = (!((uint8_t)p[-1] & 0x80) || p - 1 == start) ? p - 1 : p - 2;
            c = (uint8_t)*q;
            p = q;
            if (c != '\n' && c != '\r')
                break;
        }
    } else if (dir == 2) {
        q = p;
        do {
            if (!(q = nextChar(q, start)))
                return 0;
        } while (*q == '\n' || *q == '\r');
    } else {
        q = p;
    }
    if (!q || !*q || getCharType(q) != CT_GBSYMB)
        return 0;
    {
        const uint8_t *e = wordLookup(CD_SYMB, q, 1);

        return e && e[2] == 'D';
    }
}

static int tf_isCharAnsiDigit(const char *p, const char *start, int dir)
{
    const char *q = p;

    if (dir == 0) {
        if (p <= start)
            return 0;
        q = (!((uint8_t)p[-1] & 0x80) || p - 1 == start) ? p - 1 : p - 2;
    } else if (dir == 4) {
        if (tf_isCharAnsiDigit(p, start, 0) && tf_isCharAnsiDigit(p, start, 2))
            return 1;
    } else if (dir == 2) {
        q = nextChar(p, start);
    }
    return q && *q && getCharType(q) == CT_DIGIT;
}

/* A point or comma between digits, ASCII or GB2312, does not end a
   sentence. */
static int tf_isDigitSeperator(const char *p, const char *start)
{
    uint8_t        c = (uint8_t)*p;
    const uint8_t *e;

    if (!(c & 0x80))
        return (c | 2) == '.' && tf_isCharAnsiDigit(p, start, 4);
    e = wordLookup(CD_SYMB, p, 1);
    if (!e || e[2] == 'E' || e[2] != 'U')
        return 0;
    return tf_isCharChiDigit(p, start, 4);
}

/* Whether p ends the sentence, and how far the end runs: *len the bytes,
   *chars the characters, of the stop and whatever closes after it. */
static int tf_isEndOfSentence(ZhRom *z, const char *p, const char *start,
                              int *len, int *chars)
{
    int k, total, nl, t, step, tmp;

    if (!*p) {
        z->tfState = 2;
        return 0;
    }
    if (!isChiSentSeptor(p))
        return 0;
    total  = (int)strlen(p);
    k      = (*p & 0x80) ? 2 : 1;
    *chars = 1;
    *len   = k;
    if (k == total)
        return 1;
    if (*p == '.' && p[1] && !c_space((uint8_t)p[1]))
        return 0;
    if (tf_isDigitSeperator(p, start))
        return 0;
    p += k;
    for (;;) {
        uint8_t c;

        if (!*p)
            return 1;
        nl = 0;
        t  = 0;
        for (;;) {
            t = getCharType(p);
            if (t != CT_SPACE || k > 6)
                break;
            c = (uint8_t)*p;
            if (c == '\n' && nl == 1)
                break;
            nl += c == '\n';
            step = (c & 0x80) ? 2 : 1;
            (*chars)++;
            *len += step;
            p    += step;
            k    += step;
            t     = CT_SPACE;
            if (!*p)
                break;
        }
        if (k == total)
            return 1;
        if (t == 1 || t == 3 || t == 4 || t == 0x3e || t == 0x40)
            return 1;
        if (countChiSpace(p, &tmp, total) > 0)
            return 1;
        c = (uint8_t)*p;
        if (!(c & 0x80)) {
            if (c == ')')
                ;
            else if (c == '"' && !c_space((uint8_t)p[-1]))
                ;
            else if (c == ',' || c == '.' || c == '>' || c == ']' || c == '}')
                ;
            else
                return 1;
        } else {
            const uint8_t *e = wordLookup(CD_SYMB, p, 1);

            if (!e)
                return 1;
            if (e[2] != 'B' && e[2] != 'E' && e[2] != 'R' && e[2] != 'U'
                && e[2] != 'W')
                return 1;
        }
        step = (*p & 0x80) ? 2 : 1;
        (*chars)++;
        *len += step;
        p    += step;
        k    += step;
    }
}

/* getNumHanzi: GB2312 characters from s, and in *t the type that stopped
   them if it was a stray byte. */
static int tf_getNumHanzi(const char *s, int *t)
{
    int n = 0, c;

    *t = 0;
    while (*s && n <= 0x12b) {
        c = getCharType(s);
        if (c != CT_GBSYMB && c != CT_HANZI) {
            if ((c & ~1) == CT_HIGH)
                *t = c;
            break;
        }
        s += 2;
        n++;
    }
    return n;
}

/* How long a byte of its own above 0x7f is taken to be: two when what
   follows reads better as GB2312 from the byte after. */
static int tf_checkUnknownChar(const char *s)
{
    int a, b, ta, tb, da, db;

    if ((uint8_t)s[0] > 0xa0 || !s[1])
        return 1;
    a = tf_getNumHanzi(s + 1, &ta);
    b = tf_getNumHanzi(s + 2, &tb);
    if (a > b)
        return 1;
    if (a < b)
        return 2;
    da = ta & ~1;
    db = tb & ~1;
    if (da == 8 && db != 8)
        return 2;
    if (db == 8 && da != 8)
        return 1;
    return a == 0 ? 2 : 1;
}

/* The sentence into the filter's buffer: letters, digits, punctuation and
   GB2312 as they are, a run of white space as one space (or a return),
   anything else as a space; and the map from each kept character back. */
static int tf_parseSrcText(ZhRom *z, const char *s, int n)
{
    int idx = -1, ret = 0, prev = 0, i = 0;

    if (!tf_checkTextBufferSize(z, n + 1)) {
        setError(z, ZE_MEMORY);
        return 0;
    }
    while (i < n && *s) {
        int t = getCharType(s), len = 1, raw = 0, keep = 1, space = 1;
        int nidx;

        if ((t >= 3 && t <= 5) || t == 1) {
            raw = 1;
        } else if (t == CT_GBSYMB || t == CT_HANZI) {
            raw = 1;
            len = 2;
        } else {
            if (t == CT_SPACE || t == CT_HALF)
                space = !isReturn(s);
            else if (t == CT_HIGH)
                len = tf_checkUnknownChar(s);
            if (prev == 1 || prev == 2 || prev == 8 || prev == 9
                || prev == 0x40)
                keep = 0;
        }
        nidx = idx + ((idx < 0) | keep);
        if (nidx >= MAP_ENTRIES) {
            z->tfState = 3;
            return ret;
        }
        if (keep) {
            if (raw) {
                strncat(z->tfBuf, s, len);
            } else {
                size_t l = strlen(z->tfBuf);

                z->tfBuf[l]     = space ? ' ' : '\r';
                z->tfBuf[l + 1] = 0;
            }
        }
        z->map[nidx].chars += 1;
        z->map[nidx].bytes += len;
        ret  += len;
        s    += len;
        i    += len;
        prev  = t;
        idx   = nidx;
    }
    return ret;
}

static int tf_getTextFromQueue(ZhRom *z)
{
    uint32_t n = (uint32_t)z->tfRemain;
    int32_t  r = im_getText(z, &z->tfCur, &n, z->tfCopy, n);

    if ((uint32_t)(r + 1) >= 6)
        r = 1;
    z->tfRemain = (int32_t)n;
    return r;
}

/* The next sentence: 2 with one, 1 with the text kept for next time, 0
   with nothing, 3 when the sentence was too long and is cut, 4 when the
   codeset changed, -1 on failure. */
static int tf_getSentence(ZhRom *z, int ann)
{
    const char *p;
    int         rem, n, l, sp, len, status;

    memset(z->map, 0, sizeof z->map);
    if (z->tfRemain == 0 || (!ann && z->tfState == 2)) {
        switch (tf_getTextFromQueue(z)) {
        case -1: return -1;
        case 0:  break;
        case 1:  return 0;
        case 2:
        case 3:  return 4;
        case 4:  ann = 1; break;
        }
    }
    p   = z->tfCur;
    rem = z->tfRemain;
    n   = 0;
    z->tfState = 2;
    for (;;) {
        if (rem <= 0 || n > 0x27ff)
            break;
        l    = charLen(p);
        p   += l;
        rem -= l;
        if (rem == 0) {
            n++;
            z->tfState = 2;
            continue;
        }
        sp = 0;
        if (!tf_isEndOfSentence(z, p, z->tfCur, &l, &sp)) {
            n++;
            continue;
        }
        n++;
        p   += l;
        {
            int more, r = tf_checkRemainingSpace(p, &more);

            n   += sp + more;
            p   += r;
            rem -= r + l;
        }
        z->tfState = 0;
        break;
    }
    if (rem > 0 && n == 0x2800) {
        z->tfState = 3;
        z->suSrc   = z->tfCur;
        status     = 3;
    } else {
        status   = z->tfState;
        z->suSrc = z->tfCur;
        if (status == 2) {
            z->suLen = (int)strlen(z->tfCur);
            if (!ann) {
                tf_copyRemainText(z, z->tfCur, (int)strlen(z->tfCur));
                return 1;
            }
        }
    }
    len         = (int)(p - z->tfCur);
    z->suStatus = status;
    if (z->codeset == 0x60200) {
        tf_checkTextBufferSize(z, len);
        z->tfBuf[0] = 0;
        strncat(z->tfBuf, z->tfCur, len);
    } else {
        int r = tf_parseSrcText(z, z->tfCur, len);

        if (r != len) {
            z->suStatus = 2;
            p           = z->tfCur + r;
            len         = r;
        }
    }
    z->tfRemain -= len;
    z->tfCur     = p;
    z->suLen     = len;
    z->suText    = z->tfBuf;
    return 2;
}

static int su_getSentence(ZhRom *z, const char **s, int ann)
{
    int r = z->suPending ? 2 : tf_getSentence(z, ann);

    *s = z->suText;
    return r;
}

/* ---- TextProcessor -------------------------------------------------- */

/* SpecDict's, defined below. */
static int sd_processChiSpec12(ZhRom *z, const char *s, WordProp *wp);
static int sd_processChiSpecABA(ZhRom *z, const char *s, WordProp *wp);
static int sd_processChiSpec10(ZhRom *z, const char *s, WordProp *wp);
static int sd_processChiSpec34(ZhRom *z, const char *s, WordProp *wp);
static int sd_processChiSpec5(ZhRom *z, WordProp *wp);
static int sd_processChiSpec81(ZhRom *z, WordProp *wp, char *out);
static int sd_processChiSpecAA(ZhRom *z, WordProp *wp, char *out);
static int sd_processChiSpec6(ZhRom *z, WordProp *wp, const char *text,
                              char *out, unsigned n);
static int sd_processChiSpec7(ZhRom *z, WordProp *wp, int i, char *out);
static int sd_processChiSpec8(ZhRom *z, const char *s, char *out);
static int sd_processChiSpec9(ZhRom *z, WordProp *wp, char *out);
static void tp_adjustPropList(ZhRom *z);

static const char AnsiPunctAttachFollow[] = "({[<";
static const char AnsiPunctAttachPrev[]   = ")}]>@:/-&'=\\%";
static const char SpecAnsiDigitSymb[]     = ",.+-*/:=Xx";
static const char DigitPinyin[10][6] = {
    "ling2", "yi1", "er4", "san1", "si4", "wu3", "liu4", "qi1", "ba1", "jiu3"
};
static const char GB_ER[] = "\xb6\xf9";       /* 儿 */
static const char GB_DUN[] = "\xa1\xa2";      /* 、 */

/* The buffer TextProcessor lends out, whose last byte says it is lent;
   chsrom hands out nothing when it is, which never happens. */
static char *tp_takeBuf(ZhRom *z)
{
    z->tpBuf[0x100] = 1;
    return z->tpBuf;
}

static int tp_getAnsiPunctGcat(const WordProp *wp, const char *p)
{
    int c = (uint8_t)*p;

    if (memchr(AnsiPunctAttachFollow, c, 5))
        return 'A';
    if (memchr(AnsiPunctAttachPrev, c, 14) || memchr(ansiSeperator, c, 6))
        return 'B';
    if (c == '$')
        return 'M';
    if (c != '"')
        return 'I';
    if (!wp)
        return 'A';
    if (wp->bytes == 0 && !(wp = wp->prev))
        return 'A';
    return wp->type != 2 ? 'B' : 'A';
}

static void tp_setAnsiPunctGcat(WordProp *wp, const char *p)
{
    if (wp->type == CT_PUNCT && !wp->gcat)
        wp->gcat = (char)tp_getAnsiPunctGcat(wp, p);
}

/* A new word at s, or the empty one at the end of the list. */
static WordProp *tp_getNewProp(ZhRom *z, const char *s)
{
    WordProp *p = z->wpl.tail;
    int       t;

    if (!(p && p->type == 0 && p->chars == 0) && !(p = wpl_newProp(&z->wpl)))
        return 0;
    p->src   = s;
    t        = getCharType(s);
    p->type  = t ? t : CT_SPACE;
    p->bytes = (*s & 0x80) ? 2 : 1;
    p->chars = 1;
    if (*s & 0x80)
        p->len = 1;
    if (p->type == CT_PUNCT)
        tp_setAnsiPunctGcat(p, s);
    return p;
}

/* A GB2312 symbol as a word of its own, with its part of speech and what
   it is said as; a space-like one ('S') is a space. */
static WordProp *tp_getNewSymbProp(ZhRom *z, const char *s, char gcat,
                                   const char *py)
{
    WordProp *p = z->wpl.tail;

    if (!(p && p->type == 0 && p->chars == 0) && !(p = wpl_newProp(&z->wpl)))
        return 0;
    p->src    = s;
    p->gcat   = gcat;
    p->bytes += 2;
    p->chars  = 1;
    if (gcat == 'S') {
        p->type = CT_SPACE;
    } else {
        p->type = CT_GBSYMB;
        if (py)
            wpl_addPinyin(&z->wpl, p, py, -1);
    }
    p->len = 1;
    return p;
}

static int typeKeeps(int ct)
{
    return ct == 1 || ct == 3 || ct == 4 || ct == 0x3e || ct == 0x40;
}

static int typeJoins(int t)
{
    return t == 3 || t == 4 || t == 0x3e || t == 0x40;
}

static void tp_addAnsiCharToProp(WordProp *wp, int t)
{
    if (t) {
        int ct = wp->type;

        if (typeKeeps(ct)) {
            /* kept */
        } else if (ct == CT_PUNCT || ct == CT_GBSYMB) {
            if ((unsigned)(t - 3) <= 0x3d) {
                if (typeJoins(t))
                    wp->type = t;
                else if (t != CT_PUNCT)
                    goto bump;
            } else {
                goto bump;
            }
        } else {
            wp->type = t;
        }
        if (t == CT_PUNCT)
            tp_setAnsiPunctGcat(wp, wp->src + wp->bytes);
    }
bump:
    wp->bytes++;
    wp->chars++;
}

static int tp_addAnsiPinYinToProp(ZhRom *z, WordProp *wp, const char *p, int n)
{
    WordProp *np;

    if (wp->type == 0x3e) {
        wp->bytes += n;
        wp->chars += n;
        return 1;
    }
    if (!(np = tp_getNewProp(z, p)))
        return 0;
    np->type  = 0x3e;
    np->chars = (uint16_t)n;
    np->bytes = (uint16_t)n;
    np->gcat  = 'N';
    return 1;
}

static void tp_addChiSymbToProp(ZhRom *z, WordProp *wp, const char *py)
{
    wp->bytes += 2;
    wp->chars += 1;
    if (py && wp->gcat != 'B')
        wpl_addPinyin(&z->wpl, wp, py, -1);
    wp->len++;
}

/* An annotation: the backquote, what follows up to a space, and the
   spaces after it. */
static int tp_pickupECIAnnotation(ZhRom *z, const char *p)
{
    WordProp *wp = z->wpl.tail;
    int       j = 0, b = 0, c = 0;

    if (wp->type == CT_SPACE) {
        wp->type = 1;
        wp->bytes++;
        wp->chars++;
    } else if (!(wp = tp_getNewProp(z, p))) {
        z->tpFailed = 1;
        return 0;
    }
    for (;;) {
        uint8_t ch = (uint8_t)p[j + 1];

        if (!ch || (ch & 0x80))
            break;
        if (c_space(ch)) {
            const char *q = p + j + 1;

            b = countChiSpace(q, &c, (int)strlen(q));
            break;
        }
        j++;
    }
    wp->chars = (uint16_t)(wp->chars + c + j);
    wp->bytes = (uint16_t)(wp->bytes + b + j);
    return b + j + 1;
}

/* Writes " cheng2 " for an x between a digit string's characters and the
   digit after it. */
static void tp_processCheng(char *s)
{
    int start = 0;

    for (;;) {
        int len = (int)strlen(s), i = start, j;

        for (;; i++) {
            uint8_t c = (uint8_t)s[i];

            if (!c)
                return;
            if ((c & 0xdf) == 'X' && (int8_t)s[i + 1] > 0
                && c_digit((uint8_t)s[i + 1]))
                break;
        }
        for (j = len; j > i; j--)
            s[j + 6] = s[j - 1];
        memcpy(s + i, " cheng2 ", 8);
        start = i + 1;
    }
}

/* A run of ASCII digits and the symbols that go with them, as one word
   said as written. */
static int tp_pickupAnsiDigit(ZhRom *z, const char *p, int n)
{
    WordProp *wp = tp_getNewProp(z, p);
    char     *buf;
    int       i = 0;

    if (!wp) {
        z->tpFailed = 1;
        return 0;
    }
    buf = tp_takeBuf(z);
    for (;;) {
        uint8_t c = (uint8_t)p[i];

        if ((c & 0x80) || n <= 0 || i > 0xfe)
            break;
        if (!c_digit(c) && !memchr(SpecAnsiDigitSymb, c, 11))
            break;
        buf[i++] = (char)c;
        n--;
    }
    while (i > 0 && memchr(SpecAnsiDigitSymb, (uint8_t)buf[i - 1], 11))
        buf[--i] = 0;
    tp_processCheng(buf);
    wp->bytes = (uint16_t)i;
    wp->chars = (uint16_t)i;
    wpl_addPinyin(&z->wpl, wp, buf, -1);
    buf[0] = 0;
    memset(z->tpBuf, 0, sizeof z->tpBuf);
    return i;
}

/* The same for GB2312 digits, e[1] being the first one's ASCII digit. */
static int tp_pickupChiDigit(ZhRom *z, const char *p, const uint8_t *e, int n)
{
    WordProp   *wp = tp_getNewProp(z, p);
    char       *buf;
    const char *q;
    int         rem, j, rets = 0, asc = 0, bytes;

    if (!wp) {
        z->tpFailed = 1;
        return 0;
    }
    buf    = tp_takeBuf(z);
    rem    = n - 2;
    q      = p + 2;
    buf[0] = (char)e[1];
    j      = 1;
    while (rem > 0 && j <= 0xfe) {
        uint8_t c = (uint8_t)*q;

        if (!(c & 0x80)) {
            int r;

            if (memchr(SpecAnsiDigitSymb, c, 11)) {
                buf[j++] = (char)c;
                q++;
                rem--;
                asc++;
                continue;
            }
            if ((r = isReturn(q)) <= 0)
                break;
            rets += r;
            q    += r;
            rem  -= r;
        } else {
            const uint8_t *e2;
            uint8_t        d;

            if (getCharType(q) != CT_GBSYMB
                || !(e2 = wordLookup(CD_SYMB, q, 1)))
                break;
            if (e2[2] == 'C' || e2[2] == 'W' || e2[2] == 'U') {
                d = e2[3];
                if (!memchr(SpecAnsiDigitSymb, d, 11))
                    break;
            } else if (e2[2] == 'D') {
                d = e2[3];
            } else {
                break;
            }
            buf[j++] = (char)d;
            q   += 2;
            rem -= 2;
        }
    }
    buf[j] = 0;
    bytes  = 2 * j - asc + rets;
    while (memchr(SpecAnsiDigitSymb, (uint8_t)buf[j - 1], 11)) {
        q--;
        if (rets) {
            int k = 0, mx = n > rem ? n : rem, e3;

            for (;;) {
                uint8_t c;

                if (rem + k >= n) {
                    e3 = mx;
                    break;
                }
                c = (uint8_t)*q;
                if ((c & 0x80) || !c_space(c)) {
                    e3 = rem + k;
                    break;
                }
                q--;
                k++;
            }
            rets  -= k;
            bytes -= k;
            rem    = e3;
        }
        bytes      = !(p[bytes - 1] & 0x80) ? bytes - 1 : bytes - 2;
        buf[j - 1] = 0;
        j--;
    }
    tp_processCheng(buf);
    wp->bytes = (uint16_t)bytes;
    wp->chars = (uint16_t)(rets + j);
    wp->len   = (uint8_t)j;
    wp->gcat  = 'D';
    wpl_addPinyin(&z->wpl, wp, buf, -1);
    memset(z->tpBuf, 0, sizeof z->tpBuf);
    return bytes;
}

/* A digit word marked special is said digit by digit, and ten to
   nineteen as shi2 and a digit. */
static void tp_processSpecialDigit(char *out, const WordProp *wp)
{
    const char *py = wp->pinyin;
    int         len = (int)strlen(py), v = 0, i;

    sscanf(py, "%d", &v);
    if (len == 2 && v <= 19 && v > 9) {
        strcat(out, "shi2");
        strcat(out, DigitPinyin[v - 10]);
        return;
    }
    for (i = 0; i < len; i++)
        strcat(out, DigitPinyin[(int8_t)py[i] - '0']);
}

/* 、 between two digits is not a pause. */
static void tp_removePauseBetweenDigits(WordProp *wp)
{
    WordProp *q;

    if (wp->type != CT_GBSYMB || strncmp(wp->src, GB_DUN, 2))
        return;
    if (!(q = getPrevNoSpace(wp)) || (q->gcat != 'D' && q->type != CT_DIGIT))
        return;
    if (!(q = getNextNoSpace(wp)) || (q->gcat != 'D' && q->type != CT_DIGIT))
        return;
    wp->pinyin[0] = ' ';
    wp->pinyin[1] = 0;
}

/* A word with 儿 in it, or after it, keeps its tones; otherwise the
   retroflex flags say er0, or a neutral last tone. */
static int tp_checkSpecialType(ZhRom *z, char *out, const WordProp *wp)
{
    const char *src = wp->src, *e;

    if (strncmp(src, GB_ER, 2)) {
        e = src + 2 * wp->len;
        if (!strncmp(e - 2, GB_ER, 2))
            return 1;
        if (*e && !strncmp(e, GB_ER, 2))
            return 1;
    }
    if (wp->flags & 0xc0) {
        if (z->retroflex)
            strcat(out, "er0");
    } else if (wp->flags & 0x20) {
        out[strlen(out) - 1] = '0';
    }
    return 1;
}

/* What a word of hanzi is said as: a word read otherwise than one by one,
   the special words, and then each hanzi's own pinyin. Nought when out
   holds it, one when the word has it already. */
static int tp_chiWordToPinyin(ZhRom *z, char *out, WordProp *wp,
                              const char *text)
{
    const char    *src;
    const uint8_t *e;
    unsigned       n;
    int            i;

    if (wp->pinyin)
        return 1;
    src = wp->src;
    n   = wp->len;
    if (n >= 2 && (e = wordLookup(CD_HOMO, src, n)) != 0) {
        Code2Pinyin(e + 2 * n, out, n);
        return 0;
    }
    if (sd_processChiSpec81(z, wp, out))
        return 0;
    if (n == 1) {
        if (sd_processChiSpecAA(z, wp, out))
            return 0;
        if (sd_processChiSpec6(z, wp, text, out, n))
            return 1;
    } else if (n <= 3) {
        if (sd_processChiSpec6(z, wp, text, out, n))
            return 1;
    }
    for (i = 1;; i++, src += 2) {
        char *end;
        int   done;

        if (i - (int)n == 1) {
            tp_checkSpecialType(z, out, wp);
            return 0;
        }
        end = out + strlen(out);
        if (sd_processChiSpec7(z, wp, i, end))
            continue;
        if (n >= 2 && i == (int)n)
            done = sd_processChiSpec8(z, src, end);
        else if (n == 1 && wp->flags == 0)
            done = sd_processChiSpec9(z, wp, out);
        else
            done = 0;
        if (!done)
            getPinyinFromKey(src, out + strlen(out));
    }
}

/* Every word's pinyin, in order. */
static void tp_wordToPinyin(ZhRom *z, const char *text)
{
    WordProp *p = z->wpl.head;
    char      buf[0x101];

    if (!p)
        return;
    memset(buf, 0, 0x100);
    for (;;) {
        buf[0x100] = 1;
        if (!(p->pinyin && (p->flags & WP_USERDICT))) {
            if (p->type == CT_HANZI) {
                if (!p->pinyin) {
                    if (!tp_chiWordToPinyin(z, buf, p, text))
                        wpl_addPinyin(&z->wpl, p, buf, -1);
                    if (sd_processChiSpec5(z, p))
                        p->flags |= 2;
                }
            } else if (p->type == CT_DIGIT) {
                if (p->pinyin) {
                    if (p->flags == WP_SPECDIGIT) {
                        tp_processSpecialDigit(buf, p);
                    } else {
                        int i;

                        for (i = 0; p->pinyin[i]; i++)
                            strncat(buf, p->pinyin + i, 1);
                    }
                    wpl_changePinyin(&z->wpl, p, buf);
                }
            }
        }
        if (!p->next)
            return;
        text += p->bytes;
        memset(buf, 0, sizeof buf);
        p = p->next;
    }
}

/* Words marked to join the one before or after them are joined. */
static void tp_compressPropList(ZhRom *z)
{
    WordProp *p = z->wpl.head, *q;
    uint32_t  f;

    if (!p)
        return;
    while (p && p->bytes) {
        f = p->flags;
        if (p->type == CT_GBSYMB || p->type == CT_PUNCT) {
            if (f & 1) {
                q = p->prev;
                if (!q) {
                    p->flags = f &= ~1u;
                } else if (q->flags & 2) {
                    p->flags = f & ~1u;
                    if ((~f & 0x110) && q->type == CT_GBSYMB) {
                        p->flags = f & ~0x11u;
                        wpl_mergeProp(&z->wpl, q);
                        f = p->flags;
                    } else {
                        f &= ~1u;
                    }
                }
            }
            if (f & 0x10) {
                q = p->prev;
                if (q && q->type != CT_SPACE) {
                    p->flags = f & ~0x10u;
                    wpl_mergeProp(&z->wpl, q);
                    p = q->next;
                    continue;
                }
            } else if (f & 0x100) {
                q = p->next;
                if (q && q->type != CT_SPACE) {
                    wpl_mergeProp(&z->wpl, p);
                    p->flags &= ~0x100u;
                }
            }
        }
        p = p->next;
    }
}

/* After a failure the words at the end that may be incomplete -- digits,
   and symbols that attach forward -- are dropped to be read again; the
   answer is their bytes. */
static int tp_truncatePropList(ZhRom *z)
{
    WordProp *p;
    int       bytes = 0, cnt = 0, prevt, ct;

    if (!z->tpFailed)
        return 0;
    p  = z->wpl.tail;
    ct = p->type;
    for (;;) {
        prevt = ct;
        ct    = p->type;
        if (ct == CT_DIGIT) {
            if (prevt == CT_DIGIT)
                break;
            cnt++;
            bytes += p->bytes;
        } else if (ct == CT_GBSYMB) {
            unsigned g = (uint8_t)p->gcat - 'A';

            if (g <= 15) {
                if (g == 0) {
                    bytes += p->bytes;
                    cnt++;
                } else if ((0x9102 >> g) & 1) {
                    p = p->prev;
                    break;
                }
            }
        } else if ((unsigned)(ct - 1) < 3 || ct == CT_HANZI) {
            break;
        }
        if (!(p = p->prev))
            break;
    }
    if (cnt)
        wpl_clearPropsAfter(&z->wpl, p);
    return bytes;
}

/* A GB2312 symbol: a digit begins a number, a space is a space, and the
   rest are words whose part of speech the digits around them can change. */
static int tp_processChiSymb(ZhRom *z, const char *p, int n, int i)
{
    WordProp      *cur = z->wpl.tail, *np;
    const uint8_t *e   = wordLookup(CD_SYMB, p, 1);
    const char    *py;
    char           g;

    if (!e) {
        py = " ";
        g  = 'B';
    } else {
        g  = (char)e[2];
        py = (const char *)e + 3;
        switch (g) {
        case 'W':
            if (i >= 4 && isChiDigit(p + 2) && isChiDigit(p - 2))
                g = 'D';
            else if (*py == ':')
                g = 'B';
            else if (isChiDigit(p + 2))
                g = 'A';
            else if (i >= 4 && isChiDigit(p - 2))
                g = 'B';
            else
                g = 'I';
            break;
        case 'M':
            if (cur->type == CT_GBSYMB && cur->gcat == 'D')
                g = 'B';
            break;
        case 'S': {
            int c, b = countChiSpace(p, &c, n - i);

            if (cur->type == CT_SPACE) {
                cur->bytes += b;
                cur->chars += c;
                return i + b;
            }
            if (!(np = tp_getNewProp(z, p))) {
                z->tpFailed = 1;
                return i;
            }
            np->type  = CT_SPACE;
            np->bytes = (uint16_t)b;
            np->chars = (uint16_t)c;
            return i + b;
        }
        case 'U':
            g = (i >= 4 && isChiDigit(p + 2) && isChiDigit(p - 2)) ? 'D' : 'E';
            break;
        case 'D':
            return i + tp_pickupChiDigit(z, p, e + 2, n - i);
        default:
            break;
        }
    }
    if (cur->type == CT_GBSYMB && cur->gcat == g) {
        tp_addChiSymbToProp(z, cur, py);
        np = cur;
    } else if (!(np = tp_getNewSymbProp(z, p, g, py))) {
        z->tpFailed = 1;
        return i;
    }
    if (g == 'L') {
        np->gcat = 'A';
        np->flags |= 1;
    } else if (g == 'R') {
        np->gcat = 'B';
        np->flags |= 2;
    }
    return i + 2;
}

static int tp_getWordGcat(ZhRom *z, const char *s, int n)
{
    return getWordGcat(z, s, (unsigned)n);
}

/* ---- RomUserDict::maxLookup and MatchedKeysInfo --------------------- */

/* What the user dictionary holds of the text from some place on: an answer
   for each length the place starts a word of, and the longest. chsrom keeps
   the lengths in a list as well, which nothing reads. */
typedef struct MatchedKeys {
    Translation *tr;        /* +0x18, one for each length in characters */
    int          maxLen;    /* +0x14, the longest word's bytes */
} MatchedKeys;

static void mk_free(MatchedKeys *m)
{
#ifndef CHSROM_PROBE_MAIN
    if (m) {
        sl_freeMultiSearch(m->tr);
        free(m);
    }
#else
    (void)m;
#endif
}

/* Every word of the dictionary the text from s starts with, the whole
   rest of the text being the key. A word of one character is never one:
   the count starts at two. Nought when there is none, or no dictionary. */
static MatchedKeys *ud_maxLookup(ZhRom *z, const char *s)
{
    MatchedKeys *m = 0;
    Translation *t;
    Key          key;
    int          len, i, best = 0, count = 0;

    if (!z->dict || (len = (int)strlen(s)) == 0)
        return 0;
#ifdef CHSROM_PROBE_MAIN
    (void)t; (void)key; (void)i; (void)best; (void)count;
    return m;
#else
    key_ctor(&key, (char *)s, len);
    if (!key.bytes)
        return 0;
    t = sl_multiSearch(z->dict, &key);
    if (t) {
        for (i = len / 2 - 1; i >= 1; i--)
            if (t[i].extraLen > 0) {
                if (!best)
                    best = t[i].wordLen;
                count++;
            }
        if (count && (m = malloc(sizeof *m)) != 0) {
            m->tr     = t;
            m->maxLen = best;
        } else {
            sl_freeMultiSearch(t);
        }
    }
    key_dtor(&key);
    return m;
#endif
}

/* Whether the dictionary has a word of len bytes here; if so its text is
   copied to out and its part of speech, always a noun, to gcat. */
static int mk_keyLookup(const MatchedKeys *m, int len, char *out, char *gcat)
{
    const Translation *t;

    if (m->maxLen < len)
        return 0;
    t = &m->tr[len / 2 - 1];
    if (t->extraLen <= 0)
        return 0;
    if (out) {
        strcpy(out, t->extra);
        out[t->extraLen] = 0;
    }
    if (gcat)
        *gcat = 'N';
    return 1;
}

/* TextProcessor's buffer, or nought when it is taken. */
static char *tp_tryBuf(ZhRom *z)
{
    return z->tpBuf[0x100] ? 0 : tp_takeBuf(z);
}

static int countCharsFromBytes(const char *s, int n)
{
    int c = 0;

    while (n > 0 && *s) {
        int k = (*s & 0x80) ? 2 : 1;

        n -= k;
        s += k;
        c++;
    }
    return c;
}

/* findThirdWord, findSecondWord, findFirstWord: every way of reading up
   to three words from s, the longest first, into the list of tries. With
   the user dictionary on, a word of it is tried at each length it has one,
   before the system dictionary's, and the lengths tried start at its
   longest when that is past eight. */
static void tp_findThirdWord(ZhRom *z, const char *s, int n, int dictOn)
{
    MatchedKeys *m = dictOn ? ud_maxLookup(z, s) : 0;
    int          maxK = m ? m->maxLen / 2 : 0, k;
    char         g = 0;
    int          ud;

    for (k = maxK > 8 ? maxK : 8; k > 0; k--) {
        if (2 * k > n)
            continue;
        if (m && mk_keyLookup(m, 2 * k, 0, &g)) {
            ud = 1;
        } else {
            if (k > 8 || !(g = (char)tp_getWordGcat(z, s, k)))
                continue;
            ud = 0;
        }
        twp_setWord(&z->tw, 2, (uint8_t)k, (uint8_t)g, (uint8_t)ud);
        twl_addValue(&z->three, &z->tw);
        z->tw.w[2][0] = z->tw.w[2][1] = 0;
        z->tw.ud &= (uint8_t)~1;
        break;
    }
    mk_free(m);
}

static void tp_findSecondWord(ZhRom *z, const char *s, int n, int dictOn)
{
    MatchedKeys *m = dictOn ? ud_maxLookup(z, s) : 0;
    int          maxK = m ? m->maxLen / 2 : 0, k;
    char         g = 0;
    int          ud;

    for (k = maxK > 8 ? maxK : 8; k > 0; k--) {
        if (2 * k > n)
            continue;
        if (m && mk_keyLookup(m, 2 * k, 0, &g)) {
            ud = 1;
        } else {
            if (k > 8 || !(g = (char)tp_getWordGcat(z, s, k)))
                continue;
            ud = 0;
        }
        twp_setWord(&z->tw, 1, (uint8_t)k, (uint8_t)g, (uint8_t)ud);
        if (2 * k < n) {
            tp_findThirdWord(z, s + 2 * k, n - 2 * k, dictOn);
        } else {
            twl_addValue(&z->three, &z->tw);
            z->tw.w[1][0] = z->tw.w[1][1] = 0;
            z->tw.ud &= (uint8_t)~2;
        }
    }
    mk_free(m);
}

/* With the user dictionary on, a word of it that runs as far as the text
   does in bytes (its characters against the run's bytes, chsrom's own
   comparison) is taken whole; and whatever word is chosen, if the user
   dictionary has one of its length here, it is said as the dictionary
   says, as a noun. A first word of the user dictionary goes into the tries
   with whatever part of speech was last found, as chsrom's does, and is
   made a noun afterwards. */
static void tp_findFirstWord(ZhRom *z, const char *s, int n, WordProp *wp)
{
    int          dictOn = z->dictOn != 0;
    MatchedKeys *m = dictOn ? ud_maxLookup(z, s) : 0;
    int          maxK = m ? m->maxLen / 2 : 0;
    int          k, found = 0, ranOut = 1, ud;
    char         g = 0;

    if (dictOn && maxK >= n) {
        wp->len = (uint8_t)maxK;
        ranOut  = 0;
    } else {
        for (k = maxK > 8 ? maxK : 8; k > 0; k--) {
            if (2 * k > n)
                continue;
            if (k == 1 && !found) {
                wp->gcat = (char)tp_getWordGcat(z, s, 1);
                wp->len  = 1;
                ranOut   = 0;
                break;
            }
            if (m && mk_keyLookup(m, 2 * k, 0, 0)) {
                ud = 1;
            } else {
                ud = 0;
                if (!(g = (char)tp_getWordGcat(z, s, k)))
                    continue;
            }
            wp->len  = (uint8_t)k;
            wp->gcat = g;
            if (2 * k >= n) {
                ranOut = 0;
                break;
            }
            twp_setWord(&z->tw, 0, (uint8_t)k, (uint8_t)g, (uint8_t)ud);
            tp_findSecondWord(z, s + 2 * k, n - 2 * k, dictOn);
            found = 1;
        }
    }
    memset(&z->tw, 0, sizeof z->tw);
    if (ranOut || !wp->len)
        twl_getWord(&z->three, wp);
    if (m) {
        int L = 2 * wp->len;

        if (mk_keyLookup(m, L, 0, 0)) {
            char *d = tp_tryBuf(z), gc = 0;

            mk_keyLookup(m, L, d, &gc);
            wpl_addPinyin(&z->wpl, wp, d, -1);
            wp->gcat  = gc;
            wp->flags = WP_USERDICT;
            memset(z->tpBuf, 0, sizeof z->tpBuf);
        }
        mk_free(m);
    }
}

static int tp_wordSegmentation(ZhRom *z, const char *s, int n, WordProp *wp)
{
    if (sd_processChiSpec12(z, s, wp))
        return wp->len;
    tp_findFirstWord(z, s, n, wp);
    wp->src = s;
    if (wp->len == 1) {
        if (!sd_processChiSpecABA(z, s, wp))
            sd_processChiSpec10(z, s, wp);
    } else if ((wp->len & ~1) == 2 && wp->flags != WP_USERDICT) {
        sd_processChiSpec34(z, s, wp);
    }
    return wp->len;
}

/* The run of hanzi at s cut into its first word. */
static int tp_getChiWordProperty(ZhRom *z, const char *s)
{
    WordProp *wp = z->wpl.tail;
    int       n = 0, len;

    while (s[n] && getCharType(s + n) == CT_HANZI)
        n += 2;
    if (z->tpFailed && n < 0xf)
        return 0;
    if (strlen(s) == 1)
        return 1;
    if (wp->src != s && !(wp = wpl_newProp(&z->wpl))) {
        z->tpFailed = 1;
        return 0;
    }
    wp->src   = s;
    len       = tp_wordSegmentation(z, s, n, wp);
    wp->type  = CT_HANZI;
    wp->src   = s;
    wp->bytes = (uint16_t)(2 * len);
    wp->chars = (uint16_t)len;
    wp->len   = (uint8_t)len;
    if (wp->gcat == '\'')
        wp->flags |= 0x80;
    twl_reset(&z->three);
    return 2 * len;
}

static int tp_processChineseText(ZhRom *z, const char *s, int n)
{
    WordProp *t = z->wpl.tail;
    int       i = 0;

    if (t->type == 0 && t->chars == 0)
        t->src = s;
    while (n - i > 0) {
        WordProp   *cur, *np;
        const char *p;
        int         ct, b, c;

        if (z->stopped)
            return 0;
        if (z->tpFailed)
            return i;
        cur = z->wpl.tail;
        p   = s + i;
        ct  = getCharType(p);
        if (ct == CT_SPACE) {
            b = countChiSpace(p, &c, n - i);
            if (!(np = tp_getNewProp(z, p))) {
                z->tpFailed = 1;
                return i;
            }
            np->type  = CT_SPACE;
            np->bytes = (uint16_t)b;
            np->chars = (uint16_t)c;
            i += b;
            continue;
        }
        if (!(*p & 0x80))
            return i;
        if (ct == CT_HIGH || ct == CT_HALF) {
            i++;
            b = countChiSpace(p + 1, &c, n - i);
            if (cur->type == CT_SPACE) {
                cur->bytes += 1 + b;
                cur->chars += c + 1;
            } else {
                if (!(np = tp_getNewProp(z, p))) {
                    z->tpFailed = 1;
                    return i - 1;
                }
                np->type  = CT_SPACE;
                np->bytes = (uint16_t)(1 + b);
                np->chars = (uint16_t)(c + 1);
            }
            i += b;
        } else if (ct == CT_GBSYMB) {
            MatchedKeys *m = z->dictOn ? ud_maxLookup(z, p) : 0;

            if (m && m->maxLen > 0) {
                int   L = m->maxLen;
                char *d, gc = 0;

                if (!(np = tp_getNewProp(z, p))) {
                    mk_free(m);
                    z->tpFailed = 1;
                    return 0;
                }
                d = tp_tryBuf(z);
                mk_keyLookup(m, L, d, &gc);
                wpl_addPinyin(&z->wpl, np, d, -1);
                memset(z->tpBuf, 0, sizeof z->tpBuf);
                np->gcat = gc;
                /* counted from the start of the text, not from the word:
                   chsrom's */
                np->chars = (uint16_t)countCharsFromBytes(s, L);
                np->bytes = (uint16_t)L;
                mk_free(m);
                i += L;
            } else {
                mk_free(m);
                i = tp_processChiSymb(z, p, n, i);
            }
        } else if (ct == CT_HANZI) {
            i += tp_getChiWordProperty(z, p);
        } else {
            i++;
            cur->chars++;
        }
    }
    return i;
}

static int tp_processAsciiText(ZhRom *z, const char *s, int n)
{
    WordProp *t = z->wpl.tail;
    int       i = 0;

    if (t->type == 0 && t->chars == 0)
        t->src = s;
    while (n - i > 0) {
        WordProp   *cur, *np;
        const char *p;
        int         ct, ty, r, b, c;

        if (z->stopped)
            return 0;
        if (z->tpFailed)
            return i;
        p = s + i;
        if (*p & 0x80)
            return i;
        cur = z->wpl.tail;
        ct  = cur->type;
        ty  = getCharType(p);
        switch (ty) {
        case 0:
            ty = CT_SPACE;
            break;
        case 1:
            i += tp_pickupECIAnnotation(z, p);
            continue;
        case CT_SPACE:
            b = countChiSpace(p, &c, n - i);
            if (p != z->tpText) {
                int j;

                for (j = 0; j < b;) {
                    int k = j + 1;

                    if (p[j] == '\n') {
                        b = countChiSpace(p, &c, k);
                        b = k;
                    }
                    j = k;
                }
            }
            if (cur && cur->type == CT_SPACE) {
                cur->type   = CT_SPACE;
                cur->bytes += b;
                cur->chars += c;
            } else {
                if (!(np = tp_getNewProp(z, p))) {
                    z->tpFailed = 1;
                    return i;
                }
                np->type  = CT_SPACE;
                np->bytes = (uint16_t)b;
                np->chars = (uint16_t)c;
            }
            i += b;
            continue;
        case CT_ALPHA:
            if (ct == CT_ALPHA)
                goto same;
            if ((r = isPinYin(p)) > 0) {
                if (!tp_addAnsiPinYinToProp(z, cur, p, r)) {
                    z->tpFailed = 1;
                    return i;
                }
                i += r;
                continue;
            }
            break;
        case CT_DIGIT:
            ty = CT_ALPHA;
            if (ct == CT_ALPHA)
                goto same;
            i += tp_pickupAnsiDigit(z, p, n - i);
            continue;
        default:
            break;
        }
        if (ct == 0) {
            tp_addAnsiCharToProp(cur, ty);
            i++;
            continue;
        }
        if (ct != ty)
            goto fresh;
    same:
        if (cur->gcat == 'B' && tp_getAnsiPunctGcat(cur, p) == 'A')
            goto fresh;
        tp_addAnsiCharToProp(cur, ty);
        i++;
        continue;
    fresh:
        if (!tp_getNewProp(z, p)) {
            z->tpFailed = 1;
            return i;
        }
        i++;
    }
    return i;
}

/* The sentence cut into words; the answer is the bytes left unread. */
static int tp_wordsCategory(ZhRom *z, const char *s)
{
    int n = (int)strlen(s);

    wpl_newProp(&z->wpl);
    while (n > 0 && !z->tpFailed) {
        int r;

        if (z->stopped)
            return 3;
        if (!(*s & 0x80)) {
            r = tp_processAsciiText(z, s, n);
        } else {
            r = tp_processChineseText(z, s, n);
            if (n == 1 && r == 0)
                r = 1;
            if (r > n)
                r--;
        }
        s += r;
        n -= r;
    }
    tp_adjustPropList(z);
    return tp_truncatePropList(z) + n;
}

static int tp_processOneSentence(ZhRom *z, int *left)
{
    if (z->spCodeset == 0x60200)
        return 2;
    z->tpText = z->spText;
    if (!z->tpText)
        return 0;
    *left = tp_wordsCategory(z, z->tpText);
    tp_wordToPinyin(z, z->tpText);
    tp_compressPropList(z);
    return 2;
}

/* ---- InternalDict and adjustPropList --------------------------------- */

static int sd_processChiSpec712(ZhRom *z, WordProp *wp);
static int sd_processChiSpec70(ZhRom *z, WordProp *wp);
static int sd_processChiSpecABAMore(ZhRom *z, WordProp *wp);
static int sd_processChiSpec31(ZhRom *z, WordProp *wp);

/* 波音 7x7 and 视窗 with two digits are names, said digit by digit. */
static int id_processHanziAndDigit(WordProp *wp)
{
    WordProp   *nx;
    const char *py;

    if (wp->type != CT_HANZI || !(nx = getNextNoSpace(wp)))
        return 0;
    py = nx->pinyin;
    if (nx->type != CT_DIGIT && !(nx->type == CT_GBSYMB && nx->gcat == 'D'))
        return 0;
    if (!strncmp(wp->src, "\xb2\xa8\xd2\xf4", 4)) {
        if (strlen(py) != 3 || py[0] != '7' || py[2] != '7')
            return 0;
    } else if (!strncmp(wp->src, "\xca\xd3\xb4\xb0", 4)) {
        if (strlen(py) != 2)
            return 0;
    } else {
        return 0;
    }
    nx->type = CT_DIGIT;
    nx->flags |= WP_SPECDIGIT;
    return 1;
}

static int tp_isNeighboursAlpha(WordProp *wp, int dir)
{
    WordProp *q;

    if ((unsigned)(dir + 1) <= 1)
        for (q = wp; (q = getPrevNoSpace(q)) != 0;) {
            if (q->type == CT_PUNCT || q->type == CT_GBSYMB)
                continue;
            if (q->type == CT_ALPHA)
                return 1;
            break;
        }
    if ((unsigned)dir <= 1)
        for (q = wp; (q = getNextNoSpace(q)) != 0;) {
            if (q->type == CT_PUNCT)
                continue;
            if (q->type == CT_GBSYMB) {
                if (q->gcat == 'C')
                    return 1;
                continue;
            }
            return q->type == CT_ALPHA;
        }
    return 0;
}

/* Each word's type and part of speech settled from its neighbours. */
static void tp_adjustPropList(ZhRom *z)
{
    WordProp *p = z->wpl.head, *q, *r;

    while (p && p->bytes) {
        if (id_processHanziAndDigit(p)) {
            p = p->next;
            continue;
        }
        r = p;
        switch (p->type) {
        case CT_HANZI:
            if (p->pinyin)
                break;
            if ((q = getPrevNoSpace(p)) != 0) {
                switch (p->gcat) {
                case '0':
                case 'W':
                    if (q->type == CT_HANZI && q->gcat == 'F') {
                        p->flags |= 0x10;
                        q->gcat = 'L';
                    }
                    break;
                case 'F':
                    if (q->type == CT_HANZI && q->len == 1) {
                        if (!strncmp(q->src, "\xb4\xf3", 2)
                            || !strncmp(q->src, "\xd0\xa1", 2)
                            || !strncmp(q->src, "\xc0\xcf", 2)) {
                            p->flags |= 0x10;
                            q->gcat = 'L';
                        }
                    } else if (q->gcat == 'D') {
                        p->gcat = 'Q';
                    }
                    break;
                case 'D':
                    if (q->type == CT_HANZI && q->gcat == 'D')
                        p->flags |= 0x10;
                    break;
                }
            }
            if (!sd_processChiSpec712(z, p))
                sd_processChiSpec70(z, p);
            if (p->flags & 0x1000000)
                sd_processChiSpecABAMore(z, p);
            break;
        case CT_DIGIT:
            p->gcat = 'D';
            break;
        case CT_PUNCT:
            if (p->bytes == 1 && (*p->src == '-' || *p->src == '+')
                && (q = getNextNoSpace(p)) != 0 && q->type == CT_DIGIT) {
                p->gcat = 'A';
                p->flags |= 0x100;
            }
            p->type = CT_GBSYMB;
            if (p->gcat == 'M')
                goto money;
            break;
        case CT_GBSYMB:
            switch (p->gcat) {
            case 'A': p->flags |= 0x100; break;
            case 'B': p->gcat = 'B'; p->flags |= 0x10; break;
            case 'C': p->type = CT_ALPHA; break;
            case 'D': p->type = CT_DIGIT; break;
            case 'E':
                if (getPrevNoSpace(p)) {
                    p->gcat = 'B';
                    p->flags |= 0x10;
                } else {
                    p->type = CT_SPACE;
                }
                break;
            case 'M':
            money:
                q = p->next;
                if (q && (q->type == CT_DIGIT
                          || (q->type == CT_GBSYMB && q->gcat == 'D'))) {
                    const char *src = p->src;

                    q->type = CT_DIGIT;
                    wpl_exchangeProperty(&z->wpl, p, q);
                    wpl_mergeProp(&z->wpl, q);
                    q->gcat = 'M';
                    q->src  = src;
                    r       = q;
                }
                break;
            case 'P': p->flags |= 3; break;
            case 'S': p->type = CT_SPACE; break;
            }
            break;
        case 1:
            if (p->chars <= 1)
                p->type = CT_ALPHA;
            break;
        }

        if (r->type == CT_ALPHA) {
            q = r->prev;
            if (q && q->type == CT_GBSYMB && q->gcat == 'B' && q->prev
                && q->prev->type == CT_ALPHA) {
                r->flags |= 0x10;
            } else if (tp_isNeighboursAlpha(r, 0)) {
                if (r->type == CT_ALPHA && tp_isNeighboursAlpha(r, -1)
                    && (q = r->prev) != 0 && q->type == CT_SPACE
                    && isReturn(q->src) == q->bytes)
                    r->flags |= 0x10;
            } else if (r->chars <= 2) {
                const char *s = r->pinyin ? r->pinyin : r->src;
                int         j;

                for (j = 0; j < r->chars; j++)
                    if (c_lower((uint8_t)s[j]))
                        break;
                if (r->chars == 1 || r->chars == j) {
                    r->type = CT_GBSYMB;
                    r->gcat = 'I';
                    tp_removePauseBetweenDigits(r);
                    p = r->next;
                    continue;
                }
            }
        }
        if (r->type == CT_DIGIT
            || (r->type == CT_GBSYMB && r->gcat == 'D'))
            sd_processChiSpec31(z, r);
        else if (r->type == CT_GBSYMB)
            tp_removePauseBetweenDigits(r);
        p = r->next;
    }
}

/* ---- SpecDict -------------------------------------------------------- */

/* The special-word tables with what SpecDictStruct's constructor gave each:
   the bytes of a key and of an entry, the last two of which say where its
   rule begins. */
typedef struct SdSpec {
    const ZhSpec *d;
    uint8_t       key, width;
} SdSpec;

static const SdSpec SD31 = { &zh_spec31, 2, 4 };
static const SdSpec SD41 = { &zh_spec41, 3, 3 };
static const SdSpec SD43 = { &zh_spec43, 6, 6 };
static const SdSpec SD46 = { &zh_spec46, 3, 3 };
static const SdSpec SD51 = { &zh_spec51, 2, 4 };
static const SdSpec SD52 = { &zh_spec52, 4, 6 };
static const SdSpec SD61 = { &zh_spec61, 2, 4 };
static const SdSpec SD62 = { &zh_spec62, 4, 6 };
static const SdSpec SD63 = { &zh_spec63, 6, 8 };
static const SdSpec SD70 = { &zh_spec70, 1, 3 };
static const SdSpec SD71 = { &zh_spec71, 2, 4 };
static const SdSpec SD72 = { &zh_spec72, 4, 6 };
static const SdSpec SD81 = { &zh_spec81, 13, 15 };

static const uint8_t *sd_find(const SdSpec *t, const char *key, int cmp)
{
    return binaryLookupWord(key, t->d->words, cmp, t->d->nWord, t->width);
}

static const char *sd_getRule(const SdSpec *t, const uint8_t *e)
{
    const uint8_t *o = e + t->width - 2;

    return (const char *)t->d->rules + (o[0] | o[1] << 8);
}

/* SpecDict's own tables, small enough to be written here. */
static const char ChiSpec3[3][5] = {                /* 年代 月份 周年 */
    "\xc4\xea\xb4\xfa", "\xd4\xc2\xb7\xdd", "\xd6\xdc\xc4\xea"
};
static const char ChiSpec2[4][7] = {                /* 不 了 没 一 */
    "\xb2\xbb" "bu0", "\xc1\xcb" "le0", "\xc3\xbb" "mei0", "\xd2\xbb" "yi0"
};
static const char ChiSpec7[2][3] = { "\xb2\xbb", "\xd2\xbb" };  /* 不 一 */
static const char ChiSpec8[2][6] = {                /* 儿 子 */
    "\xb6\xf9" "er0", "\xd7\xd3" "zi0"
};

#define GB_DE   "\xb5\xc4"      /* 的 */
#define GB_BU   "\xb2\xbb"      /* 不 */
#define GB_YI   "\xd2\xbb"      /* 一 */
#define GB_HAO  "\xba\xc5"      /* 号 */
#define GB_YUE  "\xd4\xc2"      /* 月 */
#define GB_RI   "\xc8\xd5"      /* 日 */
#define GB_SHI  "\xca\xae"      /* 十 */
#define GB_LDQ  "\xa1\xb0"      /* “ */
#define GB_A    "\xb0\xa1"      /* 啊 */
#define GB_QM   "\xa3\xbf"      /* ？ */

/* SpecDict lends out a buffer of its own, as TextProcessor does. */
static char *sd_takeBuf(ZhRom *z)
{
    if (z->sdBuf[0x100])
        return 0;
    z->sdBuf[0x100] = 1;
    return z->sdBuf;
}

static void sd_giveBuf(ZhRom *z)
{
    memset(z->sdBuf, 0, sizeof z->sdBuf);
}

static int sd_space(char c) { return c_space((uint8_t)c); }
static int sd_digit(char c) { return c >= 0 && c_digit(c); }

/* The two-byte characters at s, however many there are. */
static int sd_countCJKChars(const char *s)
{
    int n = 0;

    while (s[2 * n] & 0x80)
        n++;
    return n;
}

/* Whether nothing but symbols that end a phrase comes after wp. */
static int tp_isLastProp(WordProp *wp)
{
    if (!wp)
        return 1;
    while ((wp = getNextNoSpace(wp)) != 0) {
        unsigned t = (unsigned)wp->type - 3;

        if (t > 0x3d)
            continue;
        if (t == 0x3c) {
            if (wp->gcat == 'B' || wp->gcat == 'R' || wp->gcat == 'P')
                return 1;
            if (wp->gcat == 'I')
                return 0;
            continue;
        }
        if ((0x2800000000000003ull >> t) & 1)
            return 0;
    }
    return 1;
}

/* Whether nothing but symbols that begin one comes before wp. */
static int tp_isFirstChineseChar(WordProp *wp)
{
    if (!wp)
        return 1;
    while ((wp = getPrevNoSpace(wp)) != 0) {
        unsigned t = (unsigned)wp->type - 3;

        if (t > 0x3d)
            continue;
        if (t == 0x3c) {
            if (wp->gcat == 'A' || wp->gcat == 'P' || wp->gcat == 'L')
                return 1;
            if (wp->gcat == 'I')
                return 0;
            continue;
        }
        if ((0x2800000000000003ull >> t) & 1)
            return 0;
    }
    return 1;
}

/* The bytes of the text that n hanzi take, and its characters in *chars. */
static int tp_matchSrcText(const char *s, int n, int *chars)
{
    int bytes = 0;

    *chars = 0;
    while (n > 0) {
        ++*chars;
        if (*s & 0x80) {
            if (getCharType(s) == CT_HANZI)
                n--;
            bytes += 2;
            s += 2;
        } else {
            bytes++;
            s++;
        }
    }
    return bytes;
}

/* Whether the sentence has the n bytes at c: before the word, just before
   it, after its start, just after it, or anywhere. */
static int su_searchChars(const char *start, const WordProp *wp,
                          const char *c, int n, int type)
{
    const char *p = wp->src;

    switch (type) {
    case 0:
        while ((p = prevChar(p, start)) != 0)
            if (!strncmp(p, c, n))
                return 1;
        return 0;
    case 1:
        return !strncmp(p - n, c, n);
    case 2:
        while ((p = nextChar(p, start)) != 0)
            if (!strncmp(p, c, n))
                return 1;
        return 0;
    case 3:
        return !strncmp(p + wp->bytes, c, n);
    case 4:
        p = start;
        while ((p = nextChar(p, start)) != 0)
            if (!strncmp(p, c, n))
                return 1;
        return 0;
    }
    return 0;
}

static int sd_lookupChinese(ZhRom *z, WordProp *wp, const char *s, int n,
                            char where)
{
    static const int type[4] = { 1, 3, 0, 2 };
    unsigned         k = (unsigned)(where - '1');

    return su_searchChars(z->tpText, wp, s, n, k <= 3 ? type[k] : 4);
}

/* A rule's outer brackets and the spaces before them taken off. */
static const char *sd_kickoffBracket(const char *s, int *plen)
{
    int         len = *plen, half = len / 2, i, j = 0;
    const char *e = s + len - 1;

    for (i = 0; i < len; i++) {
        if (s[i] == ' ')
            continue;
        if (s[i] != '(')
            return s;
        for (j = 0; j < half; j++, e--) {
            if (*e == ')') {
                const char *p = s + i + 1;
                int         k, depth = 0;

                for (k = len - 2 - i - j; k > 0; k--, p++) {
                    if (*p == ')') {
                        if (depth <= 0)
                            return s;
                        depth--;
                    } else if (*p == '(') {
                        depth++;
                    }
                }
                *plen = len - 2 - i - j;
                return s + i + 1;
            }
            if (!sd_space(*e))
                return s;
        }
        break;
    }
    *plen = len - 2 - i - j;
    return s + i + 1;
}

static int sd_getSeperator(const char *s, unsigned n)
{
    unsigned i;

    for (i = 0; i != n; i++)
        if (s[i] == '?')
            return (int)i;
    return 0;
}

static int sd_processType(const char *s)
{
    switch (*s) {
    case ']':
        return 0;
    case 'A': case 'a':
        return CT_ALPHA;
    case 'D': case 'd':
        return CT_DIGIT;
    case 'S': case 's':
        return CT_GBSYMB;
    default:
        return CT_HANZI;
    }
}

static int sd_processCondition(ZhRom *z, WordProp *wp, const char *cond,
                               int len, unsigned n);
static const char *sd_processRule(ZhRom *z, WordProp *wp, const char *rule,
                                  int len, unsigned n);

/* One condition: the words around, their parts of speech, the characters
   in the sentence. */
static int sd_processBaseCond(ZhRom *z, WordProp *wp, const char *s, int len,
                              unsigned n)
{
    WordProp   *pv, *nx, *q;
    const char *p = s, *t;
    int         i = 0, back = 1, ty;
    char        g = 0, dig = '0';

    if (!len)
        return 0;
    pv = getPrevNoSpace(wp);
    nx = getNextNoSpace(wp);
    while (i < len && p - s <= len) {
        char c = *p;

        if (c == ' ' || c == '(' || c == ']') {
            p++;
            i++;
            continue;
        }
        if (c == ')') {
            back = 1;
            p++;
            i++;
            continue;
        }
        if (c == '[') {
            switch (p[1]) {
            case '#': {
                char d = sd_digit(p[2]) ? p[2] : dig;

                if (d == '1')
                    return pv && getCharType(pv->src) == CT_DIGIT;
                dig = d;
                if (d == '0')
                    return nx && getCharType(nx->src) == CT_DIGIT;
                break;
            }
            case '+':
                ty = sd_processType(p + 2);
                q  = wp;
                do {
                    if (!(q = getPrevNoSpace(q)))
                        return 0;
                } while (q->type == ty);
                if (q->type != CT_HANZI && q->type != CT_DIGIT)
                    return 0;
                g  = q->gcat;
                pv = q;
                break;
            case '~':
                if (!nx || (nx->type != CT_HANZI && nx->type != CT_DIGIT))
                    return 0;
                g    = nx->gcat;
                back = 0;
                p += 3;
                i += 2;
                continue;
            case '`':
                return wpl_lookupGcat(wp, p[2], p[3]);
            case '.':
                return tp_isLastProp(wp);
            case '1':
                return 1;
            case '@':
                q = back ? pv : nx;
                if (!q || (unsigned)(q->type - CT_GBSYMB) > 1)
                    return 0;
                t = q->pinyin ? q->pinyin : q->src;
                return p[3] == *t;
            case '^':
                if (p[2] == ']')
                    return tp_isFirstChineseChar(wp);
                ty = sd_processType(p + 2);
                q  = wp;
                do {
                    if (!(q = getPrevNoSpace(q)))
                        return 1;
                } while (q->type == ty);
                return tp_isFirstChineseChar(q->next);
            case '!':
                return !sd_processCondition(z, wp, p + 3, len - i - 3, n);
            }
            p += 2;
            i += 2;
            continue;
        }
        if (c & 0x80) {
            int k = sd_countCJKChars(p);

            return sd_lookupChinese(z, wp, p, 2 * k, p[2 * k]);
        }
        if (!g) {
            if (!pv || (pv->type != CT_HANZI && pv->type != CT_DIGIT))
                return 0;
            g = pv->gcat;
        }
        if (c == g)
            return 1;
        p++;
        i++;
    }
    return 0;
}

/* Conditions joined by & and |, read left to right; the operands use the
   text with its brackets off, the operators are found in it as it was. */
static int sd_processCondition(ZhRom *z, WordProp *wp, const char *cond,
                               int len, unsigned n)
{
    for (;;) {
        const char *q, *p;
        int         i, depth, flat, lim, r;

        if (!len)
            return 0;
        if (*cond == ']') {
            cond++;
            len--;
        }
        q     = cond;
        p     = sd_kickoffBracket(cond, &len);
        flat  = 1;
        depth = 0;
        lim   = len > 0 ? len : 0;
        for (i = 0; i < lim; i++) {
            char c = q[i];

            if (c == '&' || c == '|') {
                if (depth) {
                    flat = 0;
                    continue;
                }
                break;
            }
            if (c == ')')
                depth--;
            else if (c == '(')
                depth++;
        }
        if (i == lim) {
            if (!flat && depth) {
                cond = p;
                continue;
            }
            return sd_processBaseCond(z, wp, p, len, n);
        }
        r = flat ? sd_processBaseCond(z, wp, p, i, n)
                 : sd_processCondition(z, wp, p, i, n);
        if (q[i] == '&' && !r)
            return 0;
        if (q[i] == '|' && r)
            return 1;
        cond = q + i + 1;
        len  = len - i - 1;
    }
}

/* The reading a rule chooses: before the colon at its level if the
   condition held, after it if not. */
static const char *sd_getPinyin(ZhRom *z, WordProp *wp, const char *s,
                                int len, int cond, unsigned n)
{
    const char *p = cond ? s : s + len - 1;
    int         step = cond ? 1 : -1, depth = 0, qs = 0, hasQ = 0, k = -1;

    for (;;) {
        char c;

        if ((unsigned)(k + 1) >= (unsigned)len)
            break;
        k++;
        c = *p;
        if (c == '?') {
            qs++;
            hasQ = 1;
        } else if (c == ')') {
            depth--;
        } else if (c == '(') {
            depth++;
        } else if (c == ':') {
            if (!(qs | depth))
                break;
            qs--;
        }
        p += step;
    }
    if (!cond)
        s += len - k;
    if (hasQ)
        return sd_processRule(z, wp, s, k, n);
    for (; k > 0; k--, s++)
        if (((uint8_t)*s < 0x80 && c_alpha(*s)) || sd_digit(*s))
            return s;
    return 0;
}

static const char *sd_processRule(ZhRom *z, WordProp *wp, const char *rule,
                                  int len, unsigned n)
{
    const char *p = sd_kickoffBracket(rule, &len);
    int         sep = sd_getSeperator(p, (unsigned)len);
    int         c = sd_processCondition(z, wp, p, sep, n);

    return sd_getPinyin(z, wp, p + sep + 1, len - sep - 1, c, n);
}

/* The reading a rule chose, written into wp and the words it splits off:
   each run of pinyin is that many hanzi of the text, and the letter after
   it their part of speech. */
static int sd_outputPinyin(ZhRom *z, WordProp *wp, const char *rp,
                           const char *text, char *out, unsigned n)
{
    char *w = out + strlen(out);
    int   done = 0;

    if (n == 1 && !strncmp(text, GB_ER, 2) && !strncmp(rp, "er0", 3)) {
        char *e = out + strlen(out);

        while (e > out && sd_space(e[-1]))
            *--e = 0;
        strcpy(e, "er0");
        return 0;
    }
    wp->len   = 0;
    wp->bytes = 0;
    wp->chars = 0;
    while (!done) {
        char     c = *rp;
        unsigned syl, step;

        if (c == ' ' || c == '(' || c == ')') {
            rp++;
            continue;
        }
        if (c == 0 || c == ':')
            break;
        if (c == '`') {
            int k = 0;

            while (rp[k] && !sd_space(rp[k]) && rp[k] != '(' && rp[k] != ')'
                   && rp[k] != ':')
                k++;
            strcat(w, " ");
            strncat(w, rp, k);
            strcat(w, " ");
            rp += k;
            continue;
        }
        syl = 0;
        for (;;) {
            int r;

            if (c == ' ')
                break;
            if ((r = isPinYin(rp)) <= 0)
                break;
            strncat(w, rp, r);
            rp += r;
            c = *rp;
            syl++;
        }
        if (*rp == ' ')
            continue;
        {
            int chars, bytes;

            if (n < syl)
                syl = n;
            bytes = tp_matchSrcText(text, (int)syl, &chars);
            wp->chars = (uint16_t)(wp->chars + chars);
            text += bytes;
            wp->len   = (uint8_t)(wp->len + syl);
            wp->bytes = (uint16_t)(wp->bytes + bytes);
            wpl_addPinyin(&z->wpl, wp, w, -1);
            *w       = 0;
            wp->gcat = c;
            n -= syl;
            step = 1;
            if (!n) {
                done = 1;
            } else {
                WordProp *np = wpl_insertProp(&z->wpl, wp);

                if (np) {
                    np->type = CT_HANZI;
                    np->src  = text;
                    wp       = np;
                }
            }
            rp += step;
        }
    }
    return wp->pinyin ? 0 : 0x10;
}

/* Words of one to three hanzi whose reading depends on where they are. */
static int sd_processChiSpec6(ZhRom *z, WordProp *wp, const char *text,
                              char *out, unsigned n)
{
    static const SdSpec *const t6[3] = { &SD61, &SD62, &SD63 };
    const SdSpec  *t;
    const uint8_t *e;
    const char    *rule, *rp;

    if (n - 1 > 2)
        return 0;
    t = t6[n - 1];
    if (!(e = sd_find(t, wp->src, 2 * n)))
        return 0;
    rule = sd_getRule(t, e);
    rp   = sd_processRule(z, wp, rule, (int)strlen(rule), n);
    if (!rp) {
        setError(z, 0x10);
        return 0;
    }
    setError(z, sd_outputPinyin(z, wp, rp, text, out, n));
    return 1;
}

/* 年代, 月份 and 周年 after a two-hanzi word make it one hanzi. */
static int sd_processChiSpec3(ZhRom *z, const char *s, WordProp *wp)
{
    (void)z;
    if (wp->len != 2 || strlen(s) < 6)
        return 0;
    if (!binaryLookupWord(s + 2, (const uint8_t *)ChiSpec3, 4, 3, 5))
        return 0;
    wp->len = 1;
    return 1;
}

/* Where a word of two or three hanzi is better cut otherwise. */
static int sd_processChiSpec4(ZhRom *z, const char *s, WordProp *wp)
{
    const SdSpec  *t;
    const uint8_t *e, *e2;
    int            len = wp->len, key, d1, d2;

    if ((len & ~1) != 2)
        return 0;
    if (s && !strncmp(s + 2 * len, GB_DE, 2))
        return 1;
    if (len >= 3) {
        /* chsrom counts this table by its key's length */
        e = binaryLookupWord(s + 2 * len - 2, SD46.d->words, 2, SD46.key,
                             SD46.width);
        if (e && (int8_t)e[2] - '0' == wp->len
            && twl_matchPattern(&z->three, (int8_t)e[2] - '1', 2, 0)) {
            wp->len = (uint8_t)((int8_t)e[2] - '1');
            return 1;
        }
        len = wp->len;
    }
    if (len == 2) {
        t   = &SD41;
        key = 2;
    } else if (len == 3) {
        t   = &SD43;
        key = SD43.key;
    } else {
        return 0;
    }
    if (!(e = sd_find(t, s, key)))
        return 0;
    if (wp->len == 3) {
        if (twl_matchPattern(&z->three, 3, 2, 0))
            return 1;
        if (twl_matchPattern(&z->three, 2, 2, 0)) {
            wp->len = 2;
            return 1;
        }
        if (twl_matchPattern(&z->three, 1, 1, 2))
            wp->len = 1;
        return 1;
    }
    if (twl_matchPattern(&z->three, 1, 3, 0)) {
        wp->len = 1;
        return 1;
    }
    if (twl_matchPattern(&z->three, 2, 2, 0))
        return 1;
    if (!twl_matchPattern(&z->three, 1, 2, 0))
        return 1;
    d1 = (int8_t)e[2] - '0';
    e2 = sd_find(t, s + 4, key);
    d2 = e2 ? (int8_t)e2[2] - '0' : 3;
    if (d2 > d1)
        wp->len = 1;
    return 1;
}

static int sd_processChiSpec34(ZhRom *z, const char *s, WordProp *wp)
{
    return sd_processChiSpec3(z, s, wp) || sd_processChiSpec4(z, s, wp);
}

/* A 不 A, A 了 A, A 没 A, A 一 A: one word, the middle neutral. */
static int sd_processChiSpecABA(ZhRom *z, const char *s, WordProp *wp)
{
    const uint8_t *e;
    char          *buf;
    size_t         l;

    if (wp->len != 1 || (wp->gcat != 'V' && wp->gcat != 'A'))
        return 0;
    if (strlen(s) < 6)
        return 0;
    if (!(e = binaryLookupWord(s + 2, (const uint8_t *)ChiSpec2, 2, 4, 7)))
        return 0;
    if (strncmp(s, s + 4, 2))
        return 0;
    wp->len = 3;
    buf     = sd_takeBuf(z);
    getPinyinFromKey(s, buf);
    l = strlen(buf);
    strcat(buf, (const char *)e + 2);
    {
        size_t m = strlen(buf);

        memcpy(buf + m, buf, l);
        buf[m + l] = 0;
    }
    wpl_addPinyin(&z->wpl, wp, buf, -1);
    sd_giveBuf(z);
    if (!strncmp(s + 2, GB_BU, 2))
        wp->flags = 0x1000000;
    return 1;
}

/* A 不 A before a question mark ends neutral. */
static int sd_processChiSpecABAMore(ZhRom *z, WordProp *wp)
{
    WordProp   *nx;
    const char *t;

    (void)z;
    if (wp->flags != 0x1000000 || !(nx = getNextNoSpace(wp)))
        return 0;
    if (nx->type != CT_GBSYMB && nx->type != CT_PUNCT)
        return 0;
    t = nx->pinyin ? nx->pinyin : nx->src;
    if (*t != '?')
        return 0;
    wp->pinyin[strlen(wp->pinyin) - 1] = '0';
    return 1;
}

/* 不 and 一 change their tone before the hanzi after them. */
static int sd_processChiSpec7(ZhRom *z, WordProp *wp, int i, char *out)
{
    const char *c = wp->src + 2 * i - 2, *nsrc;
    WordProp   *nx, *pv;
    char       *tone, *buf;

    if (!binaryLookupWord(c, (const uint8_t *)ChiSpec7, 2, 2, 3))
        return 0;
    nx = getNextNoSpace(wp);
    if (!strncmp(c, GB_YI, 2)) {
        if (wp->len == 4) {
            if (i == 2 || i == 4)
                goto yi1;
        } else if (i == 2 && wp->len == 2) {
            goto yi1;
        } else if (wp->len == 1) {
            if ((pv = getPrevNoSpace(wp)) != 0 && pv->gcat == 'D')
                goto yi1;
        }
        if (nx && nx->gcat == 'Q') {
            nsrc = nx->src;
            if (!strncmp(nsrc, GB_HAO, 2) || !strncmp(nsrc, GB_YUE, 2))
                goto yi1;
            if (!strncmp(nsrc, GB_RI, 2) && (pv = getPrevNoSpace(wp)) != 0
                && !strncmp(pv->src, GB_YUE, 2))
                goto yi1;
        }
    }
    getPinyinFromKey(c, out);
    tone = (char *)getToneFromPinyin(out);
    if (wp->len == i) {
        if (!nx || getCharType(nx->src) != CT_HANZI)
            return 1;
        nsrc = nx->src;
    } else {
        nsrc = wp->src + 2 * i;
    }
    buf = sd_takeBuf(z);
    getPinyinFromKey(nsrc, buf);
    *tone = *getToneFromPinyin(buf) != '4' ? '4' : '2';
    sd_giveBuf(z);
    return 1;
yi1:
    strcat(out, "yi1");
    return 1;
}

/* 儿 and 子 at the end of a word are neutral. */
static int sd_processChiSpec8(ZhRom *z, const char *s, char *out)
{
    const uint8_t *e = binaryLookupWord(s, (const uint8_t *)ChiSpec8, 2, 2, 6);

    (void)z;
    if (!e)
        return 0;
    strcat(out, (const char *)e + 2);
    return 1;
}

/* A hanzi alone whose part of speech, beside the word before, makes it
   neutral; and 十 between digits. */
static int sd_processChiSpec9(ZhRom *z, WordProp *wp, char *out)
{
    const char *src = wp->src;
    WordProp   *pv = getPrevNoSpace(wp), *nx = getNextNoSpace(wp);
    unsigned    g;

    (void)z;
    if (nx && nx->type == CT_HANZI && (nx->flags & 0x70))
        return 0;
    switch (wp->gcat) {
    case 'Q':
        if (pv) {
            g = (unsigned)((uint8_t)pv->gcat - 'A');
            if (g <= 0x23 && ((0x800000009ull >> g) & 1))
                return 0;
        }
        wp->gcat = 'N';
        return 0;
    case 'I':
        if (!pv)
            return 0;
        if (pv->pinyin) {
            if (!strncmp(pv->src, GB_LDQ, 2))
                return 0;
            if (pv->pinyin[strlen(pv->pinyin) - 1] == '-')
                return 0;
        }
        getPinyinFromKey(src, out + strlen(out));
        out[strlen(out) - 1] = '0';
        return 1;
    case 'O':
        if (pv) {
            g = (unsigned)((uint8_t)pv->gcat - '3');
            if (g > 0x30 || !((0x14048a5814001ull >> g) & 1))
                return 0;
        }
        wp->gcat = 'N';
        return 0;
    case 'D':
        if (pv && pv->gcat == 'D' && !strncmp(src, GB_SHI, 2)) {
            strcat(out, "shi0");
            return 1;
        }
        return 0;
    }
    return 0;
}

/* 啊 said as the vowel before it runs into it. */
static int sd_processChiSpecAA(ZhRom *z, WordProp *wp, char *out)
{
    WordProp   *pv;
    const char *e;

    (void)z;
    if (wp->len != 1 || strncmp(wp->src, GB_A, 2))
        return 0;
    if (tp_isFirstChineseChar(wp)) {
        strcat(out, strstr(wp->src, GB_QM) ? "a3" : "a1");
        return 1;
    }
    pv = getPrevNoSpace(wp);
    if (pv->type != CT_HANZI || !pv->pinyin) {
        strcat(out, "a0");
        return 1;
    }
    e = pv->pinyin + strlen(pv->pinyin) - 1;
    while (e >= pv->pinyin && *e && (sd_space(*e) || sd_digit(*e)))
        e--;
    if (e < pv->pinyin || !*e) {
        strcat(out, "a0");
        return 1;
    }
    switch (*e) {
    case 'a': case 'e': case 'i':
        strcat(out, "ya0");
        break;
    case 'n':
        strcat(out, "na0");
        break;
    case 'u':
        if (e[-1] == 'o')
            strcat(out, "wa0");
        else if (e[-1] == 'u')
            strcat(out, "ya0");
        else
            strcat(out, "a0");
        break;
    case 'o':
        strcat(out, e[-1] == 'a' ? "wa0" : "ya0");
        break;
    default:
        strcat(out, "a0");
    }
    return 1;
}

/* AA: an adjective doubled is one word; a verb doubled the same, its second
   syllable neutral, unless 一 comes before. */
static int sd_processChiSpec10(ZhRom *z, const char *s, WordProp *wp)
{
    char *buf;
    int   l;

    if (wp->gcat == 'A') {
        if (!strncmp(s, s + 2, 2))
            wp->len = 2;
        return 0;
    }
    if (wp->gcat != 'V' || strncmp(s, s + 2, 2) || !strncmp(s - 2, GB_YI, 2))
        return 0;
    wp->len = 2;
    buf     = sd_takeBuf(z);
    getPinyinFromKey(s + 2, buf);
    if (!(l = (int)strlen(buf))) {
        /* chsrom would write before the buffer */
        sd_giveBuf(z);
        return 1;
    }
    memcpy(buf + l, buf, (size_t)l);
    buf[2 * l - 1] = '0';
    buf[2 * l]     = 0;
    wpl_addPinyin(&z->wpl, wp, buf, -1);
    sd_giveBuf(z);
    return 1;
}

/* AABB of two hanzi of one part of speech is one word. */
static int sd_processChiSpec12(ZhRom *z, const char *s, WordProp *wp)
{
    const uint8_t *a, *b;

    (void)z;
    if (strlen(s) < 8 || strncmp(s, s + 2, 2) || strncmp(s + 4, s + 6, 2))
        return 0;
    if (getCharType(s) != CT_HANZI || getCharType(s + 4) != CT_HANZI)
        return 0;
    a = wordLookup(CD_INDEX, s, 1);
    b = wordLookup(CD_INDEX, s + 4, 1);
    if (!a || !b || a[2] != b[2])
        return 0;
    wp->len  = 4;
    wp->gcat = '$';
    return 1;
}

/* Words of one or two hanzi whose last syllable is neutral where their
   rule says. */
static int sd_processChiSpec5(ZhRom *z, WordProp *wp)
{
    const SdSpec  *t;
    const uint8_t *e;
    const char    *rule;
    unsigned       n = wp->len;

    if (n > 3 || !wp->src[2 * n] || !strncmp(wp->src + 2 * n, GB_DE, 2)
        || tp_isLastProp(wp))
        return 0;
    if (n == 1)
        t = &SD51;
    else if (n == 2)
        t = &SD52;
    else
        return 0;
    if (!(e = sd_find(t, wp->src, 2 * n)))
        return 0;
    rule = sd_getRule(t, e);
    if (!rule || !*rule)
        return 1;
    return sd_processCondition(z, wp, rule, (int)strlen(rule), wp->len) != 0;
}

static void sd_pickupPinyin(const char *s, char *out)
{
    int i = 0;

    if (*s == '[')
        s++;
    while (s[i] != ']') {
        out[i] = s[i];
        i++;
    }
    out[i] = 0;
}

/* A number before a measure word: a year of four digits is read digit by
   digit, and ten to ninety-nine where the measure word's rule says. */
static int sd_processChiSpec31(ZhRom *z, WordProp *wp)
{
    WordProp      *nx = getNextNoSpace(wp);
    const uint8_t *e;
    const char    *py, *rule;
    size_t         l;
    int            v = 0;

    if (!nx || (nx->type != CT_HANZI && nx->len != 1))
        return 0;
    if (!(py = wp->pinyin))
        return 0;
    for (l = 0; py[l]; l++)
        if (!sd_digit(py[l]))
            return 0;
    sscanf(py, "%d", &v);
    if (!(e = sd_find(&SD31, nx->src, SD31.key)))
        return 0;
    if (l == 4 && v <= 3000) {
        wp->flags = WP_SPECDIGIT;
        return 1;
    }
    if (l != 2 || v < 10)
        return 0;
    rule = sd_getRule(&SD31, e);
    if (rule && !sd_processCondition(z, nx, rule, (int)strlen(rule), nx->len))
        return 0;
    wp->flags |= WP_SPECDIGIT;
    return 1;
}

/* What a rule's answer says to do: a letter for the flags to set on the
   word or the one before, the part of speech, and a reading in brackets. */
static int sd_flagLetter(WordProp *wp, WordProp *pv, char c, WordProp **who)
{
    *who = wp;
    if (!pv || pv->type != CT_HANZI)
        return 1;
    switch (c) {
    case 'a': wp->flags |= 0x20; *who = pv; return 1;
    case 'b': wp->flags |= 0x10; *who = pv; return 1;
    case 'd': return 1;
    case 'e': wp->flags |= 0x40; *who = pv; return 1;
    }
    return 0;
}

static int sd_processChiSpec712(ZhRom *z, WordProp *wp)
{
    const SdSpec  *t;
    const uint8_t *e;
    const char    *rule, *p, *q;
    WordProp      *who;
    unsigned       n = wp->len;
    char          *buf;

    if (n == 1)
        t = &SD71;
    else if (n == 2)
        t = &SD72;
    else
        return 0;
    if (!(e = sd_find(t, wp->src, 2 * n)))
        return 0;
    rule = sd_getRule(t, e);
    if (!(p = sd_processRule(z, wp, rule, (int)strlen(rule), n))) {
        setError(z, 0x10);
        return 0;
    }
    while (*p && sd_space(*p))
        p++;
    if (!sd_flagLetter(wp, wp->prev, *p, &who))
        return 0;
    q = p + 1;
    while (*q && sd_space(*q))
        q++;
    if (q[1] == '[') {
        buf = sd_takeBuf(z);
        sd_pickupPinyin(q + 1, buf);
        wpl_addPinyin(&z->wpl, wp, buf, -1);
        sd_giveBuf(z);
    }
    who->gcat = *q;
    return 1;
}

static int sd_processChiSpec70(ZhRom *z, WordProp *wp)
{
    const uint8_t *e;
    const char    *rule, *p;
    WordProp      *who;
    char           key[2];

    key[0] = wp->gcat;
    key[1] = 0;
    if (!(e = sd_find(&SD70, key, 1)))
        return 0;
    rule = sd_getRule(&SD70, e);
    if (!(p = sd_processRule(z, wp, rule, (int)strlen(rule), wp->len))) {
        setError(z, 0x10);
        return 0;
    }
    while (*p && sd_space(*p))
        p++;
    if (!sd_flagLetter(wp, wp->prev, *p, &who))
        return 0;
    p++;
    while (*p && sd_space(*p))
        p++;
    who->gcat = *p;
    return 1;
}

/* Words of two hanzi or more read otherwise as a whole. */
static int sd_processChiSpec81(ZhRom *z, WordProp *wp, char *out)
{
    const uint8_t *e;
    char          *buf;

    if (wp->len == 1)
        return 0;
    buf = sd_takeBuf(z);
    memset(buf, 0, SD81.key);
    strncpy(buf, wp->src, 2 * wp->len);
    e = sd_find(&SD81, buf, SD81.key - 1);
    sd_giveBuf(z);
    if (!e)
        return 0;
    strcat(out, sd_getRule(&SD81, e));
    return 1;
}

/* ---- PinYinOutput ---------------------------------------------------- */

static const char SelfDefinePause40[] = " `p40 ";
static const char SelfDefinePause10[] = " `p10 ";

static void po_reset(ZhRom *z)
{
    z->poNoPause = 1;
    z->poIndexOn = 1;
    z->poEnglish = 0;
    z->poLen     = 0;
    z->poOffset  = 0;
    memset(z->poBuf, 0, (size_t)z->poSize);
}

static int po_init(ZhRom *z)
{
    if (!(z->poBuf = malloc(0x500)))
        return 0;
    z->poSize = 0x500;
    po_reset(z);
    return 1;
}

static void po_doubleBuffer(ZhRom *z, int n)
{
    char  *b = malloc(n >= 0 ? (size_t)(2 * n) : (size_t)-1);
    size_t l;

    if (!b)
        return;
    l = strlen(z->poBuf);
    memcpy(b, z->poBuf, l);
    b[l] = 0;
    free(z->poBuf);
    z->poBuf  = b;
    z->poSize = 2 * n;
}

static void po_appendText(ZhRom *z, const char *s, int n)
{
    if (n <= 0 && (n = (int)strlen(s)) <= 0)
        return;
    z->poLen += n;
    if (z->poLen >= z->poSize)
        po_doubleBuffer(z, z->poLen);
    strncat(z->poBuf, s, (size_t)n);
}

static void po_appendSpace(ZhRom *z)
{
    if (z->poBuf[0])
        po_appendText(z, " ", -1);
}

/* No space before a word that hangs on the one before. */
static void po_appendSpaceAfter(ZhRom *z, WordProp *wp)
{
    WordProp *nx;

    if (wp && (nx = wp->next) != 0 && nx->type != CT_HANZI && nx->gcat == 'B')
        return;
    po_appendSpace(z);
}

/* ConverterInterface::outputIndexOrParam: every mark at or before `at',
   each after a space; one if a later mark is still waiting. chsrom
   gathers them in 97 bytes of stack (Apple's in 1024) and runs off the end
   when enough parameters wait, which chsrom.dll dies of; here each goes
   straight onto the output. */
static int po_outputIndexOrParam(ZhRom *z, int at)
{
    if (!z->poIndexOn)
        return 0;
    while (z->head) {
        ZhMark *e = z->head;

        if (e->at > at)
            return 1;
        po_appendText(z, " ", 1);
        if (e->text)
            po_appendText(z, e->text, (int)strnlen(e->text, (size_t)e->len));
        else
            po_appendText(z, "`ui", 3);
        im_pop(z);
    }
    return 0;
}

static void po_outputInputType(ZhRom *z, int pinyin)
{
    if (pinyin) {
        if (z->poInputType)
            return;
        z->poInputType = 1;
        po_appendText(z, "`ip ", -1);
    } else {
        if (!z->poInputType)
            return;
        z->poInputType = 0;
        po_appendText(z, "`ic ", -1);
    }
}

/* The text of a symbol or an annotation with what the rules would read as
   their own annotations escaped. */
static void po_processSpecialChars(ZhRom *z, const char *s, int n)
{
    int ann = z->poAnn, i = 0;

    while (i < n) {
        char c = *s;

        if (ann && c == '\\') {
            if (s[1] == '\\') {
                s++;
                i++;
            } else if (s[1] == '`') {
                po_appendText(z, s, 2);
                po_appendText(z, " ", -1);
                i += 2;
                s += 2;
                continue;
            }
            po_appendText(z, "\\\\\\", -1);
        } else if (c == '|') {
            po_appendText(z, "\\", -1);
        } else if (c == '^') {
            po_appendText(z, "\\\\", -1);
        } else if (c == '`') {
            if (!ann) {
                po_appendText(z, "\\\\", -1);
            } else if (s[1] == 'g' || s[1] == 'i' || !strncmp(s, "`ui", 3)) {
                po_appendText(z, "\\", -1);
                po_appendText(z, s, 1);
                po_appendText(z, " ", -1);
                i++;
                s++;
                continue;
            }
        } else if (c == '\\') {
            po_appendText(z, "\\\\\\", -1);
        }
        if (!isChiSpace(s))
            po_appendText(z, s, 1);
        i++;
        s++;
    }
}

static void po_processSpecialChar(ZhRom *z, WordProp *wp)
{
    const char *src = wp->src;
    int         t;

    if (!wp->pinyin) {
        po_processSpecialChars(z, src, wp->chars);
        return;
    }
    t = getCharType(src);
    if (t == CT_GBSYMB ? (!strncmp(src, "\xa3\xe0", 2)
                          || !strncmp(src, "\xa1\xac", 2))
                       : t == CT_PUNCT)
        po_processSpecialChars(z, wp->pinyin, (int)strlen(wp->pinyin));
    else
        po_appendText(z, wp->pinyin, -1);
}

/* The annotation before a word: its part of speech, and with word indexes
   on, where it starts. */
static void po_appendAnnotation(ZhRom *z, WordProp *wp)
{
    char b[0x30];

    po_appendSpace(z);
    b[0] = 0;
    if (z->poWant) {
        int off = su_reMapChars(z, z->poOffset, wp->chars);

        switch (wp->type) {
        case 1: case 2: case 4:
            sprintf(b, (wp->flags & WP_SPECDIGIT) ? "`gD.%d" : "`g.%d", off);
            break;
        case 3:
            sprintf(b, "`g9.%d", off);
            break;
        case 5: case 0x3e:
            sprintf(b, "`g.%d", off);
            break;
        case 0x3f:
            sprintf(b, wp->gcat == 'C' ? "`g9.%d" : "`g.%d", off);
            break;
        case 0x40:
            if (wp->gcat)
                sprintf(b, "`g%c.%d", (uint8_t)wp->gcat, off);
            else
                sprintf(b, "`g.%d", off);
            break;
        }
        strcat(b, "_");
    } else {
        switch (wp->type) {
        case 3:
            po_appendText(z, "`g9_", -1);
            break;
        case 4:
            if (wp->flags & WP_SPECDIGIT)
                sprintf(b, "`gD%c", '_');
            break;
        case 0x3f:
            if (wp->gcat == 'C')
                po_appendText(z, "`g9_", -1);
            break;
        case 0x40:
            if (wp->gcat)
                sprintf(b, "`g%c%c", (uint8_t)wp->gcat, '_');
            break;
        }
    }
    po_appendText(z, b, -1);
}

/* A pause where the text turns from English letters to Chinese or back. */
static int po_addPauseBetweenEnglishChinese(ZhRom *z, WordProp *tmp,
                                            WordProp *wp)
{
    WordProp *pv = getPrevNoSpace(wp);
    int       t = tmp->type, eng = t == CT_ALPHA, r = 0;

    if (t == CT_SPACE)
        return 0;
    if (t == 1 && z->poAnn) {
        z->poNoPause = 0;
        return 0;
    }
    if (pv && (pv->flags & 2)) {
        z->poEnglish = (uint8_t)eng;
        return 1;
    }
    if (eng != (z->poEnglish != 0)) {
        if (!z->poNoPause) {
            po_appendText(z, SelfDefinePause40, -1);
            r = 1;
        }
        z->poEnglish = (uint8_t)eng;
    }
    z->poNoPause = 0;
    return r;
}

/* A word of the user dictionary, said as its entry says. */
static void po_outputTranslation(ZhRom *z, WordProp *wp)
{
    const char *s = wp->pinyin;
    int         first = 1, seen = 0;

    while (*s) {
        int r, k;

        while (*s && sd_space(*s))
            s++;
        if (!*s)
            break;
        if ((r = isPinYin(s)) > 0) {
            if (!first) {
                if (z->poEnglish)
                    po_appendText(z, SelfDefinePause40, -1);
                po_appendText(z, " `gN_", -1);
            }
            po_appendText(z, s, r);
            z->poEnglish = 0;
            first        = 1;
            k            = r;
        } else {
            for (k = 0; s[k] && !sd_space(s[k]); k++)
                ;
            if (!strncmp(s, "`[", 2)) {
                z->poEnglish = 0;
            } else if (seen) {
                if (!z->poEnglish)
                    po_appendText(z, SelfDefinePause40, -1);
                po_appendText(z, " `g9_", -1);
                z->poEnglish = 1;
            } else {
                char *p = z->poBuf + strlen(z->poBuf);

                while (*p != '`')
                    p--;
                p[2]         = '9';
                z->poEnglish = 1;
            }
            po_appendText(z, s, k);
            first = 0;
        }
        s += k;
        seen = 1;
    }
}

/* What TextProcessor left joined into what is said as one word. */
static void po_accumulateProp(WordProp *src, WordProp *dst)
{
    static const uint64_t keep = 0xa00000000000000dull;  /* 1 3 4 3e 40 */
    unsigned              d = (unsigned)dst->type - 1, s;

    dst->bytes = (uint16_t)(dst->bytes + src->bytes);
    dst->chars = (uint16_t)(dst->chars + src->chars);
    dst->len   = (uint8_t)(dst->len + src->len);
    if (d <= 0x3f) {
        if ((keep >> d) & 1)
            return;
        if ((0x4000000000000010ull >> d) & 1) {   /* 5 3f */
            s = (unsigned)src->type - 1;
            if (s > 0x3f || !((keep >> s) & 1))
                return;
        }
    }
    dst->type  = src->type;
    dst->gcat  = src->gcat;
    dst->flags = src->flags;
}

static int typeIn(int t, unsigned base, uint64_t mask)
{
    unsigned k = (unsigned)t - base;

    return k <= 63 && ((mask >> k) & 1);
}

/* How many words from p are said as one, and what they are together. */
static int po_getWordFromPropList(ZhRom *z, WordProp *p, WordProp *tmp)
{
    WordProp *last = p, *q;
    int       ct = p->type, count = 1, join = 0;

    *tmp = *p;
    if ((unsigned)(ct - 2) <= 0x3e) {
        if ((0x5000000000000006ull >> (ct - 2)) & 1)
            join = 1;
        else if (ct == CT_SPACE)
            join = z->wpl.head == p;
        else if (ct == CT_GBSYMB)
            join = p->gcat != 'A';
    }
    for (;;) {
        int qt;

        if (!(q = last->next))
            return count;
        if (join && q->type != CT_SPACE && !(q->flags & 0x70)) {
            if ((q->type != CT_GBSYMB && q->type != CT_PUNCT) || q->gcat != 'B')
                return count;
        }
        if (q->flags & 0x10)
            goto take;
        qt = q->type;
        if (qt == CT_SPACE) {
            WordProp *nn = q->next;

            po_accumulateProp(q, tmp);
            count++;
            if (nn && (nn->type == CT_HANZI || nn->gcat != 'B')
                && !(last->type == CT_GBSYMB && last->gcat == 'A'))
                return count;
            if (last->type == CT_GBSYMB && last->gcat == 'A') {
                last = q;
                continue;
            }
            join = 1;
            last = q;
            continue;
        }
        if (ct == CT_SPACE && tmp->type == CT_SPACE && last->bytes > 2)
            return count;
        if (ct != 1 && qt == CT_GBSYMB && q->gcat == 'B')
            goto take;
        switch (ct) {
        case CT_SPACE:
            po_accumulateProp(q, tmp);
            count++;
            join = 1;
            last = q;
            ct   = CT_SPACE;
            continue;
        case CT_ALPHA:
        case 0x3e:
            if (qt == CT_HANZI || q->gcat != 'B')
                return count;
            goto take;
        case CT_DIGIT:
            if (qt != CT_DIGIT || (q->prev && q->prev->gcat == 'M'))
                return count;
            po_accumulateProp(q, tmp);
            count++;
            join = 1;
            last = q;
            ct   = CT_DIGIT;
            continue;
        case CT_GBSYMB:
            switch (tmp->gcat) {
            case 'A':
                po_accumulateProp(q, tmp);
                if (typeIn(qt, 3, 0x2800000000000003ull)) {
                    tmp->type = qt;
                    tmp->gcat = q->gcat;
                    ct        = qt;
                } else {
                    if (qt == CT_GBSYMB
                        && (q->gcat == 'C' || q->gcat == 'D' || q->gcat == 'I'))
                        tmp->gcat = q->gcat;
                    ct = CT_GBSYMB;
                }
                count++;
                last = q;
                continue;
            case 'M':
            case 'B':
                if (count > 1)
                    return count;
                po_accumulateProp(q, tmp);
                tmp->gcat = q->gcat;
                if (typeIn(qt, 1, 0xa00000000000000dull)) {
                    tmp->type = qt;
                    ct        = qt;
                } else {
                    ct = CT_GBSYMB;
                }
                count++;
                last = q;
                continue;
            }
            return count;
        case CT_HANZI:
            if (!(q->flags & 0x60))
                return count;
            po_accumulateProp(q, tmp);
            count++;
            join = 1;
            last = q;
            ct   = CT_HANZI;
            continue;
        default:
            return count;
        }
    take:
        po_accumulateProp(q, tmp);
        count++;
        join = 1;
        last = q;
    }
}

/* The k words from p said as the one tmp describes. */
static void po_wordPYOutput(ZhRom *z, WordProp *tmp, WordProp *p, int k)
{
    WordProp *q = p;
    int       n = k > 0 ? k : 0;

    if (!po_addPauseBetweenEnglishChinese(z, tmp, p) && tmp->type == CT_HANZI
        && (p->flags & 1) && getPrevNoSpace(p) && p->pinyin)
        po_appendText(z, SelfDefinePause40, -1);
    po_appendAnnotation(z, tmp);
    while (n-- > 0) {
        const char *py = q->pinyin;
        WordProp   *nx;

        if (py && p->flags == WP_USERDICT) {
            po_outputTranslation(z, p);
        } else {
            switch (q->type) {
            case 1:
                if (py)
                    po_processSpecialChars(z, py, (int)strlen(py));
                else
                    po_processSpecialChars(z, q->src, q->bytes);
                break;
            case CT_SPACE:
                if (k == 1)
                    po_appendSpaceAfter(z, q);
                break;
            case CT_ALPHA:
            case 0x3e:
                if (py)
                    po_appendText(z, py, -1);
                else
                    po_appendText(z, q->src, q->bytes);
                break;
            case CT_DIGIT:
            case CT_HANZI:
                po_appendText(z, py, -1);
                break;
            case CT_GBSYMB:
                po_processSpecialChar(z, q);
                if (q->gcat == 'P')
                    po_appendText(z, SelfDefinePause40, -1);
                break;
            }
        }
        if (!(nx = q->next))
            return;
        if (tmp->type == CT_HANZI && (q->flags & 2) && nx->type == CT_HANZI
            && q->type == CT_HANZI && getNextNoSpace(p)) {
            po_appendText(z, p->pinyin ? SelfDefinePause40 : SelfDefinePause10,
                          -1);
        } else {
            q->flags &= ~2u;
        }
        q = nx;
    }
}

/* The length of the word at s and the spaces after it. */
static int po_getNextPinYinWord(const char *s)
{
    int i = 0, sp = 0;

    for (; s[i]; i++) {
        int c = sd_space(s[i]);

        if (!c && sp)
            break;
        sp = c;
    }
    return i;
}

static void po_insertIndexToPinYin(ZhRom *z, const char *text)
{
    char b[0x20];
    int  need = (int)strlen(text) + 0x32, k;

    if (z->poBuf)
        need += (int)strlen(z->poBuf);
    if (z->poSize < 2 * need)
        po_doubleBuffer(z, need);
    while ((k = po_getNextPinYinWord(text)) != 0) {
        sprintf(b, "`g.%d_", k);
        po_appendText(z, b, -1);
        po_appendText(z, text, k);
        text += k;
    }
}

/* Text given as pinyin is passed on as it is. */
static int po_outputPinyinInput(ZhRom *z, char **out, const char *text)
{
    /* only with text, for the reason po_sentenceToPinyin gives for `ic */
    if (text)
        po_outputInputType(z, 1);
    po_outputIndexOrParam(z, 0);
    if (!text)
        return 0;
    if (z->poWant) {
        po_insertIndexToPinYin(z, text);
    } else {
        int need = (int)(strlen(z->poBuf) + strlen(text)) + 2;

        if (z->poSize < need)
            po_doubleBuffer(z, need / 2 + 1);
        po_appendText(z, " ", -1);
        po_appendText(z, text, -1);
    }
    po_outputIndexOrParam(z, (int)strlen(text));
    *out = z->poBuf;
    return 2;
}

static int po_sentenceToPinyin(ZhRom *z, char **out, int indexOn)
{
    WordProp *p;
    int       at, more;

    z->poWant    = z->spWantWordIndex;
    z->poAnn     = z->spAnnotations;
    z->poIndexOn = (uint8_t)indexOn;
    if (z->spCodeset == 0x60200)
        return po_outputPinyinInput(z, out, z->spText);
    /* Only with text. chsrom says `ic on a sentence of parameters alone as
       well, but 6.1's interface hands its settings to the engine itself and
       never gives the romanizer parameters before the first text, so there
       the `ic goes out with the first sentence. Ours hands its settings
       over as parameters, and an `ic spent on them would not reach the
       sentence at all. */
    if (z->spText)
        po_outputInputType(z, 0);
    p    = z->wpl.head;
    at   = su_getInitOffset(z);
    more = po_outputIndexOrParam(z, z->spText ? at : 0x7fffffff);
    while (p) {
        WordProp tmp;
        int      k = po_getWordFromPropList(z, p, &tmp), n;

        po_wordPYOutput(z, &tmp, p, k);
        for (n = k > 0 ? k : 0; n > 0; n--)
            p = p ? p->next : 0;
        if (more) {
            at += su_reMapBytes(z, z->poOffset, tmp.chars);
            more = po_outputIndexOrParam(z, at);
        }
        z->poOffset += tmp.chars;
    }
    *out = z->poBuf;
    return 2;
}

/* ---- UnicodeConverter ------------------------------------------------ */

/* GBK for UCS-2, as Windows' chsrom.dll has it (the vtable's, which takes
   the flag, rather than the two-argument one beside it). Each code point's
   value is strncat'ed two bytes at most, so that one whose first byte is
   nought adds nothing; a code point with none, and every one from U+A000 to
   U+DFFF, is a space. The backslash is one with the flag or without: with
   it chsrom adds two bytes of "\\\0", which is the same. */
/* GB2312 into UTF-16 (UnicodeConverter::MBCSToUCS2, 1000c0e0). A byte
   below a1 is itself; a pair is looked up, a gap in the table being a
   space, and a pair that is not GB2312 says nothing at all. */
static int32_t zh_MBCSToUCS2(EvvRom *r, const char *in, uint16_t **out)
{
    ZhRom         *z = (ZhRom *)r;
    const uint8_t *p = (const uint8_t *)in;
    uint16_t      *o;
    uint32_t       need;

    if (!in) {
        *out = 0;
        return 0;
    }
    need = (uint32_t)strlen(in) + 1;
    if (!z->wide || z->wideSize < need) {
        free(z->wide);
        z->wideSize = need;
        if (!(z->wide = malloc(2 * (size_t)need))) {
            setError(z, ZE_MEMORY);
            return 1;
        }
    }
    memset(z->wide, 0, 2 * (size_t)need);
    for (o = z->wide; *p; ) {
        if (p[0] < 0xa1) {
            *o++ = p[0];
            p++;
            continue;
        }
        /* chsrom steps over the nought after a lone lead byte and reads
           on past the text; ours stops there */
        if (!p[1])
            break;
        if (p[1] >= 0xa1) {
            int idx = p[0] + 0x5e * p[1] - 0x3bbf;

            if (idx >= 0 && idx < 0x2284)
                *o++ = zh_uniLead[idx] ? zh_uniLead[idx] : 0x20;
        }
        p += 2;
    }
    *out = z->wide;
    return 0;
}

static int32_t zh_UCS2ToMBCS(EvvRom *r, const uint16_t *in, char **out,
                             int32_t flag)
{
    ZhRom   *z = (ZhRom *)r;
    char    *p;
    uint32_t n = 0, need;

    (void)flag;
    if (!in) {
        *out = 0;
        return 0;
    }
    while (in[n])
        n++;
    need = 2 * n + 1;
    if (!z->uni || z->uniSize < need) {
        free(z->uni);
        z->uniSize = need;
        if (!(z->uni = malloc(need))) {
            setError(z, ZE_MEMORY);
            return 1;
        }
    }
    memset(z->uni, 0, z->uniSize);
    for (p = z->uni; *in; in++) {
        uint16_t c = *in, v;

        if (c < 0xa000)
            v = c == 0x5c ? 0x5c : zh_uniAI[c];
        else if (c < 0xe000)
            v = 0x20;
        else
            v = zh_uniR[c - 0xe000];
        if (!v) {
            *p++ = ' ';
            continue;
        }
        if (v & 0xff) {
            *p++ = (char)(v & 0xff);
            if (v >> 8)
                *p++ = (char)(v >> 8);
        }
    }
    *out = z->uni;
    return 0;
}

/* ---- ConverterInterface and Romanizer -------------------------------- */

static int32_t zh_addText(EvvRom *r, const char *text, int32_t len,
                          int32_t flag)
{
    ZhRom  *z = (ZhRom *)r;
    int32_t cs;
    size_t  n;

    if (!text || !len)
        return 1;
    z->inputType = (uint8_t)flag;
    cs = z->codeset;
    if (cs == 0x60100) {
        /* chsrom sizes this by len alone; a length of -1 is the text's */
        if (len < 0)
            len = (int32_t)strlen(text);
        free(z->big5);
        if (!(z->big5 = malloc((size_t)len + 1)))
            return 0;
        z->big5[len] = 0;
        BIG5ToGBConverter(text, (unsigned)len, z->big5);
        text = z->big5;
        len  = (int32_t)strlen(text);
    } else if (cs != 0 && cs != 0x60000 && cs != 0x60800 && cs != 0x60200) {
        return 0;
    }
    if (!len)
        return 0;
    n = strlen(text);
    if (len >= 0 && (size_t)len < n)
        n = (size_t)len;
    if (n) {
        z->waiting        = text;
        z->waitingLen     = (uint32_t)n;
        z->waitingCodeset = cs;
    }
    return 1;
}

static int32_t zh_insertIndex(EvvRom *r)
{
    return im_push((ZhRom *)r, 0, 0);
}

static int32_t zh_addParam(EvvRom *r, const char *text, int32_t len)
{
    if (!text || !len)
        return 1;
    return im_push((ZhRom *)r, text, len);
}

static int32_t zh_stop(EvvRom *r)
{
    ((ZhRom *)r)->stopped = 1;
    return 1;
}

static void rom_reset(ZhRom *z)
{
    wpl_reset(&z->wpl);
    po_reset(z);
    z->tpText   = 0;
    z->tpFailed = 0;
}

static int32_t zh_resume(EvvRom *r)
{
    ZhRom *z = (ZhRom *)r;

    while (z->busy)
        th_sleep(100, 0);
    im_remove(z);
    su_reset(z, 1);
    rom_reset(z);
    z->stopped = 0;
    return 1;
}

static int rom_processText(ZhRom *z, char **out, int ann)
{
    const char *s = 0;
    int         rc, left = 0, n = 0;

    rom_reset(z);
    rc = su_getSentence(z, &s, ann);
    if ((unsigned)(rc + 1) < 3)
        return rc;
    if (rc != 2 && rc != 4)
        return 0;
    z->spWantWordIndex = z->wantWordIndex;
    z->spAnnotations   = z->inputType;
    z->spCodeset       = z->codeset;
    z->spText          = s;
    rc = tp_processOneSentence(z, &left);
    if (rc == -1 || rc == 3)
        return rc;
    rc = po_sentenceToPinyin(z, out, 1);
    if (s)
        n = (int)strlen(s) - left;
    su_processedSentence(z, n, z->poOffset);
    return rc;
}

/* A sentence that comes out as nothing but spaces is passed over for the
   next one. */
static int32_t zh_processSentence(EvvRom *r, char **out, int32_t annotated)
{
    ZhRom      *z = (ZhRom *)r;
    int         rc, res = 2;
    const char *p;

    if (z->stopped)
        return 3;
    z->busy = 1;
    rc = rom_processText(z, out, (uint8_t)annotated);
    if (z->stopped)
        rc = 3;
    if (rc == 2) {
        for (p = *out; *p && c_space((uint8_t)*p); p++)
            ;
        if (*p) {
            z->busy = 0;
            return 2;
        }
        rc = zh_processSentence(r, out, annotated);
    }
    if (rc != 5)
        res = rc;
    z->busy = 0;
    return res;
}

/* ---- RomUserDict and the dictionary calls --------------------------- */

#ifndef CHSROM_PROBE_MAIN
#include <sys/stat.h>

extern void   *cpp_new(uint32_t n);
extern void    cpp_delete(void *p);
extern int32_t fileFindInPath(const char *name, char *out);

/* Both bytes a1-fe: a character of GB2312's square. */
static int isGBChar(const uint8_t *p)
{
    return (uint8_t)(p[0] + 1) >= 0xa2 && (uint8_t)(p[1] + 1) > 0xa1;
}

/* A word is GB2312 characters and nothing else, and an empty one passes. */
static int ud_checkKey(const void *w)
{
    const uint8_t *p = w;

    if (!p)
        return 0;
    for (; *p; p += 2)
        if (!isGBChar(p))
            return 0;
    return 1;
}

/* What it is said as is ASCII, pinyin; none passes too. */
static int ud_checkTranslation(const void *v)
{
    const uint8_t *p = v;

    if (!p)
        return 1;
    for (; *p; p++)
        if (*p & 0x80)
            return 0;
    return 1;
}

/* A word or its text in GB2312: Big5 is converted into a buffer of the
   caller's, the GB codesets and nought pass as they are, and any other
   gives a length of nought. chsrom converts into the buffer addText uses
   and leaves the answer unset for a codeset it does not know; neither is
   kept. */
static int32_t trans2defaultCodeset(const void *in, int32_t len,
                                    int32_t codeset, char **out, char **buf)
{
    *out = (char *)in;
    if (codeset == 0 || codeset == 0x60000 || codeset == 0x60800
        || codeset == 0x60200)
        return len;
    if (codeset != 0x60100)
        return 0;
    /* chsrom does not ask whether there is anything to convert: nothing in
       Big5 comes out as its converter's empty buffer, so a Big5 instance's
       update with no translation stores an empty one rather than removing
       the word, and 6.1 then finds the word and answers that it has none.
       Ours does the same without reading through the null. */
    if (!in)
        len = 0;
    if (len < 0 || !(*buf = malloc((size_t)len + 1)))
        return 0;
    (*buf)[len] = 0;
    if (in)
        BIG5ToGBConverter(in, (unsigned)len, *buf);
    *out = *buf;
    return (int32_t)strlen(*buf);
}

static void *zh_newDict(EvvRom *r)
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

/* The one in force is let go whether or not it was this one: chsrom's. */
static void zh_deleteDict(EvvRom *r, void *dict)
{
    if (dict) {
        sl_dtor(dict);
        cpp_delete(dict);
    }
    ((ZhRom *)r)->dict = 0;
}

static void zh_setDict(EvvRom *r, void *dict)
{
    ((ZhRom *)r)->dict = dict;
}

static int32_t zh_loadDict(EvvRom *r, void *dict, int32_t which,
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

static int32_t zh_saveDict(EvvRom *r, void *dict, int32_t which,
                           const char *name)
{
    int32_t n = sl_save(dict, name);

    (void)r;
    (void)which;
    if (n >= 0)
        return 0;
    return n == -1 ? -2 : n == -2 ? -1 : -3;
}

/* The word's length goes down cut to a byte, and is the key's. */
static int32_t zh_lookupDictExt(EvvRom *r, void *dict, int32_t which,
                                void *word, int32_t wordLen, void **value,
                                int32_t *valueLen, int32_t *pos,
                                int32_t codeset)
{
    char        *w, *big5 = 0, *copy;
    int32_t      n, rc = -3;
    Key          key;
    Translation *t;

    (void)r;
    (void)which;
    n = (uint8_t)trans2defaultCodeset(word, wordLen, codeset, &w, &big5);
    copy = w;
    if (n && w && w != word) {
        copy = strdup(w);
        free(big5);
        big5 = 0;
    }
    if (copy && n && ud_checkKey(copy)) {
        key_ctor(&key, copy, n);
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
    }
    if (copy != word)
        free(copy);
    free(big5);
    return rc;
}

/* An entry put in, or taken out when there is no text for it. The word is
   stored, its text both as the value and the extra, and what goes in is
   not checked for having gone in. */
static int32_t zh_updateDictExt(EvvRom *r, void *dict, int32_t which,
                                void *word, int32_t wordLen, void *value,
                                int32_t valueLen, int32_t pos,
                                int32_t codeset)
{
    char       *w, *v, *big5 = 0, *vbig5 = 0, *copy;
    int32_t     n, rc = -3;
    Key         key;
    Translation t;

    (void)r;
    (void)which;
    n = trans2defaultCodeset(word, wordLen, codeset, &w, &big5);
    copy = w;
    if (n && w && w != word) {
        copy = strdup(w);
        free(big5);
        big5 = 0;
    }
    trans2defaultCodeset(value, valueLen, codeset, &v, &vbig5);
    if (copy && n && ud_checkKey(copy) && ud_checkTranslation(v)) {
        key_ctor(&key, copy, n);
        if (v) {
            tr_ctor(&t, v, (int32_t)strlen(v), copy, v, pos);
            sl_insert(dict, &key, &t);
            tr_dtor(&t);
        } else {
            sl_remove(dict, &key);
        }
        key_dtor(&key);
        rc = 0;
    }
    if (copy != word)
        free(copy);
    free(big5);
    free(vbig5);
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

static int32_t zh_findFirstDictExt(EvvRom *r, void *dict, int32_t which,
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

static int32_t zh_findNextDictExt(EvvRom *r, void *dict, int32_t which,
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
#define ZH_DICT_OPS .newDict = zh_newDict, .deleteDict = zh_deleteDict, \
    .setDict = zh_setDict, .loadDict = zh_loadDict, .saveDict = zh_saveDict, \
    .lookupDictExt = zh_lookupDictExt, .updateDictExt = zh_updateDictExt, \
    .findFirstDictExt = zh_findFirstDictExt, \
    .findNextDictExt = zh_findNextDictExt,
#else
#define ZH_DICT_OPS
#endif

/* chsrom has neither: they are the base class's, which give back nothing,
   so a word in the user dictionary is the bytes it was given. */
static int32_t zh_mbcs2Rom(EvvRom *r, const char *in, char **out)
{
    (void)r; (void)in;
    *out = 0;
    return 1;
}

static int32_t zh_rom2Mbcs(EvvRom *r, const char *in, char **out)
{
    (void)r; (void)in;
    *out = 0;
    return 1;
}

static void zh_release(EvvRom *r)
{
    ZhRom *z = (ZhRom *)r;

    while (z->head)
        im_pop(z);
    pyb_free(&z->wpl.pyb);
    free(z->join);
    free(z->big5);
    free(z->tfBuf);
    free(z->tfCopy);
    free(z->poBuf);
    free(z->uni);
    free(z->wide);
    free(z);
}

static const EvvRomOps ZH_OPS = {
    zh_release, zh_addText, zh_insertIndex, zh_processSentence, zh_stop,
    zh_resume, zh_UCS2ToMBCS, zh_setParam, zh_getParam, zh_clearErrors,
    zh_progStatus, zh_errorMessage, zh_addParam,
    ZH_DICT_OPS
    .mbcs2Rom = zh_mbcs2Rom,
    .rom2Mbcs = zh_rom2Mbcs,
    /* 6.1 romanizes the root volume's words and no other's */
    .rootOnly = 1,
    .MBCSToUCS2 = zh_MBCSToUCS2,
};

EvvRom *zh_rom_new(const char *dir)
{
    ZhRom *z = calloc(1, sizeof *z);

    (void)dir;
    if (!z)
        return 0;
    z->base.ops = &ZH_OPS;
    z->codeset  = 0x60000;
    z->dictOn   = 1;
    /* PinYinOutput's constructor never sets poInputType, and nothing but
       the two writes in po_outputInputType ever does, so chsrom.dll's first
       sentence begins `ic or `ip by what the heap held. A program that makes
       an instance and speaks, as a screen reader does, finds it set: under
       6.1's eci.dll, test/harness/eti.c and a plain driver both see Chinese
       input open with `ic and pinyin input with nothing, so the rules read
       pinyin's untoned Latin as untoned pinyin until Chinese text has been
       read. A program that works the dictionary first finds it clear. The
       first is what this keeps. */
    z->poInputType = 1;
    initDicts();
    pyb_init(&z->wpl.pyb);
    twl_init(&z->three);
    if (!z->wpl.pyb.block[0] || !po_init(z)) {
        zh_release(&z->base);
        return 0;
    }
    su_reset(z, 1);
    rom_reset(z);
    return &z->base;
}

#ifdef CHSROM_PROBE_MAIN
/* The same driving as tools/syn61/rom/korprobe.c gives chsrom.dll with
   ROMLANG=0x60000, so the two can be diffed line for line. @X<first>,<count>
   is UCS2ToMBCS over a run of code points, as korprobe's dictcmd.h prints
   it. */
static void put_bytes(const void *p, int n)
{
    const unsigned char *b = p;

    if (!p) {
        printf("(null)");
        return;
    }
    for (int i = 0; i < n; i++)
        if (b[i] >= 0x20 && b[i] < 0x7f && b[i] != '%')
            putchar(b[i]);
        else
            printf("%%%02x", b[i]);
}

static void ucs2_cmd(EvvRom *r, int n, const char *s)
{
    static uint16_t w[0x400];
    char *out = (char *)1;
    int   first = (int)strtol(s, 0, 0), count = atoi(strchr(s, ',') + 1);
    int   k, m = 0, rc;

    for (k = 0; k < count && m < 0x3ff; k++)
        if (first + k)
            w[m++] = (uint16_t)(first + k);
    w[m] = 0;
    rc = r->ops->UCS2ToMBCS(r, w, &out, 1);
    printf("%d\tX %d ", n, rc & 0xff);
    if (out == (char *)1)
        printf("untouched");
    else if (!out)
        printf("null");
    else {
        int e = 2 * m + 1;

        while (e > 0 && !out[e - 1])
            e--;
        put_bytes(out, e);
    }
    printf("\n");
}

int main(int argc, char **argv)
{
    static char line[65536];
    EvvRom     *r;
    FILE       *f;
    int         n = 0, flag = 1, annotated = argc > 2 ? atoi(argv[2]) : 0;

    if (argc < 2 || !(f = fopen(argv[1], "rb")))
        return 2;
    setvbuf(stdout, 0, _IOLBF, 1 << 16);
    r = zh_rom_new("");
    r->ops->setParam(r, 2, getenv("ROMLANG") ? strtol(getenv("ROMLANG"), 0, 0)
                                              : 0x60000);
    while (fgets(line, sizeof line, f)) {
        size_t len = strlen(line);

        n++;
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        if (!len)
            continue;
        if (line[0] == '@' && line[1] == 'X') {
            ucs2_cmd(r, n, line + 2);
            continue;
        }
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
#endif
