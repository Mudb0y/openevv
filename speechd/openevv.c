/* OpenEVV output module for Speech Dispatcher.
 *
 * Speech Dispatcher owns audio playback. This executable receives SSIP module
 * commands on standard input, synthesizes with OpenEVV, and sends 16-bit mono
 * PCM plus events back over the module protocol. It is intentionally linked
 * with the engine instead of starting build/evv for each utterance: one live
 * instance makes cancellation, index marks, and rapid speech practical.
 */

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <speech-dispatcher/spd_module_main.h>

#include "evv_abi.h"

enum { FRAME_SAMPLES = 2048, MAX_LANGUAGES = 32, VOICES_PER_LANGUAGE = 8 };
enum { PARAM_TEXT_MODE = 2, PARAM_SAMPLE_RATE = 5, PARAM_LANGUAGE = 9,
       PARAM_WIDEBAND = 32 };
enum { TEXT_MODE_DEFAULT = 0, TEXT_MODE_ALPHA_SPELL = 1,
       TEXT_MODE_ALL_SPELL = 2 };
enum { VOICE_GENDER, VOICE_HEAD_SIZE, VOICE_PITCH, VOICE_FLUCTUATION,
       VOICE_ROUGHNESS, VOICE_BREATHINESS, VOICE_SPEED, VOICE_VOLUME };
enum ECIMessage { eciWaveformBuffer, eciPhonemeBuffer, eciIndexReply };
enum ECICallbackReturn { eciDataNotProcessed, eciDataProcessed, eciDataAbort };

typedef struct OldInst OldInst;

typedef struct {
    uint32_t id;
    const char *tag;
    const char *locale;
    const char *name;
    /* How the engine wants this language's text. TEXT_WESTERN is the single
     * bytes of the Windows Western set, converted here. A language that
     * declares code points of its own -- which is Polish and none of the nine
     * IBM shipped -- has its text converted by the engine itself, so it is
     * TEXT_UTF8 and passed on as it came: converting it here as well would
     * turn every letter the Western set has not got into a question mark
     * before the engine ever saw it. A language whose text goes through a
     * romanizer -- Japanese, Korean and Mandarin -- is TEXT_UTF16: the instance is told
     * the language with eciUnicodeCodeSet in it and handed UTF-16, which its
     * romanizer converts to the code set it reads. */
    int wantsUtf8;
} LanguageInfo;

typedef struct {
    int rate;
    int pitch;
    int pitchRange;
    int volume;
    SPDPunctuation punctuation;
    SPDSpelling spelling;
    SPDCapitalLetters capitals;
    SPDVoiceType voiceType;
    char *language;
    char *synthesisVoice;
} ModuleSettings;

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} TextBuffer;

#define TEXT_WESTERN 0
#define TEXT_UTF8    1
#define TEXT_UTF16   2

/* eciUnicodeCodeSet: ORed into a language, it says the text is UTF-16. */
#define UNICODE_CODE_SET 0x800

static const LanguageInfo knownLanguages[] = {
    { 0x00010000, "enus", "en-US", "American English",     0 },
    { 0x00010001, "engb", "en-GB", "British English",      0 },
    { 0x00020000, "eses", "es-ES", "Castilian Spanish",    0 },
    { 0x00020001, "esus", "es-MX", "Mexican Spanish",      0 },
    { 0x00030000, "frfr", "fr-FR", "French",               0 },
    { 0x00030001, "frca", "fr-CA", "Canadian French",      0 },
    { 0x00040000, "dede", "de-DE", "German",               0 },
    { 0x00050000, "itit", "it-IT", "Italian",              0 },
    { 0x00090000, "fifi", "fi-FI", "Finnish",              0 },
    { 0x00070000, "ptbr", "pt-BR", "Brazilian Portuguese", 0 },
    { 0x00110000, "plpl", "pl-PL", "Polish",               TEXT_UTF8 },
    { 0x00080000, "jajp", "ja-JP", "Japanese",             TEXT_UTF16 },
    { 0x000a0000, "kokr", "ko-KR", "Korean",               TEXT_UTF16 },
    { 0x00060000, "zhcn", "zh-CN", "Mandarin Chinese",     TEXT_UTF16 },
};

static const char *const voiceNames[VOICES_PER_LANGUAGE] = {
    "male1", "female1", "child", "male2",
    "male3", "female2", "elderly-female", "elderly-male"
};

static OldInst *engine;
static short audioFrame[FRAME_SAMPLES];
static uint32_t availableLanguages[MAX_LANGUAGES];
static int languageCount;
static uint32_t currentLanguage;
static SPDVoice **speechdVoices;
static char **markNames;
static size_t markCount;
static char *pendingIcon;
static volatile int stopRequested;
static volatile int pauseRequested;
static volatile int pauseIndexReached;
static int engineStarted;
static int debugEnabled;
/* The wideband voice, which the configuration file turns on: the engine's
   own sound below about 5.4 kHz and a top above it, made at 22,050 and so
   handed to the server at that rate rather than at 11,025. */
static int widebandEnabled;
static int outputRate = 11025;
static int logLevel;
static FILE *debugFile;
static ModuleSettings settings = {
    .rate = 0,
    .pitch = 0,
    .pitchRange = 0,
    .volume = 0,
    .punctuation = SPD_PUNCT_NONE,
    .spelling = SPD_SPELL_OFF,
    .capitals = SPD_CAP_NONE,
    .voiceType = SPD_MALE1,
};

