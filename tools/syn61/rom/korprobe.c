/* Windows 6.1 korrom.dll driven directly, as eci.dll drives it: the oracle
   for rom/kokr. Each line of the input file (EUC-KR) is one addText, and
   every sentence processSentence answers is printed, one per line, as
   `<line number>\t<answer>'.

   The call sequence is the one tapped from eci.dll 6.1:
   getRomObject(2, &obj, 0, dir), setParam(2, 0xa0000), then for each text
   addText(text, len, 1) and processSentence(&out, 0) until it stops
   answering 2.

   It drives chsrom.dll the same way with ROMLANG=0x60000 (or another of
   Mandarin's code sets).

   usage: korprobe <korrom.dll> <input> [annotated]
   build: i686-w64-mingw32-gcc -O1 -o korprobe.exe korprobe.c */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

typedef struct Obj { void **vt; } Obj;
typedef int (__stdcall *GetRom)(int, Obj **, void *, const char *);
typedef int (__attribute__((thiscall)) *AddText)(Obj *, const char *, int, unsigned char);
typedef int (__attribute__((thiscall)) *ProcSent)(Obj *, char **, unsigned char);
typedef int (__attribute__((thiscall)) *SetParam)(Obj *, long, int);

#define TC __attribute__((thiscall))
static Obj *g_o;
#define DICT_NEW() ((void *(TC *)(Obj *))g_o->vt[19])(g_o)
#define DICT_SET(d) ((void (TC *)(Obj *, void *))g_o->vt[21])(g_o, d)
#define DICT_LOAD(d, w, f) ((int (TC *)(Obj *, void *, long, const char *))g_o->vt[22])(g_o, d, w, f)
#define DICT_SAVE(d, w, f) ((int (TC *)(Obj *, void *, long, const char *))g_o->vt[23])(g_o, d, w, f)
#define DICT_LOOKUP(d, w, k, kl, v, vl, p, c) ((int (TC *)(Obj *, void *, long, void *, long, void **, int32_t *, int32_t *, int))g_o->vt[24])(g_o, d, w, k, kl, v, vl, p, c)
#define DICT_UPDATE(d, w, k, kl, v, vl, p, c) ((int (TC *)(Obj *, void *, long, void *, long, void *, long, int, int))g_o->vt[25])(g_o, d, w, k, kl, v, vl, p, c)
#define DICT_FIRST(d, w, k, kl, v, vl, p, c) ((int (TC *)(Obj *, void *, long, void **, int32_t *, void **, int32_t *, int32_t *, int))g_o->vt[26])(g_o, d, w, k, kl, v, vl, p, c)
#define DICT_NEXT(d, w, k, kl, v, vl, p, c) ((int (TC *)(Obj *, void *, long, void **, int32_t *, void **, int32_t *, int32_t *, int))g_o->vt[27])(g_o, d, w, k, kl, v, vl, p, c)
#define DICT_M2R(i, o) ((int (TC *)(Obj *, const char *, char **))g_o->vt[30])(g_o, i, o)
#define DICT_R2M(i, o) ((int (TC *)(Obj *, const char *, char **))g_o->vt[31])(g_o, i, o)
#define DICT_U2M(i, o, f) ((int (TC *)(Obj *, const unsigned short *, char **, int))g_o->vt[8])(g_o, i, o, f)
#include "dictcmd.h"

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: korprobe <korrom.dll> <input> [annotated]\n");
        return 2;
    }
    int annotated = argc > 3 ? atoi(argv[3]) : 0;
    HMODULE h = LoadLibraryA(argv[1]);
    if (!h) { fprintf(stderr, "korprobe: cannot load %s\n", argv[1]); return 2; }
    GetRom get = (GetRom)GetProcAddress(h, "getRomObject");
    if (!get) get = (GetRom)GetProcAddress(h, "_getRomObject@16");
    if (!get) { fprintf(stderr, "korprobe: no getRomObject\n"); return 2; }

    char dir[MAX_PATH];
    GetFullPathNameA(argv[1], sizeof dir, dir, 0);
    char *slash = strrchr(dir, '\\');
    if (slash) slash[1] = 0;

    Obj *o = 0;
    get(2, &o, 0, dir);
    if (!o) { fprintf(stderr, "korprobe: no object\n"); return 2; }
    const char *lg = getenv("ROMLANG");   /* the language, 0xa0000 if unset */
    ((SetParam)o->vt[11])(o, 2, lg ? strtol(lg, 0, 0) : 0xa0000);
    g_o = o;

    FILE *f = fopen(argv[2], "rb");
    if (!f) { fprintf(stderr, "korprobe: cannot read %s\n", argv[2]); return 2; }
    static char line[65536];
    int n = 0, flag = 1;
    while (fgets(line, sizeof line, f)) {
        n++;
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        if (!len)
            continue;
        /* Control lines: @I an index mark, @P<text> a parameter, @F<n>
           addText's flag from here on, @A<n> processSentence's, @S a
           processSentence with no text added. */
        if (line[0] == '@' && strchr("NDECULWVOMRX", line[1])) {
            dict_cmd(n, line, (int)len);
            fflush(stdout);
            continue;
        }
        if (line[0] == '@') {
            if (line[1] == 'I')
                ((int (__attribute__((thiscall)) *)(Obj *))o->vt[4])(o);
            else if (line[1] == 'P')
                ((int (__attribute__((thiscall)) *)(Obj *, const char *, int))o->vt[28])(o, line + 2, (int)len - 2);
            else if (line[1] == 'F')
                flag = atoi(line + 2);
            else if (line[1] == 'A')
                annotated = atoi(line + 2);
            if (line[1] != 'S')
                continue;
        } else
            ((AddText)o->vt[3])(o, line, (int)len, (unsigned char)flag);
        for (int k = 0; k < 1000; k++) {
            char *out = 0;
            int rc = ((ProcSent)o->vt[5])(o, &out, (unsigned char)annotated);
            if (rc != 2)
                break;
            printf("%d\t%s\n", n, out ? out : "");
        }
        fflush(stdout);
    }
    return 0;
}
