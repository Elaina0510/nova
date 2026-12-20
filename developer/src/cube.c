/* cube.c - see cube.h. Pass dayFS, 19 Nov 2026.
 *
 * Conversion = tools/cube2gx3.py build_table() in fixed point:
 *   node (iy,icb,icr) -> YCbCr8 = min(255, 32n) -> RGB8 (BT.601 full range, unclipped) -> clip 0..255
 *   -> trilinear lookup in the cube (domain-mapped) -> delta (default) or clip mode -> YCbCr8 -> floor(v/4+0.5) 0..63.
 * Streaming: the cube arrives with R fastest, then G, then B. Two B-planes are kept (ring of 2, i16 Q14 values);
 * when plane b is complete every output node whose lower B index b0 == b-1 is evaluated. Each node needs exactly
 * the planes b0 and b0+1, so the whole file is read once and memory is 12*N^2 bytes + 3 KB.
 * Fixed point: 8-bit-unit colour values in Q16 (int32), cube values Q14 (int16, range -2..+2), positions Q16.
 */
#include "cube.h"

typedef long long s64; typedef unsigned long long u64;

#define LINE_MAX  256
#define CHUNK     2048
#define NODES     729

/* ---------------- small helpers (no libc) ---------------- */
static u32 udiv64_32(u64 n, u32 d)               /* floor(n/d), quotient must fit 32 bits; shift-subtract */
{
    u64 r = 0; u32 q = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; if (i < 32) q |= 1u << i; }
    }
    return q;
}
static int upc(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
static int is_sp(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v'; }
static int kw_is(const char *s, const char *kw)  /* keyword match, case-insensitive, followed by space/end */
{
    while (*kw) { if (upc((u8)*s) != *kw) return 0; s++; kw++; }
    return *s == 0 || is_sp((u8)*s);
}

/* parse a decimal number (sign, digits, '.', digits, e/E exponent) -> value * 2^q, saturated to +-2^31.
 * *ok = 0 if no digits. Advances *pp. */
static int parse_num(const char **pp, int q, int *ok)
{
    static const u32 p10[10] = { 1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000 };
    const char *p = *pp; int neg = 0, exp10 = 0, nd = 0, sig = 0; u32 mant = 0;
    while (is_sp((u8)*p)) p++;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    while (*p >= '0' && *p <= '9') { nd++; if (sig < 9) { if (mant || *p != '0') { mant = mant * 10 + (u32)(*p - '0'); sig++; } } else exp10++; p++; }
    if (*p == '.') { p++; while (*p >= '0' && *p <= '9') { nd++; if (sig < 9) { if (mant || *p != '0') { mant = mant * 10 + (u32)(*p - '0'); sig++; } exp10--; } p++; } }
    *ok = nd > 0;
    if (nd && (*p == 'e' || *p == 'E')) {
        const char *s = p + 1; int en = 0, e = 0, ed = 0;
        if (*s == '+' || *s == '-') en = *s++ == '-';
        while (*s >= '0' && *s <= '9') { if (e < 1000) e = e * 10 + (*s - '0'); ed++; s++; }
        if (ed) { exp10 += en ? -e : e; p = s; }
    }
    while (*p && !is_sp((u8)*p)) p++;              /* rest of a malformed token */
    *pp = p;
    u32 lim = 0x7fffffffu >> q, ip, v;             /* integer-part limit before the shift */
    if (!mant) return 0;
    if (exp10 >= 0) {
        while (exp10-- > 0) { if (mant > lim / 10) { mant = lim + 1; break; } mant *= 10; }
        v = mant > lim ? 0x7fffffffu : mant << q;
    } else {
        int k = -exp10;
        while (k > 9 && mant) { mant /= 10; k--; }
        if (!mant) return 0;
        u32 d = p10[k], r; ip = mant / d; r = mant % d;
        if (ip > lim) v = 0x7fffffffu;
        else {
            u32 f = 0;                             /* q+1 fraction bits by binary long division, then round */
            for (int i = 0; i <= q; i++) { r <<= 1; f <<= 1; if (r >= d) { r -= d; f |= 1; } }
            f = (f + 1) >> 1;
            v = (ip << q) + f; if (v > 0x7fffffffu) v = 0x7fffffffu;
        }
    }
    return neg ? -(int)v : (int)v;
}

/* ---------------- node geometry ---------------- */
typedef struct {
    int n;                                         /* LUT_3D_SIZE */
    int dmin[3], dmax[3];                          /* domain, Q16 */
    u32 den[3];                                    /* 255*(dmax-dmin) in Q16 */
} geo;

/* rgb (Q16 8-bit units, unclipped) of output node i, as ycc_to_rgb() */
volatile int cube_rd_err, cube_rd_size, cube_rd_pos, cube_rd_err2;   /* b25: diagnostics (USB): first raw fs_read error, file size, position, error after the retry */
static int g_lift;                                 /* CUBE_VLOG_LIFT: sample the cube at the lifted (real V-Log) point */
static void node_rgb(int i, int rgb[3])
{
    int icr = i % 9, icb = (i / 9) % 9, iy = i / 81;
    int y = iy * 32 > 255 ? 255 : iy * 32, cb = (icb * 32 > 255 ? 255 : icb * 32) - 128, cr = (icr * 32 > 255 ? 255 : icr * 32) - 128;
    int yq = y << 16, cbq = cb << 16, crq = cr << 16;          /* Q16 8-bit units */
    if (g_lift) { yq = (32 << 16) + y * 57344; cbq = cb * 57344; crq = cr * 57344; }   /* v = 32/255 + 0.875 y, chroma x 0.875 */
    rgb[0] = yq + (int)(((s64)crq * 91881) >> 16);                                       /* 1.402    */
    rgb[1] = yq - (int)(((s64)cbq * 22553) >> 16) - (int)(((s64)crq * 46802) >> 16);    /* 0.344136, 0.714136 */
    rgb[2] = yq + (int)(((s64)cbq * 116130) >> 16);                                      /* 1.772    */
}
/* cube position (Q16, 0..(n-1)<<16) of clipped value c (Q16, 0..255<<16) on channel ch */
static u32 node_pos(const geo *g, int c, int ch)
{
    s64 num = (s64)c * 1 - (s64)g->dmin[ch] * 255;         /* (c/255 - dmin) scaled by 255 (Q16) */
    if (num <= 0) return 0;
    if ((u64)num >= g->den[ch]) return (u32)(g->n - 1) << 16;
    return udiv64_32(((u64)num * (u32)(g->n - 1)) << 16, g->den[ch]);
}
static int clip255(int v) { return v < 0 ? 0 : v > (255 << 16) ? 255 << 16 : v; }
static void node_cell(const geo *g, const int rgbc[3], int i0[3], u32 f[3])
{
    for (int c = 0; c < 3; c++) {
        u32 p = node_pos(g, rgbc[c], c); int k = (int)(p >> 16);
        if (k > g->n - 2) k = g->n - 2;
        i0[c] = k; f[c] = p - ((u32)k << 16);             /* 0..65536 */
    }
}
static int lerp(int a, int b, u32 f) { return a + (int)(((s64)(b - a) * (s64)f) >> 16); }

/* evaluate node i with planes lo (b0) and hi (b0+1) -> 3 table bytes */
static void node_eval(const geo *g, int i, const i16 *lo, const i16 *hi, int clip, u8 *out)
{
    int rgb[3], rgbc[3], i0[3], o[3]; u32 f[3]; int n = g->n;
    node_rgb(i, rgb); for (int c = 0; c < 3; c++) rgbc[c] = clip255(rgb[c]);
    node_cell(g, rgbc, i0, f);
    int e00 = (i0[1] * n + i0[0]) * 3, e01 = e00 + 3, e10 = e00 + n * 3, e11 = e10 + 3;  /* (g,r) corners */
    for (int c = 0; c < 3; c++) {
        int c00 = lerp(lo[e00 + c], lo[e01 + c], f[0]), c01 = lerp(lo[e10 + c], lo[e11 + c], f[0]);
        int c10 = lerp(hi[e00 + c], hi[e01 + c], f[0]), c11 = lerp(hi[e10 + c], hi[e11 + c], f[0]);
        int v = lerp(lerp(c00, c01, f[1]), lerp(c10, c11, f[1]), f[2]);   /* Q14, 0..1 nominal */
        int v8 = v * 1020;                                                 /* *255, Q14 -> Q16 */
        o[c] = clip ? v8 : rgb[c] + (v8 - rgbc[c]);
    }
    int y  = (int)(((s64)o[0] * 19595 + (s64)o[1] * 38470 + (s64)o[2] * 7471) >> 16);
    int cb = (128 << 16) + (int)(((s64)(o[2] - y) * 36984) >> 16);       /* 1/1.772 */
    int cr = (128 << 16) + (int)(((s64)(o[0] - y) * 46745) >> 16);       /* 1/1.402 */
    int t[3] = { y, cb, cr };
    for (int c = 0; c < 3; c++) { int v = (t[c] + (2 << 16)) >> 18; out[c] = (u8)(v < 0 ? 0 : v > 63 ? 63 : v); }
}

/* ---------------- streaming parser ---------------- */
int cube_convert(const char *path, u8 *table, int clip, void *work, u32 work_len, char *title)
{
    g_lift = (clip & CUBE_VLOG_LIFT) != 0; clip &= 1;
    u8 *w = (u8 *)work; char *line = (char *)w; u8 *chunk = w + LINE_MAX; u8 *b0 = chunk + CHUNK;
    i16 *planes = (i16 *)(void *)(b0 + 732);       /* 256+2048+732 = 3036, 4-aligned */
    geo g; int ll = 0, rc = CUBE_OK, ri = 0, gi = 0, bi = 0, started = 0, ok;
    u32 count = 0, total = 0, plane_vals = 0;
    if (title) title[0] = 0;
    if (work_len < CUBE_WORK_NEED(2)) return CUBE_E_WORK;
    g.n = 0; for (int c = 0; c < 3; c++) { g.dmin[c] = 0; g.dmax[c] = 1 << 16; }
    if (p_fopen(path)) return CUBE_E_OPEN;
    /* b25: on the camera every .cube failed with CUBE_E_READ (-2): the firmware's fs_read returns an ERROR (0x8000xxxx)
     * for a read that runs past the end of the file instead of a short count (the parser read 2 KiB chunks until a
     * short read). Now the size is taken first (fs_seek to the end) and never more than the remaining bytes are asked
     * for; with an unknown size, an error after data counts as the end. cube_rd_err = last raw fs_read error. */
    int fsz = p_fsize(); u32 pos = 0; cube_rd_err = 0; cube_rd_size = fsz;
    for (int eof = 0; !eof && rc == CUBE_OK; ) {
        u32 want = CHUNK; if (fsz >= 0) { u32 left = (u32)fsz - pos; if (pos >= (u32)fsz) left = 0; if (want > left) want = left; }
        int got = want ? p_fread(chunk, want) : 0;
        if (got < 0) {                                                   /* one retry: reopen, seek, a smaller read */
            cube_rd_err = got; cube_rd_pos = (int)pos; p_fclose();
            if (!p_fopen(path) && !p_fseek(pos)) got = p_fread(chunk, want > 512 ? 512 : want);
            if (got < 0) { if (pos > 0 && fsz < 0) got = 0; else { cube_rd_err2 = got; rc = CUBE_E_READ; break; } }
        }
        pos += (u32)got;
        if (got == 0) { eof = 1; chunk[0] = '\n'; got = 1; }            /* flush a last line without newline */
        for (int k = 0; k < got && rc == CUBE_OK; k++) {
            int ch = chunk[k];
            if (ch != '\n' && ch != '\r') { if (ll < LINE_MAX - 1) line[ll++] = (char)ch; continue; }
            line[ll] = 0; ll = 0;
            const char *s = line; while (is_sp((u8)*s)) s++;
            if (!*s || *s == '#') continue;
            if ((*s >= '0' && *s <= '9') || *s == '-' || *s == '+' || *s == '.') {          /* data line */
                int v[3];
                for (int c = 0; c < 3; c++) { v[c] = parse_num(&s, 14, &ok); if (!ok) break; }
                if (!ok) continue;                                     /* cube2gx3.py skips unparsable lines */
                if (!started) {
                    if (!g.n) { rc = CUBE_E_NOSIZE; break; }
                    if (work_len < CUBE_WORK_NEED(g.n)) { rc = CUBE_E_WORK; break; }
                    for (int c = 0; c < 3; c++) { if (g.dmax[c] <= g.dmin[c]) rc = CUBE_E_DOMAIN; g.den[c] = (u32)(g.dmax[c] - g.dmin[c]) * 255u; }
                    if (rc) break;
                    for (int i = 0; i < NODES; i++) {                  /* lower B index of every output node */
                        int rgb[3], rgbc[3], i0[3]; u32 f[3]; node_rgb(i, rgb);
                        for (int c = 0; c < 3; c++) rgbc[c] = clip255(rgb[c]);
                        node_cell(&g, rgbc, i0, f); b0[i] = (u8)i0[2];
                    }
                    plane_vals = (u32)g.n * (u32)g.n * 3u; total = (u32)g.n * (u32)g.n * (u32)g.n; started = 1;
                }
                if (count >= total) { rc = CUBE_E_COUNT; break; }
                i16 *pl = planes + (bi & 1) * plane_vals + ((u32)gi * (u32)g.n + (u32)ri) * 3u;
                for (int c = 0; c < 3; c++) pl[c] = (i16)(v[c] > 32767 ? 32767 : v[c] < -32768 ? -32768 : v[c]);
                count++;
                if (++ri == g.n) { ri = 0; if (++gi == g.n) { gi = 0;
                    if (bi >= 1) {                                     /* planes bi-1 and bi complete */
                        const i16 *lo = planes + ((bi - 1) & 1) * plane_vals, *hi = planes + (bi & 1) * plane_vals;
                        for (int i = 0; i < NODES; i++) if (b0[i] == bi - 1) node_eval(&g, i, lo, hi, clip, table + i * 3);
                    }
                    bi++; } }
                continue;
            }
            if (started) continue;                                     /* keywords after the data: ignore */
            if (kw_is(s, "LUT_3D_SIZE")) { s += 11; int n = parse_num(&s, 0, &ok); if (!ok || n < 2 || n > 65) rc = CUBE_E_SIZE; else g.n = n; }
            else if (kw_is(s, "LUT_1D_SIZE")) rc = CUBE_E_1D;
            else if (kw_is(s, "DOMAIN_MIN") || kw_is(s, "DOMAIN_MAX")) {
                int *d = s[8] == 'I' || s[8] == 'i' ? g.dmin : g.dmax; s += 10; int t[3];
                for (int c = 0; c < 3; c++) { t[c] = parse_num(&s, 16, &ok); if (!ok) break; }
                if (ok) for (int c = 0; c < 3; c++) d[c] = t[c];
            }
            else if (kw_is(s, "LUT_3D_INPUT_RANGE")) {
                s += 18; int lo = parse_num(&s, 16, &ok), hi = ok ? parse_num(&s, 16, &ok) : 0;
                if (ok) for (int c = 0; c < 3; c++) { g.dmin[c] = lo; g.dmax[c] = hi; }
            }
            else if (kw_is(s, "TITLE") && title) {
                s += 5; while (is_sp((u8)*s)) s++; if (*s == '"') s++;
                int j = 0; while (*s && *s != '"' && j < 31) title[j++] = *s++;
                while (j > 0 && is_sp((u8)title[j - 1])) j--; title[j] = 0;
            }
        }
    }
    p_fclose();
    if (rc == CUBE_OK && (!started || count != total)) rc = started ? CUBE_E_COUNT : CUBE_E_NOSIZE;
    return rc;
}

/* ---------------- directory listing (fs-directory.md §2) ---------------- */
typedef struct { const char *path; u16 flags, max; u32 zero; void *cb; u32 user; } fs_find_spec;
#define FS_ENT_SIZE 0x80u
#ifdef CUBE_HOST
int fs_get_volume(int drive, void **vol);
int fs_find(void *vol, fs_find_spec *spec, int *h, void *array, int *found, u32 scan_limit, int *h2);
int fs_find_close(int h, int h2);
#else
static int (* const fs_get_volume)(int, void **) = (int (*)(int, void **))(0x2baf3au | 1);
static int (* const fs_find)(void *, fs_find_spec *, int *, void *, int *, u32, int *) =
    (int (*)(void *, fs_find_spec *, int *, void *, int *, u32, int *))(0x2baaeau | 1);
static int (* const fs_find_close)(int, int) = (int (*)(int, int))(0x2bac64u | 1);
#endif

/* b23 (D.24): on the camera (exFAT card written by Linux, \LUTS\SUPERIA.CUB / TEALORNG.CUB / V709.CUB, all 8.3 upper
 * case) fs_find("\\LUTS\\*.CUB") returned 0xa508 (no match) with the entry array untouched. On this card the volume takes
 * fs_find's second loop 0x1a929c, which opens "A:\DIR\" (0x2d2f28; failure = 0xa508 at once) and matches with 0x1842ea
 * in CALLBACK form (array entries are filled through the trampoline 0x1a9238). The firmware's own callers that work on
 * every card (PROC_MNG 0x347e52) use callback mode. So the listing now tries, in order, recording each rc:
 *   1 callback mode  "\LUTS\*.CUB"  (the firmware-proven form)
 *   2 callback mode  "\LUTS\*.*"    + own ".CUB" filter
 *   3 array mode     "\LUTS\*.CUB"  (b20 form)
 *   4 array mode     "\LUTS\*.*"    + own filter
 * and stops at the first that yields names. Diagnostics (USB): cube_dbg[16] = {volume rc, rc1..rc4, hits1..hits4,
 * fs_is_dir("\LUTS"), root "\*.*" rc, root hits, names taken, attempt used, calls, skipped}; cube_ent0 = first raw entry.
 * The callback only copies names (no file call: the directory semaphore is held during the scan). */
volatile int cube_dbg[16]; u8 cube_ent0[FS_ENT_SIZE];
static char (*cb_names)[CUBE_NAME_LEN]; static int cb_max, cb_n, cb_hits, cb_filter, cb_first;
static int is_cub(const char *n)
{
    int j = 0; while (j < 12 && n[j]) j++;
    return j >= 5 && n[j - 4] == '.' && (n[j - 3] | 0x20) == 'c' && (n[j - 2] | 0x20) == 'u' && (n[j - 1] | 0x20) == 'b';
}
static int take(const u8 *e, char names[][CUBE_NAME_LEN], int *n, int max, int filter)
{
    u32 attr = (u32)e[0x58] | (u32)e[0x59] << 8;
    if (attr & 0x18) { cube_dbg[15]++; return 0; }        /* directory / volume label */
    char t[13]; int j = 0; while (j < 12 && e[j]) { t[j] = (char)e[j]; j++; } t[j] = 0;
    if (!j || (filter && !is_cub(t)) || *n >= max) { cube_dbg[15]++; return 0; }
    for (int k = 0; k <= j; k++) names[*n][k] = t[k];
    (*n)++; return 1;
}
static int find_cb(const u8 *e, u32 *ctx)
{
    (void)ctx; cb_hits++;
    if (!cb_first) { cb_first = 1; for (u32 k = 0; k < FS_ENT_SIZE; k++) cube_ent0[k] = e[k]; }
    take(e, cb_names, &cb_n, cb_max, cb_filter);
    return 1;                                              /* continue */
}
static int one_find(void *vol, const char *pat, void *work, int max, int cbmode, int *hits)
{
    int h = 0, h2 = 0, found = 0;
    fs_find_spec s; s.path = pat; s.flags = 3; s.max = (u16)(cbmode ? 0 : max); s.zero = 0;
    s.cb = cbmode ? (void *)find_cb : 0; s.user = 0;
    int rc = fs_find(vol, &s, &h, cbmode ? 0 : work, &found, 0, &h2);
    fs_find_close(h, h2);                                  /* always: releases the directory semaphore */
    *hits = cbmode ? cb_hits : found;
    return rc;
}
int cube_list(char names[][CUBE_NAME_LEN], int max, void *work, u32 work_len)
{
    static const char *const PAT[4] = { "\\LUTS\\*.CUB", "\\LUTS\\*.*", "\\LUTS\\*.CUB", "\\LUTS\\*.*" };
    void *vol = 0; int n = 0;
    cube_dbg[14]++; cube_dbg[13] = 0;
    if ((u32)max > work_len / FS_ENT_SIZE) max = (int)(work_len / FS_ENT_SIZE);
    if (max > 0xffff) max = 0xffff;
    if (max <= 0) return 0;
    int rv = fs_get_volume(0, &vol); cube_dbg[0] = rv;
    if (rv || !vol) return CUBE_E_FS;
#ifndef CUBE_HOST
    cube_dbg[9] = ((int (*)(const char *))(0x2da914u | 1))("\\LUTS");   /* fs_is_dir */
#endif
    for (int at = 0; at < 4 && n == 0; at++) {
        int cbm = at < 2, filt = (at & 1), hits = 0;
        cb_names = names; cb_max = max; cb_n = 0; cb_hits = 0; cb_filter = filt; cb_first = 0;
        int rc = one_find(vol, PAT[at], work, max, cbm, &hits);
        cube_dbg[1 + at] = rc; cube_dbg[5 + at] = hits;
        if (cbm) n = cb_n;
        else if (rc == 0) {
            if (hits > max) hits = max;
            if (hits > 0) for (u32 k = 0; k < FS_ENT_SIZE; k++) cube_ent0[k] = ((const u8 *)work)[k];
            for (int i = 0; i < hits; i++) take((const u8 *)work + (u32)i * FS_ENT_SIZE, names, &n, max, filt);
        }
        if (n) cube_dbg[13] = at + 1;
    }
    if (!n) { int hits = 0; cb_names = names; cb_max = 0; cb_n = 0; cb_hits = 0; cb_filter = 1; cb_first = 1;   /* diagnostic only: does the root list at all? */
        cube_dbg[10] = one_find(vol, "\\*.*", work, max, 1, &hits); cube_dbg[11] = hits; }
    cube_dbg[12] = n;
    return n;
}

void cube_path(char *dst, const char *name)
{
    const char *d = CUBE_DIR; while (*d) *dst++ = *d++;
    for (int j = 0; j < 12 && name[j]; j++) *dst++ = name[j];
    *dst = 0;
}

void cube_display_name(char *dst, const char *name)
{
    int j = 0; while (j < 8 && name[j] && name[j] != '.') { dst[j] = name[j]; j++; }
    dst[j] = 0;
}

static u32 rm_gx3, rm_gxl; static int rm_hits;
static int root_cb(const u8 *e, u32 *ctx)
{
    (void)ctx; rm_hits++;
    u32 attr = (u32)e[0x58] | (u32)e[0x59] << 8;
    if (attr & 0x18) return 1;
    char t[13]; int j = 0; while (j < 12 && e[j]) { t[j] = (char)e[j]; j++; } t[j] = 0;
    if (j == 9 && upc((u8)t[0]) == 'L' && upc((u8)t[1]) == 'U' && upc((u8)t[2]) == 'T'
        && t[3] >= '0' && t[3] <= '9' && t[4] >= '0' && t[4] <= '9'
        && t[5] == '.' && upc((u8)t[6]) == 'G' && upc((u8)t[7]) == 'X' && t[8] == '3') {
        int idx = (t[3] - '0') * 10 + (t[4] - '0');
        if (idx >= 1 && idx <= 16) rm_gx3 |= 1u << idx;
    } else if (j == 10 && upc((u8)t[0]) == 'L' && upc((u8)t[1]) == 'O' && upc((u8)t[2]) == 'O' && upc((u8)t[3]) == 'K'
        && t[4] >= '0' && t[4] <= '9' && t[5] >= '0' && t[5] <= '9'
        && t[6] == '.' && upc((u8)t[7]) == 'G' && upc((u8)t[8]) == 'X' && upc((u8)t[9]) == 'L') {
        int idx = (t[4] - '0') * 10 + (t[5] - '0');
        if (idx >= 1 && idx <= 12) rm_gxl |= 1u << idx;
    }
    return 1;
}
int cube_root_masks(u32 *gx3_mask, u32 *gxl_mask)
{
    void *vol = 0;
    if (fs_get_volume(0, &vol) || !vol) return -1;
    rm_gx3 = 0; rm_gxl = 0; rm_hits = 0;
    int h = 0, h2 = 0, found = 0;
    fs_find_spec s; s.path = "\\*.*"; s.flags = 3; s.max = 0; s.zero = 0; s.cb = (void *)root_cb; s.user = 0;
    (void)fs_find(vol, &s, &h, 0, &found, 0, &h2);
    fs_find_close(h, h2);
    if (rm_hits <= 0) return -1;
    if (gx3_mask) *gx3_mask = rm_gx3;
    if (gxl_mask) *gxl_mask = rm_gxl;
    return 0;
}