OldInst *STDCALL eo_newEx(int32_t language);
int STDCALL es_delete(OldInst *h);
int STDCALL et_addText(OldInst *h, const char *text);
int STDCALL et_insertIndex(OldInst *h, int32_t index);
int STDCALL et_synthesize(OldInst *h);
int STDCALL ev_setOutputBuffer(OldInst *h, int32_t n, void *buf);
int32_t STDCALL ev_setParam(OldInst *h, int32_t which, int32_t value);
void STDCALL eo_registerCallback(OldInst *h, void *callback, void *data);
void STDCALL eo_synchronizeSynth(OldInst *h);
int STDCALL eo_speaking(OldInst *h);
int STDCALL eo_getAvailableLanguages(uint32_t *out, int *count);
int STDCALL vc_copyVoice(OldInst *h, int32_t from, int32_t to);
int STDCALL vc_getVoiceParam(OldInst *h, int32_t voice, int32_t which);
int STDCALL vc_setVoiceParam(OldInst *h, int32_t voice, int32_t which,
                             int32_t value);
void evvRunStaticInitialisers(void);
void evv_port_start(void);
void evv_port_finish(void);

static void debug_log(const char *message)
{
    if (!debugEnabled)
        return;
    fprintf(debugFile ? debugFile : stderr, "OpenEVV: %s\n", message);
    fflush(debugFile ? debugFile : stderr);
}

static char *copy_string(const char *value)
{
    char *copy;

    if (!value || strcmp(value, "NULL") == 0)
        return NULL;
    copy = malloc(strlen(value) + 1);
    if (copy)
        strcpy(copy, value);
    return copy;
}

static int parse_number(const char *value, int minimum, int maximum, int *out)
{
    char *end;
    long number;

    errno = 0;
    number = strtol(value, &end, 10);
    if (errno || end == value || *end || number < minimum || number > maximum)
        return -1;
    *out = (int)number;
    return 0;
}

static const LanguageInfo *language_info(uint32_t id)
{
    size_t i;

    for (i = 0; i < sizeof(knownLanguages) / sizeof(knownLanguages[0]); i++)
        if (knownLanguages[i].id == id)
            return &knownLanguages[i];
    return NULL;
}

static int language_matches(const LanguageInfo *info, const char *requested)
{
    size_t baseLength;

    if (!requested || !*requested || strcmp(requested, "NULL") == 0)
        return 0;
    if (!strcasecmp(requested, info->tag)
        || !strcasecmp(requested, info->locale))
        return 1;
    baseLength = strcspn(info->locale, "-");
    return strlen(requested) == baseLength
        && !strncasecmp(requested, info->locale, baseLength);
}

static int language_available(uint32_t id)
{
    int i;

    for (i = 0; i < languageCount; i++)
        if (availableLanguages[i] == id)
            return 1;
    return 0;
}

static uint32_t requested_language(void)
{
    int i;

    if (settings.synthesisVoice) {
        for (i = 0; i < languageCount; i++) {
            const LanguageInfo *info = language_info(availableLanguages[i]);
            size_t tagLength;

            if (!info)
                continue;
            tagLength = strlen(info->tag);
            if (!strncasecmp(settings.synthesisVoice, info->tag, tagLength)
                && settings.synthesisVoice[tagLength] == '-')
                return info->id;
        }
    }
    if (settings.language) {
        for (i = 0; i < languageCount; i++) {
            const LanguageInfo *info = language_info(availableLanguages[i]);

            if (info && language_matches(info, settings.language))
                return info->id;
        }
    }
    return currentLanguage ? currentLanguage : availableLanguages[0];
}

static int requested_voice(void)
{
    int i;

    if (settings.synthesisVoice) {
        const char *suffix = strchr(settings.synthesisVoice, '-');

        if (suffix) {
            suffix++;
            for (i = 0; i < VOICES_PER_LANGUAGE; i++)
                if (!strcasecmp(suffix, voiceNames[i]))
                    return i + 1;
        }
        if (!strncasecmp(settings.synthesisVoice, "voice", 5)
            && parse_number(settings.synthesisVoice + 5, 1, 8, &i) == 0)
            return i;
    }
    switch (settings.voiceType) {
    case SPD_MALE2: return 4;
    case SPD_MALE3: return 5;
    case SPD_FEMALE1: return 2;
    case SPD_FEMALE2: return 6;
    case SPD_FEMALE3: return 7;
    case SPD_CHILD_MALE:
    case SPD_CHILD_FEMALE: return 3;
    case SPD_MALE1:
    default: return 1;
    }
}

static int relative_value(int requested, int baseline, int maximum)
{
    if (requested < 0)
        return (requested + 100) * baseline / 100;
    return baseline + requested * (maximum - baseline) / 100;
}

static enum ECICallbackReturn STDCALL on_message(OldInst *h,
                                                  enum ECIMessage message,
                                                  long parameter, void *data)
{
    (void)h;
    (void)data;

    if (stopRequested || (pauseRequested && pauseIndexReached))
        return eciDataAbort;
    if (message == eciWaveformBuffer) {
        const uint16_t endianProbe = 1;
        AudioTrack track = {
            .bits = 16,
            .num_channels = 1,
            .sample_rate = outputRate,
            .num_samples = (int)parameter,
            .samples = audioFrame,
        };

        module_tts_output_server(&track,
            *(const unsigned char *)&endianProbe
                ? SPD_AUDIO_LE : SPD_AUDIO_BE);
    } else if (message == eciIndexReply && parameter > 0
               && (size_t)parameter <= markCount) {
        const char *name = markNames[parameter - 1];

        if (!name) {
            module_report_icon("capital");
        } else {
            module_report_index_mark(name);
        }
        if (name && pauseRequested && !strncmp(name, "__spd_", 6)) {
            pauseIndexReached = 1;
            return eciDataAbort;
        }
    }
    return eciDataProcessed;
}

