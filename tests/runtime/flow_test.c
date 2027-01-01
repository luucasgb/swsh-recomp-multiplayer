// Tests for the shader translator's control flow without a loop (runtime/nvn/maxwell/translate.c flow_plan), on small
// programs written here: where a pixel goes, block by block, and that the pixels of a 2x2 quad meet again. And for its
// KILs (glsl_kills_late): the pixel runs on where the others of its quad still read it. And the game's own derivatives.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../runtime/nvn/maxwell/translate.c"

Settings g_settings;
static int g_failures;
static void check(bool ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    g_failures += !ok;
}

// ------------------------------------------------------------------ a program: slot n is at pc n * 8, every fourth a scheduling word
static uint8_t g_blob[0x80 + 64 * 8];
#define AT(n) (((uint64_t *)(g_blob + 0x80))[n])
#define TO(n, t) (((uint64_t)(((t) - (n) - 1) * 8) & 0xffffff) << 20)
enum { P0 = 0, P1 = 1, NOT_P0 = 8, ALWAYS = 7 };
static uint64_t mov(int r, uint32_t v) { return 0x010000000007f000ull | (uint64_t)v << 20 | (uint64_t)r; }
static uint64_t bra(int n, int t, int p) { return 0xe24000000000000full | (uint64_t)p << 16 | TO(n, t); }
static uint64_t ssy(int n, int t) { return 0xe290000000000000ull | TO(n, t); }
static uint64_t pbk(int n, int t) { return 0xe2a0000000000000ull | TO(n, t); }
static uint64_t sync(int p) { return 0xf0f800000000000full | (uint64_t)p << 16; }
static uint64_t brk(int p) { return 0xe34000000000000full | (uint64_t)p << 16; }
static uint64_t brx(int r) { return 0xe25000000007000full | (uint64_t)r << 8; }
static uint64_t kil(int p) { return 0xe33000000000000full | (uint64_t)p << 16; }
static uint64_t neighbour(int d, int a, int lane) {  // SHFL.BFLY: 1 across, 2 down
    return 0xef17700cf0070000ull | (uint64_t)lane << 20 | (uint64_t)a << 8 | (uint64_t)d;
}
static uint64_t fswzadd(int d, int a, int b, int swz) {
    return 0x50f8000000070000ull | (uint64_t)swz << 28 | (uint64_t)b << 20 | (uint64_t)a << 8 | (uint64_t)d;
}
static uint64_t leave(int p) { return 0xe30000000000000full | (uint64_t)p << 16; }

static char *translate_stage(int stage) {
    *(uint32_t *)(g_blob + 0x30 + 0x48) = 0xF;  // (writes colour target 0)
    ShaderKey key = {.glsl = 1, .vs_out_mask = 0xffffffff};
    ShaderInfo *s = maxwell_translate(g_blob, sizeof g_blob, stage, &key);
    if (!s->msl) { printf("FAIL translation: %s\n", s->error); g_failures++; return strdup(""); }
    const char *from = strstr(s->msl, "bool killed"), *kil = strstr(s->msl, "#define KIL");
    char *text = strdup(from ? from : kil ? kil : strstr(s->msl, "void main()"));
    maxwell_free(s);
    memset(g_blob, 0, sizeof g_blob);
    return text;
}

static char *translate(void) { return translate_stage(STAGE_FRAGMENT); }

