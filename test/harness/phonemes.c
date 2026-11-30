/* What the language decided a word was made of, as phonemes.
 *
 * `eciGeneratePhonemes' asks the engine to say what it would say, in the
 * engine's own alphabet, instead of saying it. That is a sharper thing to
 * check than the audio: a wrong letter-to-sound answer names itself here,
 * where in a wave file it is a different hash over forty thousand samples.
 *
 * This is our side. `reference/phontry.c' is the same driver against IBM's
 * own objects and prints the same shape, so the two outputs are held
 * against each other line for line by test/harness/phonemes.sh.
 *
 * The text comes from a file, one case to a line, rather than from the
 * command line: an argument handed to a Windows binary under Wine is
 * recoded on the way in, and a case with an accented letter in it then
 * reaches the two engines as different bytes and looks like a difference
 * that is not one.
 *
 * usage: phonemes <cases.txt>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <eci.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

/* What the engine is still holding. An instance is made and deleted for every
   word here, so anything an instance keeps shows up as a group whose count
   climbs line after line -- which is how the task handle that was never given
   back was found, and with it the reason this got slower the longer it ran.
   EVV_ARENA_REPORT says after how many words to say so. */
void evv_arena_outstanding(const char *when);

/* Room for what one case comes to, and for one line of it. */
#define PHON_ROOM 8192
#define LINE_ROOM 4096

static char phon[PHON_ROOM];
static char said[PHON_ROOM * 4];

static int ECICALL on_message(ECIHand h, ECIMessage msg, int param, void *data)
{
    (void)h;
    (void)data;
    if (msg == eciPhonemeBuffer)
        strncat(said, phon, (size_t)param);
    return eciDataProcessed;
}

int main(int argc, char **argv)
{
    unsigned int langs[32];
    int          n = 0;
    ECIHand      h;
    FILE        *f;
    char         line[LINE_ROOM];

    if (argc != 2) {
        fprintf(stderr, "usage: phonemes <cases.txt>\n");
        return 2;
    }
#ifdef _WIN32
    /* A Windows build would end each line with a carriage return, and
       test/words.sh holds the answers against baselines written without. */
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    f = fopen(argv[1], "rb");
    if (f == 0) {
        fprintf(stderr, "phonemes: cannot read %s\n", argv[1]);
        return 1;
    }

    if (eciGetAvailableLanguages(0, &n) || n < 1) {
        fprintf(stderr, "phonemes: no language in this build\n");
        return 1;
    }
    if (n > 32)
        n = 32;
    eciGetAvailableLanguages(langs, &n);

    /* The abbreviation dictionary and phrase prediction, off here and on in
       IBM's engine, and the shortened pause and the dictionary US English
       carries, which IBM's never had.
       test/harness/phonemes.sh sets this when it holds these answers to
       IBM's; test/words.sh does not, since what it records is this engine as
       it ships. */
    if (getenv("EVV_IBM_DEFAULTS") != 0) {
        eciSetDefaultParam(eciDictionary, 0);
        eciSetDefaultParam(11, 1);
        eciSetDefaultParam(eciPauseMode, 0);
        eciSetDefaultParam(eciBuiltInDict, 0);
    }

    while (fgets(line, sizeof line, f) != 0) {
        size_t len = strlen(line);

        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        if (len == 0)
            continue;

        /* An instance a case, because the engine's second utterance is not
           its first and this is meant to be compared. */
        h = eciNewEx((int)langs[0]);
        if (h == NULL_ECI_HAND) {
            fprintf(stderr, "phonemes: no instance\n");
            return 1;
        }

        eciRegisterCallback(h, on_message, 0);
        eciSetParam(h, eciWantPhonemeIndices, 1);
        /* EVV_ANNO reads the text as annotations rather than as plain words,
           which is the only way to see what an annotation makes of a word
           without listening to it. The heteronym filter writes annotations,
           so this is how its answers are checked. */
        if (getenv("EVV_ANNO") != 0)
            eciSetParam(h, eciInputType, 1);
        eciSetParam(h, eciSynthMode, 1);
        eciAddText(h, line);

        said[0] = 0;
        memset(phon, 0, sizeof phon);
        eciGeneratePhonemes(h, sizeof phon, phon);
        printf("[%s]\n", said);

        eciDelete(h);

        {
            static long done;
            const char *every = getenv("EVV_ARENA_REPORT");
            long n = every != 0 ? atol(every) : 0;

            done++;
            if (n > 0 && done % n == 0) {
                char label[64];

                sprintf(label, "after %ld words", done);
                evv_arena_outstanding(label);
            }
        }
    }

    fclose(f);
    return 0;
}