static int open_engine(uint32_t language)
{
    if (engine) {
        es_delete(engine);
        engine = NULL;
    }
    engine = eo_newEx((int32_t)language);
    if (!engine)
        return -1;
    /* The code set is asked for on the instance rather than in eciNewEx,
     * which answers no instance for it. */
    if (language_info(language)
        && language_info(language)->wantsUtf8 == TEXT_UTF16
        && ev_setParam(engine, PARAM_LANGUAGE,
                       (int32_t)(language | UNICODE_CODE_SET)) < 0) {
        es_delete(engine);
        engine = NULL;
        return -1;
    }
    eo_registerCallback(engine, (void *)on_message, NULL);
    if (!ev_setOutputBuffer(engine, FRAME_SAMPLES, audioFrame)
        || (widebandEnabled
            && (ev_setParam(engine, PARAM_SAMPLE_RATE, outputRate) < 0
                || ev_setParam(engine, PARAM_WIDEBAND, 1) < 0))) {
        es_delete(engine);
        engine = NULL;
        return -1;
    }
    currentLanguage = language;
    return 0;
}

static int configure_engine(void)
{
    uint32_t language = requested_language();
    int voice = requested_voice();
    int baseline;

    if (!language_available(language))
        language = availableLanguages[0];
    if ((!engine || language != currentLanguage) && open_engine(language) != 0)
        return -1;
    if (!vc_copyVoice(engine, voice, 0))
        return -1;

    baseline = vc_getVoiceParam(engine, 0, VOICE_SPEED);
    if (!vc_setVoiceParam(engine, 0, VOICE_SPEED,
                          relative_value(settings.rate, baseline, 140)))
        return -1;
    baseline = vc_getVoiceParam(engine, 0, VOICE_PITCH);
    if (!vc_setVoiceParam(engine, 0, VOICE_PITCH,
                          relative_value(settings.pitch, baseline, 100)))
        return -1;
    baseline = vc_getVoiceParam(engine, 0, VOICE_FLUCTUATION);
    if (!vc_setVoiceParam(engine, 0, VOICE_FLUCTUATION,
                          relative_value(settings.pitchRange, baseline, 100)))
        return -1;
    baseline = vc_getVoiceParam(engine, 0, VOICE_VOLUME);
    if (!vc_setVoiceParam(engine, 0, VOICE_VOLUME,
                          relative_value(settings.volume, baseline, 100)))
        return -1;
    return 0;
}

static void clear_marks(void)
{
    size_t i;

    for (i = 0; i < markCount; i++)
        free(markNames[i]);
    free(markNames);
    markNames = NULL;
    markCount = 0;
}

static int add_mark(const char *name, size_t length)
{
    char **newNames;
    char *copy;

    copy = malloc(length + 1);
    if (!copy)
        return -1;
    memcpy(copy, name, length);
    copy[length] = 0;
    newNames = realloc(markNames, (markCount + 1) * sizeof(*markNames));
    if (!newNames) {
        free(copy);
        return -1;
    }
    markNames = newNames;
    markNames[markCount++] = copy;
    return et_insertIndex(engine, (int32_t)markCount) ? 0 : -1;
}

static int add_icon_mark(void)
{
    char **newNames = realloc(markNames,
                              (markCount + 1) * sizeof(*markNames));

    if (!newNames)
        return -1;
    markNames = newNames;
    markNames[markCount++] = NULL;
    return et_insertIndex(engine, (int32_t)markCount) ? 0 : -1;
}

static int buffer_reserve(TextBuffer *buffer, size_t extra)
{
    size_t needed = buffer->length + extra + 1;
    size_t capacity;
    char *data;

    if (needed <= buffer->capacity)
        return 0;
    capacity = buffer->capacity ? buffer->capacity : 128;
    while (capacity < needed)
        capacity *= 2;
    data = realloc(buffer->data, capacity);
    if (!data)
        return -1;
    buffer->data = data;
    buffer->capacity = capacity;
    return 0;
}

static int buffer_append(TextBuffer *buffer, const char *text, size_t length)
{
    if (buffer_reserve(buffer, length) != 0)
        return -1;
    memcpy(buffer->data + buffer->length, text, length);
    buffer->length += length;
    buffer->data[buffer->length] = 0;
    return 0;
}

/* IBM's eight Western languages read the Windows Western set, which is
 * Latin-1 with twenty-seven characters where Latin-1 keeps its second row of
 * control codes, and the engine reads those bytes as what Windows means by
 * them: a dash as a hyphen, curly quotes as straight ones, the euro as a
 * word, an ellipsis as nothing. Taken as Latin-1 they had no byte, became
 * question marks, and were read out as "question mark". */
static const uint16_t western_high[32] = {
    0x20ac, 0,      0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
    0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017d, 0,
    0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
    0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0,      0x017e, 0x0178,
};

static int western_byte(uint32_t codepoint)
{
    int i;

    if (codepoint < 0x80 || (codepoint >= 0xa0 && codepoint <= 0xff))
        return (int)codepoint;
    for (i = 0; i < 32; i++)
        if (western_high[i] != 0 && western_high[i] == codepoint)
            return 0x80 + i;
    return -1;
}

/* SSIP text is UTF-8, so convert it before handing it to the engine. Unknown
 * or malformed characters become question marks, matching the established
 * IBM Speech Dispatcher module's conversion fallback. */
