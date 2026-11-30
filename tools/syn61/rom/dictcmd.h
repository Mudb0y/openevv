/* Dictionary commands shared by korprobe.c and rom/kokr/korrom.c's probe.
   DICT_NEW/SET/LOAD/SAVE/LOOKUP/UPDATE/FIRST/NEXT are defined by the includer.
   @N new+set, @D set none, @E set again, @U<word>\t<value|->\t<pos>,
   @L<word>, @W walk, @V<file> save, @O<file> load, @C<codeset>. */
static void put_bytes(const void *p, int n)
{
    const unsigned char *b = p;
    if (!p) { printf("(null)"); return; }
    if (n < 0) n = (int)strlen((const char *)b);
    for (int i = 0; i < n; i++)
        if (b[i] >= 0x20 && b[i] < 0x7f && b[i] != '%') putchar(b[i]);
        else printf("%%%02x", b[i]);
}

static int dict_cmd(int n, char *line, int len)
{
    static void *d = 0;
    static int codeset = 0xa0000;
    char *s = line + 2;
    switch (line[1]) {
    case 'N': d = DICT_NEW(); DICT_SET(d); printf("%d\tN %s\n", n, d ? "ok" : "null"); return 1;
    case 'D': DICT_SET(0); return 1;
    case 'E': DICT_SET(d); return 1;
    case 'C': codeset = (int)strtol(s, 0, 0); return 1;
    case 'X': {
        /* UCS2ToMBCS over a run of code points: @X<first>,<count> */
        static unsigned short w[0x400];
        char *out = (char *)1;
        int first = (int)strtol(s, 0, 0), count = atoi(strchr(s, ',') + 1), k, m = 0, rc;
        for (k = 0; k < count && m < 0x3ff; k++)
            if (first + k) w[m++] = (unsigned short)(first + k);
        w[m] = 0;
        { char *c2 = strchr(strchr(s, ',') + 1, ','); rc = DICT_U2M(w, &out, c2 ? atoi(c2 + 1) : 1); }
        printf("%d\tX %d ", n, rc & 0xff);
        if (out == (char *)1) printf("untouched");
        else if (!out) printf("null");
        else { int e = 2 * m + 1; while (e > 0 && !out[e - 1]) e--; put_bytes(out, e); }
        printf("\n");
        return 1;
    }
    case 'M':
    case 'R': {
        /* from a zeroed buffer: rom2Han reads past the end of its text */
        static char in[0x400];
        char *out = (char *)1;
        int rc;
        memset(in, 0, sizeof in);
        memcpy(in, s, strlen(s) < 0x100 ? strlen(s) : 0x100);
        rc = line[1] == 'M' ? DICT_M2R(in, &out) : DICT_R2M(in, &out);
        printf("%d\t%c %d ", n, line[1], rc & 0xff);
        if (out == (char *)1) printf("untouched");
        else if (out == in) printf("same:"), put_bytes(out, -1);
        else put_bytes(out, -1);
        printf("\n");
        return 1;
    }
    case 'U': {
        char *v = strchr(s, '\t'), *ps = v ? strchr(v + 1, '\t') : 0;
        if (!v) return 1;
        *v++ = 0;
        int pos = 0;
        if (ps) { *ps++ = 0; pos = atoi(ps); }
        int isnull = !strcmp(v, "-");
        int rc = DICT_UPDATE(d, 3, s, (int)strlen(s), isnull ? 0 : v, isnull ? 0 : (int)strlen(v), pos, codeset);
        printf("%d\tU %d\n", n, rc);
        return 1;
    }
    case 'L': {
        void *val = (void *)1; int32_t vl = -7, pos = -7;
        int rc = DICT_LOOKUP(d, 3, s, (int)strlen(s), &val, &vl, &pos, codeset);
        printf("%d\tL %d ", n, rc); if (rc == 0) put_bytes(val, vl); else printf("%s", val == (void *)1 ? "untouched" : val ? "set" : "null"); printf(" %d %d\n", vl, pos);
        return 1;
    }
    case 'W': {
        for (int first = 1, k = 0; k < 100000; first = 0, k++) {
            void *w = 0, *val = 0; int32_t wl = 0, vl = 0, pos = 0;
            int rc = first ? DICT_FIRST(d, 3, &w, &wl, &val, &vl, &pos, codeset)
                           : DICT_NEXT(d, 3, &w, &wl, &val, &vl, &pos, codeset);
            printf("%d\tW %d ", n, rc);
            if (rc) { printf("\n"); break; }
            put_bytes(w, wl); printf(" %d ", wl); put_bytes(val, vl); printf(" %d %d\n", vl, pos);
        }
        return 1;
    }
    case 'V': printf("%d\tV %d\n", n, DICT_SAVE(d, 3, s)); return 1;
    case 'O': printf("%d\tO %d\n", n, DICT_LOAD(d, 3, s)); return 1;
    }
    (void)len;
    return 0;
}