// ------------------------------------------------------------------ one pixel through the text
// p0 / p1: the predicates' values (nothing here sets them), r2: what a BRX adds. Returns the order of the movs ("1 3 "),
// each named by its value; "lost" if the text has something else.
static const char *walk(const char *text, bool p0, bool p1, uint32_t r2) {
    static char out[256];
    out[0] = 0;
    char *copy = strdup(text), *line[512];
    int n = 0;
    for (char *l = strtok(copy, "\n"); l && n < 512; l = strtok(NULL, "\n")) line[n++] = l + strspn(l, " ");
    uint32_t pc = 8;
    int sw_end = -1;
    for (int i = 0, steps = 0; i < n && steps < 1000; i++, steps++) {
        const char *l = line[i];
        unsigned a, b, r;
        bool jump = false;
        if (!strncmp(l, "switch (pc) {", 13)) {
            int depth = 1, at = -1, k = i;
            while (depth && ++k < n) {
                if (sscanf(line[k], "case %uu:", &a) == 1 && depth == 1 && a == pc) at = k;
                for (const char *c = line[k]; *c; c++) depth += *c == '{' ? 1 : *c == '}' ? -1 : 0;
            }
            sw_end = k;
            i = at < 0 ? k : at;
        } else if (!strncmp(l, "if (", 4) && l[strlen(l) - 1] == '{' && strstr("if (p0) {if (!p0) {if (p1) {if (!p1) {", l)) {
            bool v = strchr(l, '1') ? p1 : p0;
            if (strchr(l, '!') ? v : !v) while (strcmp(line[++i], "}")) {}
        } else if (sscanf(l, "{ uint t = %uu + r2 + 0x%xu;", &a, &b) == 2) {
            pc = a + r2 + b;
            if (((pc >> 3) & 3) == 0) pc += 8;
            jump = strstr(l, "break;") != NULL;
        } else if (!strncmp(l, "pc = ", 5)) {
            pc = (uint32_t)strtoul(l + 5, NULL, 0);
            jump = strstr(l, "break;") != NULL;
        } else if (sscanf(l, "r%u = 0x%xu;", &r, &a) == 2) {
            sprintf(out + strlen(out), "%u ", a);
        } else if (!strncmp(l, "c0[0]", 5)) {
            break;
        } else if (strstr(l, "ssy[") || strstr(l, "pbk[") || !strncmp(l, "for (", 5)) {
            strcpy(out, "lost");
            break;
        }
        if (jump) i = sw_end;
    }
    free(copy);
    return out;
}
static void path(const char *text, bool p0, bool p1, uint32_t r2, const char *want, const char *what) {
    const char *got = walk(text, p0, p1, r2);
    check(!strcmp(got, want), what);
    if (strcmp(got, want)) printf("     went %s, not %s\n", got, want);
}
static int count(const char *text, const char *what) {
    int n = 0;
    for (; (text = strstr(text, what)); text++) n++;
    return n;
}