static char *utf8_to_western(const char *text)
{
    TextBuffer converted = { 0 };
    const unsigned char *at = (const unsigned char *)text;

    while (*at) {
        uint32_t codepoint;
        size_t length;

        if (*at < 0x80) {
            codepoint = *at;
            length = 1;
        } else if ((*at & 0xe0) == 0xc0 && (at[1] & 0xc0) == 0x80) {
            codepoint = ((uint32_t)(at[0] & 0x1f) << 6)
                      | (uint32_t)(at[1] & 0x3f);
            length = codepoint >= 0x80 ? 2 : 1;
        } else if ((*at & 0xf0) == 0xe0 && (at[1] & 0xc0) == 0x80
                   && (at[2] & 0xc0) == 0x80) {
            codepoint = ((uint32_t)(at[0] & 0x0f) << 12)
                      | ((uint32_t)(at[1] & 0x3f) << 6)
                      | (uint32_t)(at[2] & 0x3f);
            length = codepoint >= 0x800 ? 3 : 1;
        } else if ((*at & 0xf8) == 0xf0 && (at[1] & 0xc0) == 0x80
                   && (at[2] & 0xc0) == 0x80
                   && (at[3] & 0xc0) == 0x80) {
            codepoint = 0x100;
            length = 4;
        } else {
            codepoint = 0x100;
            length = 1;
        }
        /* These are punctuation, not language characters. Preserve their
         * ordinary typographic meaning in contractions and quotations rather
         * than turning them into a spoken question mark. */
        if (codepoint == 0x2018 || codepoint == 0x2019)
            codepoint = '\'';
        {
            int byte = western_byte(codepoint);
            char output = byte >= 0 ? (char)byte : '?';

            if (buffer_append(&converted, &output, 1) != 0) {
                free(converted.data);
                return NULL;
            }
        }
        at += length;
    }
    if (!converted.data)
        return copy_string("");
    return converted.data;
}

static int western_uppercase(unsigned char value)
{
    return (value >= 'A' && value <= 'Z')
        || value == 0x8a || value == 0x8c || value == 0x8e || value == 0x9f
        || (value >= 0xc0 && value <= 0xd6)
        || (value >= 0xd8 && value <= 0xde);
}

static int western_word_character(unsigned char value)
{
    return (value >= '0' && value <= '9')
        || (value >= 'A' && value <= 'Z')
        || (value >= 'a' && value <= 'z')
        || value == 0x83 || value == 0x8a || value == 0x8c || value == 0x8e
        || value == 0x9a || value == 0x9c || value == 0x9e || value == 0x9f
        || value == 0xaa || value == 0xb5 || value == 0xba
        || (value >= 0xc0 && value <= 0xd6)
        || (value >= 0xd8 && value <= 0xf6)
        || (value >= 0xf8);
}

/* The ellipsis is left out, as the full stop is: it is the pause that
 * punctuation mode none keeps for prosody. */
static int western_symbol(unsigned char value)
{
    return (value >= '!' && value <= '/')
        || (value >= ':' && value <= '@')
        || (value >= '[' && value <= '`')
        || (value >= '{' && value <= '~')
        || value == 0x80 || value == 0x82 || value == 0x84
        || (value >= 0x86 && value <= 0x89) || value == 0x8b
        || (value >= 0x91 && value <= 0x99) || value == 0x9b
        || (value >= 0xa1 && value <= 0xa9)
        || (value >= 0xab && value <= 0xb4)
        || (value >= 0xb6 && value <= 0xb9)
        || (value >= 0xbb && value <= 0xbf)
        || value == 0xd7 || value == 0xf7;
}

/* With server-side symbol preprocessing, Speech Dispatcher inserts the
 * localized name but retains some punctuation for prosody, then asks the
 * module for punctuation mode none. OpenEVV ordinarily voices many of those
 * retained symbols, so discard non-prosodic symbols without damaging sentence
 * pauses or apostrophes inside words. */
/* Both walks below judge one byte at a time, which is a character only where
 * the text is a language's own single-byte code set. Where the engine
 * converts the text itself the text is still UTF-8 here, and every byte over
 * 0x7f belongs to a character rather than being one -- and the two ranges
 * collide exactly: a lead byte of 0xc0 to 0xdf reads as a capital and a
 * continuation byte of 0x80 to 0xbf reads as a symbol. So a lowercase
 * Polish z with a dot would be announced as a capital and have its second
 * byte replaced by a space. Above 0x7f the answer in UTF-8 is that this byte
 * is not a character to judge. */
static int byte_is_a_character(unsigned char value, int utf8)
{
    return !utf8 || value < 0x80;
}

/* What Speech Dispatcher's symbol tables keep in the text for the
 * synthesiser: the hyphen and the two dashes, which the engine pauses at as
 * at a comma between words and reads as a range or a minus between numbers;
 * and a currency sign, which the tables leave for the synthesiser to read
 * below the level where they would name it themselves, and which the engine
 * reads as money beside a number and by its name anywhere else, so that the
 * $ of a shell prompt is heard. The guillemets are kept by the tables too and
 * are not here: they are kept for the pause alone, and German names them
 * whatever they touch. */
static int dash(unsigned char value)
{
    return value == '-' || value == 0x96 || value == 0x97;
}

static int currency(unsigned char value)
{
    return value == '$' || value == 0x80 || value == 0x83 || value == 0xa2
        || value == 0xa3 || value == 0xa4 || value == 0xa5;
}

static int opening_bracket(unsigned char value)
{
    return value == '(' || value == '[' || value == '{' || value == '<';
}

static int closing_bracket(unsigned char value)
{
    return value == ')' || value == ']' || value == '}' || value == '>';
}

