/* Standalone tests for the pure-C engine (no CPython dependency).
 *
 * Reads newline-delimited hex vectors produced by tools/gen_vectors.py:
 *   TC_CLEAN <input-hex>  <expected-output-bytes-hex>
 *
 * Every vector is checked through the whole entry. Chunked consistency
 * (feeding the same bytes in every split size 1..17) is checked on a
 * deterministic sample plus every short vector. Exits non-zero on mismatch.
 */
#include "../src/textclean/clean.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t unhex(const char *s, uint8_t *out, size_t max) {
    size_t n = 0;
    while (s[0] && s[1] && n < max) {
        int hi = hexval((unsigned char)s[0]), lo = hexval((unsigned char)s[1]);
        if (hi < 0 || lo < 0) break;
        out[n++] = (uint8_t)((hi << 4) | lo);
        s += 2;
    }
    return n;
}

static int eq(const tc_ctx *c, const uint8_t *expect, size_t ex_n) {
    return c->out.n == ex_n &&
           (ex_n == 0 || memcmp(c->out.p, expect, ex_n) == 0);
}

#define MAXLINE 4200000

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s vectors.txt\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "r");
    if (!f) { perror("fopen"); return 2; }

    char *line = (char *)malloc(MAXLINE);
    uint8_t *in = (uint8_t *)malloc(MAXLINE / 2);
    uint8_t *expect = (uint8_t *)malloc(MAXLINE / 2);
    if (!line || !in || !expect) { fprintf(stderr, "oom\n"); return 2; }

    tc_ctx c;
    tc_ctx_init(&c);

    long lineno = 0, nwhole = 0, nchunk = 0;
    long failures = 0;
    while (fgets(line, MAXLINE, f)) {
        lineno++;
        if (line[0] == '#' || line[0] == '\n') continue;
        /* manual split: "TC_CLEAN <inhex> <exhex>"; either hex may be empty */
        char *sp1 = strchr(line, ' ');
        if (!sp1 || strncmp(line, "TC_CLEAN", sp1 - line) != 0) {
            fprintf(stderr, "malformed line %ld\n", lineno);
            if (++failures > 20) break;
            continue;
        }
        char *inhex = sp1 + 1;
        char *sp2 = strchr(inhex, ' ');
        if (!sp2) {
            fprintf(stderr, "malformed line %ld\n", lineno);
            if (++failures > 20) break;
            continue;
        }
        *sp2 = '\0';
        char *exhex = sp2 + 1;
        exhex[strcspn(exhex, "\r\n")] = '\0';

        size_t in_n = unhex(inhex, in, MAXLINE / 2);
        size_t ex_n = unhex(exhex, expect, MAXLINE / 2);

        /* whole entry (reused context keeps allocated capacity) */
        tc_ctx_reset(&c);
        tc_ctx_feed(&c, in, in_n);
        tc_ctx_finish(&c);
        nwhole++;
        if (!eq(&c, expect, ex_n)) {
            fprintf(stderr, "FAIL[whole line %ld] in=%.80s\n  got ", lineno,
                    inhex);
            for (size_t i = 0; i < c.out.n && i < 200; i++)
                fprintf(stderr, "%02x", c.out.p[i]);
            fprintf(stderr, "\n  exp %.80s\n", exhex);
            if (++failures > 20) break;
            continue;
        }

        /* chunked: deterministic sample (every 137th) or very short input */
        int do_chunk = (in_n <= 12) || (lineno % 137 == 0);
        if (!do_chunk)
            continue;
        size_t maxstep = in_n < 17 ? in_n : 17;
        for (size_t step = 1; step <= maxstep; step++) {
            tc_ctx_reset(&c);
            for (size_t i = 0; i < in_n; i += step) {
                size_t k = in_n - i < step ? in_n - i : step;
                tc_ctx_feed(&c, in + i, k);
            }
            tc_ctx_finish(&c);
            nchunk++;
            if (!eq(&c, expect, ex_n)) {
                fprintf(stderr, "FAIL[chunk step=%zu line %ld] in=%.80s\n",
                        step, lineno, inhex);
                if (++failures > 20) goto done;
                break;
            }
        }
    }
done:
    tc_ctx_free(&c);
    free(line); free(in); free(expect);
    fclose(f);
    if (failures) {
        printf("FAILED: %ld failures (%ld whole, %ld chunk checks)\n",
               failures, nwhole, nchunk);
        return 1;
    }
    printf("OK: %ld whole-entry + %ld chunked checks\n", nwhole, nchunk);
    return 0;
}