int main(void) {
    // The shape of the characters' dither table: one way straight to the SYNC, the others through a BRX's cases, one
    // of which runs on into the next. In the loop they reached the rest (slot 13) on different turns.
    AT(1) = ssy(1, 13);
    AT(2) = bra(2, 11, P0);
    AT(3) = brx(2);
    AT(5) = mov(0, 1);
    AT(6) = bra(6, 11, ALWAYS);
    AT(7) = mov(0, 2);
    AT(9) = bra(9, 11, ALWAYS);
    AT(10) = mov(0, 3);
    AT(11) = sync(ALWAYS);
    AT(13) = mov(1, 9);
    AT(14) = leave(ALWAYS);
    char *t = translate();
    check(!strstr(t, "for (uint guard"), "dither table: no loop");
    path(t, true, false, 0, "9 ", "dither table: straight to the SYNC");
    path(t, false, false, 5 * 8 - 32, "1 9 ", "dither table: the BRX's first case");
    path(t, false, false, 7 * 8 - 32, "2 9 ", "dither table: a case in the middle");
    path(t, false, false, 10 * 8 - 32, "3 9 ", "dither table: the case that runs on");
    check(count(t, "case 104u:") == 1 && strstr(t, "switch (pc) {\n  case 104u:"), "dither table: the rest is one block, for every pixel");
    free(t);

    // A BRK from inside an SSY leaves both: the next SYNC is the outer one's.
    AT(1) = ssy(1, 15);
    AT(2) = pbk(2, 10);
    AT(3) = ssy(3, 9);
    AT(5) = brk(P0);
    AT(6) = mov(0, 1);
    AT(7) = sync(ALWAYS);
    AT(9) = brk(ALWAYS);
    AT(10) = mov(0, 2);
    AT(11) = sync(P1);
    AT(13) = mov(0, 3);
    AT(14) = sync(ALWAYS);
    AT(15) = mov(1, 9);
    AT(17) = leave(ALWAYS);
    t = translate();
    path(t, true, true, 0, "2 9 ", "BRK out of an SSY, then the outer SYNC");
    path(t, false, true, 0, "1 2 9 ", "the inner SYNC, BRK, the outer SYNC");
    path(t, false, false, 0, "1 2 3 9 ", "a SYNC not taken runs on");
    free(t);

    // A guarded BRA over plain code stays an `if`; an early EXIT leaves the rest out.
    AT(1) = bra(1, 5, P0);
    AT(2) = mov(0, 1);
    AT(3) = leave(P1);
    AT(5) = mov(0, 2);
    AT(6) = leave(ALWAYS);
    t = translate();
    check(count(t, "switch (pc)") == 1, "a BRA over plain code: one block");
    path(t, true, true, 0, "2 ", "a BRA over plain code: taken");
    path(t, false, false, 0, "1 2 ", "a BRA over plain code: not taken");
    path(t, false, true, 0, "1 ", "an EXIT before the end");
    free(t);

    // A real loop can't be written once: the switch in a loop stays.
    AT(1) = mov(0, 1);
    AT(2) = bra(2, 1, P0);
    AT(3) = leave(ALWAYS);
    t = translate();
    check(strstr(t, "for (uint guard") && strstr(t, "pc = 8u; continue;"), "a jump back: the loop stays");
    free(t);

    // No quads in a vertex shader: as before.
    AT(1) = ssy(1, 5);
    AT(2) = sync(P0);
    AT(3) = sync(ALWAYS);
    AT(5) = leave(ALWAYS);
    t = translate_stage(STAGE_VERTEX);
    check(strstr(t, "for (uint guard") != NULL, "a vertex shader: the loop stays");
    free(t);

    // A KIL, then a read of the neighbour: the pixel is only marked, and discarded last.
    AT(1) = mov(1, 5);
    AT(2) = kil(P0);
    AT(3) = neighbour(0, 1, 1);
    AT(5) = leave(ALWAYS);
    t = translate();
    const char *mark = strstr(t, "#define KIL killed = true\n"), *kill = strstr(t, "    KIL;"), *read = strstr(t, "subgroupQuadSwapHorizontal("),
               *out = strstr(t, "c0[3] ="), *end = strstr(t, "if (killed) discard;");
    check(mark && kill && read && out && end && kill < read && read < out && out < end, "a KIL before a read of the quad: at the end");
    free(t);

    // The other way round nothing reads it: a plain discard.
    AT(1) = mov(1, 5);
    AT(2) = neighbour(0, 1, 1);
    AT(3) = kil(P0);
    AT(5) = leave(ALWAYS);
    t = translate();
    check(strstr(t, "#define KIL discard\n") && !strstr(t, "killed"), "a KIL after the last read of the quad: a discard");
    free(t);

    // The neighbour and the register itself through an FSWZADD: a derivative.
    AT(1) = mov(1, 5);
    AT(2) = neighbour(0, 1, 1);
    AT(3) = neighbour(2, 1, 2);
    AT(5) = fswzadd(0, 0, 1, 0x99);
    AT(6) = fswzadd(2, 2, 1, 0xA5);
    AT(7) = leave(ALWAYS);
    t = translate();
    check(strstr(t, "r0 = as_u(-dFdxFine(as_f(r1)))") && strstr(t, "r2 = as_u(-dFdyFine(as_f(r1)))"), "SHFL and FSWZADD: a derivative");
    free(t);

    // ... not if the register changed in between, or for another sum.
    AT(1) = neighbour(0, 1, 1);
    AT(2) = mov(1, 5);
    AT(3) = fswzadd(0, 0, 1, 0x99);
    AT(5) = neighbour(2, 1, 2);
    AT(6) = fswzadd(2, 2, 1, 0x99);
    AT(7) = leave(ALWAYS);
    t = translate();
    check(!strstr(t, "dFd") && count(t, "fswzadd(") == 2, "anything else: the swap and the sum as they are");
    free(t);
    printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures != 0;
}