/* Whether a bracket goes to the engine, which pauses at one as at a comma.
 * Only one that encloses something as an aside does. Not one with a space
 * on the side towards what it encloses: German, Spanish, Italian and Polish
 * name a bracket standing on its own. Not one with a letter or a digit on
 * the side away from it: Speech Dispatcher writes a symbol's name with the
 * symbol after it where the listener asked for punctuation, as in left
 * paren(, and German, Polish and Spanish spell the name a letter at a time
 * when the bracket joins it to the next word. And an angle bracket only as
 * one of a pair, since a lone > is greater than in every language, and the
 * engine reads a pair as round brackets. */
static int glued(unsigned char value, int utf8)
{
    return value >= 0x80 ? utf8 || western_word_character(value)
                         : western_word_character(value);
}

static int bracket_kept(const unsigned char *text, const unsigned char *at,
                        int utf8)
{
    unsigned char value = *at;
    const unsigned char *scan;
    int depth = 0;

    if (opening_bracket(value)) {
        if (at[1] == 0 || at[1] == ' '
            || (at > text && glued(at[-1], utf8)))
            return 0;
        if (value != '<')
            return 1;
        for (scan = at + 1; *scan; scan++) {
            if (*scan == '<')
                depth++;
            else if (*scan == '>' && depth-- == 0)
                return scan[-1] != ' ';
        }
        return 0;
    }
    if (at == text || at[-1] == ' ' || glued(at[1], utf8))
        return 0;
    if (value != '>')
        return 1;
    for (scan = at; scan > text; scan--) {
        if (scan[-1] == '>')
            depth++;
        else if (scan[-1] == '<' && depth-- == 0)
            return scan[0] != ' ';
    }
    return 0;
}

static void suppress_spoken_punctuation(char *text, int utf8)
{
    unsigned char *at = (unsigned char *)text;
    int changed;

    while (*at) {
        unsigned char value = *at;

        if (!byte_is_a_character(value, utf8)) {
            at++;
            continue;
        }
        if (value == '\'' && at > (unsigned char *)text
            && western_word_character(at[-1])
            && western_word_character(at[1])) {
            at++;
            continue;
        }
        if (dash(value) || currency(value) || opening_bracket(value)
            || closing_bracket(value)) {
            at++;
            continue;
        }
        if (value != ',' && value != '.' && value != ';' && value != ':'
            && value != '?' && value != '!' && western_symbol(value))
            *at = ' ';
        at++;
    }

    /* The brackets last, against the text the rest has left, and until
       nothing more goes: taking one away can leave the one beside it
       standing on its own. */
    do {
        changed = 0;
        for (at = (unsigned char *)text; *at; at++) {
            if ((opening_bracket(*at) || closing_bracket(*at))
                && !bracket_kept((unsigned char *)text, at, utf8)) {
                *at = ' ';
                changed = 1;
            }
        }
    } while (changed);
}

/* Whether the engine converts this language's text itself, in which case the
 * text has to reach it as the UTF-8 it arrived as. */
static int engine_converts_text(void)
{
    const LanguageInfo *info = language_info(currentLanguage);

    return info && info->wantsUtf8;
}

/* The text as the engine in force wants it. A caller of this owns what comes
 * back either way, so the pass-through is a copy rather than the argument. */
static char *text_for_engine(const char *text)
{
    if (engine_converts_text()) {
        size_t bytes = strlen(text) + 1;
        char *copy = malloc(bytes);

        if (copy)
            memcpy(copy, text, bytes);
        return copy;
    }
    return utf8_to_western(text);
}

/* Hand the engine a run of text. One opened in the UTF-16 code set is
 * handed it as UTF-16, made here from the UTF-8 everything else in this
 * module works in; an ill-formed byte becomes U+FFFD. */
static int add_engine_text(const char *text)
{
    const LanguageInfo *info = language_info(currentLanguage);
    const unsigned char *at = (const unsigned char *)text;
    uint16_t *wide;
    size_t n = 0;
    int ok;

    if (!info || info->wantsUtf8 != TEXT_UTF16)
        return et_addText(engine, text);
    wide = malloc((strlen(text) + 1) * 2 * sizeof *wide);
    if (!wide)
        return 0;
    while (*at) {
        uint32_t c = *at, need = 0, min = 0;

        if (c < 0x80) {
            at++;
        } else {
            if ((c & 0xe0) == 0xc0)
                c &= 0x1f, need = 1, min = 0x80;
            else if ((c & 0xf0) == 0xe0)
                c &= 0x0f, need = 2, min = 0x800;
            else if ((c & 0xf8) == 0xf0)
                c &= 0x07, need = 3, min = 0x10000;
            else
                need = 0, c = 0xfffd;
            at++;
            while (need && (*at & 0xc0) == 0x80) {
                c = (c << 6) | (*at++ & 0x3f);
                need--;
            }
            if (need || (min && c < min) || c > 0x10ffff
                || (c >= 0xd800 && c < 0xe000))
                c = 0xfffd;
        }
        if (c >= 0x10000) {
            c -= 0x10000;
            wide[n++] = (uint16_t)(0xd800 | (c >> 10));
            wide[n++] = (uint16_t)(0xdc00 | (c & 0x3ff));
        } else {
            wide[n++] = (uint16_t)c;
        }
    }
    wide[n] = 0;
    ok = et_addText(engine, (const char *)wide);
    free(wide);
    return ok;
}

static int add_text_with_capitals(const char *text, int suppressPunctuation)
{
    int utf8 = engine_converts_text();
    char *converted = text_for_engine(text);
    char *segment;
    char *at;
    int result = 0;

    if (!converted)
        return -1;
    if (suppressPunctuation)
        suppress_spoken_punctuation(converted, utf8);
    segment = converted;
    for (at = converted; *at && result == 0; at++) {
        char letter[2];

        if (settings.capitals == SPD_CAP_NONE
            || !byte_is_a_character((unsigned char)*at, utf8)
            || !western_uppercase((unsigned char)*at))
            continue;
        letter[0] = *at;
        letter[1] = 0;
        *at = 0;
        if (*segment && !add_engine_text(segment))
            result = -1;
        if (result == 0 && settings.capitals == SPD_CAP_SPELL
            && !add_engine_text(" capital "))
            result = -1;
        if (result == 0 && settings.capitals == SPD_CAP_ICON)
            result = add_icon_mark();
        *at = letter[0];
        if (result == 0 && !add_engine_text(letter))
            result = -1;
        segment = at + 1;
    }
    if (result == 0 && *segment && !add_engine_text(segment))
        result = -1;
    free(converted);
    return result;
}

static int flush_text(TextBuffer *buffer, int suppressPunctuation)
{
    int result;

    if (!buffer->length)
        return 0;
    result = add_text_with_capitals(buffer->data, suppressPunctuation);
    buffer->length = 0;
    if (buffer->data)
        buffer->data[0] = 0;
    return result;
}

static int append_entity(TextBuffer *buffer, const char *entity, size_t length)
{
    struct Entity { const char *name; const char *value; };
    static const struct Entity entities[] = {
        { "amp", "&" }, { "lt", "<" }, { "gt", ">" },
        { "quot", "\"" }, { "apos", "'" },
    };
    size_t i;

    for (i = 0; i < sizeof(entities) / sizeof(entities[0]); i++)
        if (strlen(entities[i].name) == length
            && !strncmp(entity, entities[i].name, length))
            return buffer_append(buffer, entities[i].value, 1);
    return buffer_append(buffer, "?", 1);
}

static const char *find_attribute(const char *tag, size_t length,
                                  const char *attribute, size_t *valueLength)
{
    const char *at = tag;
    const char *end = tag + length;
    size_t nameLength = strlen(attribute);

    while (at + nameLength < end) {
        if (at > tag && isspace((unsigned char)at[-1])
            && !strncasecmp(at, attribute, nameLength)
            && (at + nameLength == end
                || at[nameLength] == '='
                || isspace((unsigned char)at[nameLength]))) {
            const char *value = at + nameLength;
            char quote;

            while (value < end && isspace((unsigned char)*value))
                value++;
            if (value >= end || *value != '=') {
                at++;
                continue;
            }
            value++;
            while (value < end && isspace((unsigned char)*value))
                value++;
            if (value >= end || (*value != '\'' && *value != '"')) {
                at++;
                continue;
            }
            quote = *value++;
            at = memchr(value, quote, (size_t)(end - value));
            if (!at)
                return NULL;
            *valueLength = (size_t)(at - value);
            return value;
        }
        at++;
    }
    return NULL;
}

static int tag_matches(const char *tag, size_t length, const char *name)
{
    size_t nameLength = strlen(name);
    char next;

    if (length < nameLength + 2 || tag[0] != '<' || tag[1] == '/')
        return 0;
    if (strncasecmp(tag + 1, name, nameLength))
        return 0;
    next = tag[nameLength + 1];
    return next == '>' || next == '/' || isspace((unsigned char)next);
}

static int contains_tag(const char *text, const char *name)
{
    const char *tag = text;

    while ((tag = strchr(tag, '<')) != NULL) {
        const char *end = strchr(tag, '>');

        if (!end)
            return 0;
        if (tag_matches(tag, (size_t)(end - tag + 1), name))
            return 1;
        tag = end + 1;
    }
    return 0;
}

static int queue_ssml(const char *data, int suppressPunctuation)
{
    TextBuffer text = { 0 };
    const char *at = data;
    int result = 0;

    while (*at && result == 0) {
        if (*at == '<') {
            const char *end = strchr(at, '>');
            size_t length;

            if (!end) {
                result = buffer_append(&text, at, strlen(at));
                break;
            }
            length = (size_t)(end - at + 1);
            if (tag_matches(at, length, "mark")) {
                size_t nameLength;
                const char *name = find_attribute(at, length, "name",
                                                  &nameLength);

                if (name) {
                    result = flush_text(&text, suppressPunctuation);
                    if (result == 0)
                        result = add_mark(name, nameLength);
                }
            } else if (tag_matches(at, length, "break")) {
                result = buffer_append(&text, ". ", 2);
            }
            at = end + 1;
        } else if (*at == '&') {
            const char *end = strchr(at + 1, ';');

            if (end) {
                result = append_entity(&text, at + 1,
                                       (size_t)(end - at - 1));
                at = end + 1;
            } else {
                result = buffer_append(&text, at++, 1);
            }
        } else {
            const char *end = strpbrk(at, "<&");
            size_t length = end ? (size_t)(end - at) : strlen(at);

            result = buffer_append(&text, at, length);
            at += length;
        }
    }
    if (result == 0)
        result = flush_text(&text, suppressPunctuation);
    free(text.data);
    return result;
}

static char *key_text(const char *data)
{
    TextBuffer text = { 0 };
    const char *at = data;

    if (!strcmp(data, " "))
        return copy_string("space");
    if (!strncasecmp(at, "KP_", 3)) {
        if (buffer_append(&text, "keypad ", 7) != 0)
            goto failed;
        at += 3;
    }
    while (*at) {
        char value = *at++;

        if (value == '_' || value == '-')
            value = ' ';
        if (buffer_append(&text, &value, 1) != 0)
            goto failed;
    }
    return text.data;

failed:
    free(text.data);
    return NULL;
}

static int queue_message(const char *data, SPDMessageType messageType)
{
    char *prepared = NULL;
    const char *message = data;
    int textMode = TEXT_MODE_DEFAULT;
    int suppressPunctuation;
    int result;

    if (messageType == SPD_MSGTYPE_SOUND_ICON) {
        pendingIcon = copy_string(data);
        prepared = key_text(data);
        message = prepared;
    } else if (messageType == SPD_MSGTYPE_KEY) {
        prepared = key_text(data);
        message = prepared;
    } else if (messageType == SPD_MSGTYPE_CHAR) {
        if (!strcmp(data, " ")) {
            prepared = copy_string("space");
            message = prepared;
        } else {
            textMode = TEXT_MODE_ALL_SPELL;
        }
    }
    if (settings.spelling == SPD_SPELL_ON)
        textMode = messageType == SPD_MSGTYPE_TEXT
                 ? TEXT_MODE_ALPHA_SPELL : TEXT_MODE_ALL_SPELL;
    suppressPunctuation = messageType == SPD_MSGTYPE_TEXT
                       && settings.punctuation == SPD_PUNCT_NONE;
    if (!message || (messageType == SPD_MSGTYPE_SOUND_ICON && !pendingIcon)
        || ev_setParam(engine, PARAM_TEXT_MODE, textMode) < 0) {
        free(prepared);
        return -1;
    }

    if (contains_tag(message, "speak")
        || contains_tag(message, "mark")
        || contains_tag(message, "break"))
        result = queue_ssml(message, suppressPunctuation);
    else
        result = add_text_with_capitals(message, suppressPunctuation);
    free(prepared);
    return result;
}

static int allocate_voice_list(void)
{
    size_t total = (size_t)languageCount * VOICES_PER_LANGUAGE;
    size_t at = 0;
    int languageIndex;

    speechdVoices = calloc(total + 1, sizeof(*speechdVoices));
    if (!speechdVoices)
        return -1;
    for (languageIndex = 0; languageIndex < languageCount; languageIndex++) {
        const LanguageInfo *info = language_info(availableLanguages[languageIndex]);
        int voice;

        if (!info)
            continue;
        for (voice = 0; voice < VOICES_PER_LANGUAGE; voice++) {
            size_t nameLength = strlen(info->tag) + strlen(voiceNames[voice]) + 2;
            SPDVoice *entry = calloc(1, sizeof(*entry));

            if (!entry)
                return -1;
            entry->name = malloc(nameLength);
            entry->language = copy_string(info->locale);
            entry->variant = copy_string(voiceNames[voice]);
            if (!entry->name || !entry->language || !entry->variant) {
                free(entry->name);
                free(entry->language);
                free(entry->variant);
                free(entry);
                return -1;
            }
            snprintf(entry->name, nameLength, "%s-%s", info->tag,
                     voiceNames[voice]);
            speechdVoices[at++] = entry;
        }
    }
    speechdVoices[at] = NULL;
    return 0;
}

static void free_voice_list(void)
{
    size_t i;

    if (!speechdVoices)
        return;
    for (i = 0; speechdVoices[i]; i++) {
        free(speechdVoices[i]->name);
        free(speechdVoices[i]->language);
        free(speechdVoices[i]->variant);
        free(speechdVoices[i]);
    }
    free(speechdVoices);
    speechdVoices = NULL;
}

int module_config(const char *configFile)
{
    FILE *file;
    char line[512];

    if (!configFile || !*configFile)
        return 0;
    file = fopen(configFile, "r");
    if (!file)
        return -1;
    while (fgets(line, sizeof(line), file)) {
        char *at = line;
        char *value;

        while (isspace((unsigned char)*at))
            at++;
        if (!*at || *at == '#')
            continue;
        value = at + strcspn(at, " \t\r\n");
        if (*value)
            *value++ = 0;
        while (isspace((unsigned char)*value))
            value++;
        value[strcspn(value, "\r\n")] = 0;
        if (!strcasecmp(at, "Debug")) {
            int enabled;

            if (parse_number(value, 0, 1, &enabled) != 0) {
                fclose(file);
                return -1;
            }
            debugEnabled = enabled;
        } else if (!strcasecmp(at, "Wideband")) {
            int enabled;

            if (parse_number(value, 0, 1, &enabled) != 0) {
                fclose(file);
                return -1;
            }
            widebandEnabled = enabled;
            outputRate = enabled ? 22050 : 11025;
        } else if (!strcasecmp(at, "BuiltInDictionary")) {
            /* It once turned the dictionary US English carries off, which a
               reader can no longer do. Refusing the line would leave the
               module with no voice over a setting that is gone, so it is
               read and ignored, whatever it says. */
            fprintf(stderr, "OpenEVV: BuiltInDictionary is no longer a "
                    "setting; the line is ignored\n");
        } else {
            fclose(file);
            return -1;
        }
    }
    fclose(file);
    return 0;
}

int module_init(char **statusInfo)
{
    languageCount = MAX_LANGUAGES;
    module_audio_set_server();
    evv_port_start();
    engineStarted = 1;
    evvRunStaticInitialisers();
    if (eo_getAvailableLanguages(availableLanguages, &languageCount)
        || languageCount < 1) {
        *statusInfo = copy_string("OpenEVV has no built language modules");
        return -1;
    }
    if (allocate_voice_list() != 0
        || open_engine(availableLanguages[0]) != 0) {
        *statusInfo = copy_string("OpenEVV could not initialize its engine");
        return -1;
    }
    *statusInfo = copy_string("OpenEVV initialized");
    debug_log("initialized");
    return 0;
}

SPDVoice **module_list_voices(void)
{
    return speechdVoices;
}

void module_speak_sync(const char *data, size_t bytes,
                       SPDMessageType messageType)
{
    char *message;

    stopRequested = 0;
    pauseRequested = 0;
    pauseIndexReached = 0;
    clear_marks();
    free(pendingIcon);
    pendingIcon = NULL;
    if (bytes == SIZE_MAX || !(message = malloc(bytes + 1))) {
        module_speak_error();
        return;
    }
    memcpy(message, data, bytes);
    message[bytes] = 0;
    if (configure_engine() != 0 || queue_message(message, messageType) != 0) {
        free(message);
        module_speak_error();
        return;
    }
    free(message);
    module_speak_ok();
    module_report_event_begin();
    if (pendingIcon)
        module_report_icon(pendingIcon);
    if (!et_synthesize(engine)) {
        module_report_event_stop();
        return;
    }
    while (eo_speaking(engine)) {
        struct timespec delay = { .tv_sec = 0, .tv_nsec = 1000000L };

        module_process(STDIN_FILENO, 0);
        nanosleep(&delay, NULL);
    }
    eo_synchronizeSynth(engine);
    if (pauseRequested)
        module_report_event_pause();
    else if (stopRequested)
        module_report_event_stop();
    else
        module_report_event_end();
}

int module_stop(void)
{
    stopRequested = 1;
    return 0;
}

size_t module_pause(void)
{
    pauseRequested = 1;
    return 0;
}

int module_close(void)
{
    if (engine) {
        es_delete(engine);
        engine = NULL;
    }
    clear_marks();
    free(pendingIcon);
    pendingIcon = NULL;
    free_voice_list();
    free(settings.language);
    settings.language = NULL;
    free(settings.synthesisVoice);
    settings.synthesisVoice = NULL;
    if (debugFile) {
        fclose(debugFile);
        debugFile = NULL;
    }
    if (engineStarted) {
        evv_port_finish();
        engineStarted = 0;
    }
    return 0;
}

int module_set(const char *variable, const char *value)
{
    int parsed;

    if (!strcmp(variable, "rate"))
        return parse_number(value, -100, 100, &settings.rate);
    if (!strcmp(variable, "pitch"))
        return parse_number(value, -100, 100, &settings.pitch);
    if (!strcmp(variable, "pitch_range"))
        return parse_number(value, -100, 100, &settings.pitchRange);
    if (!strcmp(variable, "volume"))
        return parse_number(value, -100, 100, &settings.volume);
    if (!strcmp(variable, "punctuation_mode")) {
        if (!strcmp(value, "all")) settings.punctuation = SPD_PUNCT_ALL;
        else if (!strcmp(value, "none")) settings.punctuation = SPD_PUNCT_NONE;
        else if (!strcmp(value, "some")) settings.punctuation = SPD_PUNCT_SOME;
        else if (!strcmp(value, "most")) settings.punctuation = SPD_PUNCT_MOST;
        else return -1;
        return 0;
    }
    if (!strcmp(variable, "spelling_mode")) {
        if (!strcmp(value, "on")) settings.spelling = SPD_SPELL_ON;
        else if (!strcmp(value, "off")) settings.spelling = SPD_SPELL_OFF;
        else return -1;
        return 0;
    }
    if (!strcmp(variable, "cap_let_recogn")) {
        if (!strcmp(value, "none")) settings.capitals = SPD_CAP_NONE;
        else if (!strcmp(value, "spell")) settings.capitals = SPD_CAP_SPELL;
        else if (!strcmp(value, "icon")) settings.capitals = SPD_CAP_ICON;
        else return -1;
        return 0;
    }
    if (!strcmp(variable, "voice")) {
        static const char *const names[] = {
            "male1", "male2", "male3", "female1", "female2", "female3",
            "child_male", "child_female"
        };

        for (parsed = 0; parsed < 8; parsed++)
            if (!strcmp(value, names[parsed])) {
                settings.voiceType = (SPDVoiceType)(parsed + 1);
                return 0;
            }
        return -1;
    }
    if (!strcmp(variable, "language")) {
        char *copy = copy_string(value);

        if (strcmp(value, "NULL") && !copy)
            return -1;
        free(settings.language);
        settings.language = copy;
        return 0;
    }
    if (!strcmp(variable, "synthesis_voice")) {
        char *copy = copy_string(value);

        if (strcmp(value, "NULL") && !copy)
            return -1;
        free(settings.synthesisVoice);
        settings.synthesisVoice = copy;
        return 0;
    }
    return -1;
}

int module_audio_set(const char *variable, const char *value)
{
    return !strcmp(variable, "audio_output_method")
        && !strcmp(value, "server") ? 0 : -1;
}

int module_audio_init(char **statusInfo)
{
    (void)statusInfo;
    return 0;
}

int module_loglevel_set(const char *variable, const char *value)
{
    if (strcmp(variable, "log_level"))
        return -1;
    return parse_number(value, 0, 5, &logLevel);
}

int module_debug(int enable, const char *filename)
{
    FILE *file = NULL;

    if (enable) {
        if (!filename)
            return -1;
        file = fopen(filename, "w");
        if (!file)
            return -1;
    }
    if (debugFile)
        fclose(debugFile);
    debugFile = file;
    debugEnabled = enable;
    return 0;
}

int module_loop(void)
{
    return module_process(STDIN_FILENO, 1);
}
