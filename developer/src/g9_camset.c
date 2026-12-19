/* g9_camset.c -- feature 4: Save / Restore Camera Setting for the GX80 v1.2 (pass nightG9F-SET). See g9_camset.h and
 * tmp/nightG9F/sections/feature4.md. plat.h only; no code patches. */
#include "g9ports.h"

/* ---- firmware addresses (v1.2) ---------------------------------------------------------------------------------- */
#define FW_CS_COPIER     0x000c2978u   /* custom-set copier (slot 0..5 -> current, 6 = restore backup) */
#define FW_CS_COPIER_END 0x000c2bd2u
#define FW_RELOAD        0x00364860u   /* U -> mirror reload + mode descriptor + mode load (called by 0xbe56e) */
#define FW_UTILIZE       0x000be56eu   /* "Utilize Custom Set": 0xc2978, 0x364860, [0x2b04c8()==1] 0x2b20b8 */
#define FW_APPSTATE      0x002b04c8u   /* returns 1 in the normal recording-mode state (0xbe56e condition) */
#define FW_MODE_REINIT   0x002b20b8u   /* 0x2b1fb8(current mode, 3): mode re-initialisation */
#define FW_U_VALID       0x003180f0u   /* settings block validity check (signature table), 1 = valid */
#define CS_FLAG          0x01d79b20u   /* u32: 1 = a C slot is loaded, current block backed up at 0x1f6bb9c */
#define U_BASE           0x00040000u
#define U_POWEROFF_CNT   0x00041fe4u

static const u8 sig_copier[16] = { 0x2d,0xe9,0xf0,0x5f,0x61,0x49,0x80,0x46,0x5c,0x4c,0xb8,0xf1,0x06,0x0f,0xdf,0xf8 };
static const u8 sig_reload[8]  = { 0x2d,0xe9,0xf8,0x43,0x00,0x21,0x68,0x46 };
static const u8 sig_utilize[48] = {
    0x14,0x49,0xc0,0xb2,0x10,0xb5,0xf8,0x39,0x81,0xf8,0xf4,0x02,0x12,0x49,0x81,0xf8,0x0c,0x02,0x04,0xf0,0x3d,0xfe,0x04,0xf0,
    0xf8,0xf9,0xa6,0xf2,0x6a,0xf9,0xf1,0xf1,0x9c,0xff,0x01,0x28,0x03,0xd1,0xbd,0xe8,0x10,0x40,0xf3,0xf1,0x8e,0xbd,0x10,0xbd };
static const u8 sig_reinit[16] = { 0x10,0xb5,0x67,0xf7,0x70,0xfe,0xbd,0xe8,0x10,0x40,0x03,0x21,0xc0,0xb2,0x77,0xe7 };
static const u8 sig_appstate[12] = { 0xe7,0x48,0x81,0x6a,0x09,0xb1,0x06,0x20,0x70,0x47,0x80,0x68 };

/* ---- regions (layout 1) ------------------------------------------------------------------------------------------- */
typedef struct { u32 addr; u16 len; } region;
static const region cur_regions[5] = {                 /* = what 0xc2978 writes (emulated, test/set/exp1.py) */
    { 0x40010, 0x1ee }, { 0x41c00, 4 }, { 0x42600, 0x48 }, { 0x44000, 0x40 }, { 0x44200, 0x40 } };
static const u32 slot_base[6]  = { 0x40e10, 0x41010, 0x41210, 0x41610, 0x42010, 0x42210 };
static const u32 slot_style[6] = { 0x42648, 0x42690, 0x426d8, 0x42720, 0x42768, 0x427b0 };
/* slot k regions = what 0xc2978(k) reads (emulated): base+0x1ed, 0x42e00+0x100k (1), 0x41c04+4k (4), style rows 0x48,
 * WB rows 0x44040+0x40k (0x40), k<4: 0x44240+0x40k (0x40) */
static int slot_regions(int k, region *r)
{
    r[0].addr = slot_base[k];               r[0].len = 0x1ed;
    r[1].addr = 0x42e00u + 0x100u * k;      r[1].len = 1;
    r[2].addr = 0x41c04u + 4u * k;          r[2].len = 4;
    r[3].addr = slot_style[k];              r[3].len = 0x48;
    r[4].addr = 0x44040u + 0x40u * k;       r[4].len = 0x40;
    if (k < 4) { r[5].addr = 0x44240u + 0x40u * k; r[5].len = 0x40; return 6; }
    return 5;
}
static u32 slots_len(void) { u32 n = 0; region r[6]; for (int k = 0; k < 6; k++) { int c = slot_regions(k, r); for (int i = 0; i < c; i++) n += r[i].len; } return n; }

/* U offsets whose 16-bit validity words must never change (0x3180f0 table): all outside the regions above; checked */
static const u16 sig_words[] = { 0x002,0x004,0x436,0x450,0x678,0x886,0xaba,0xccc,0xe02,0xe04,0x1002,0x1004,0x1202,0x1204,
                                 0x198e,0x1baa,0x1dd6,0x1ff8,0x1ffa,0x1ffc,0x1ffe };

/* per-field range checks for the current block (generated from tmp/eveMENU/menu_model.json by test/set/gen_ranges.py:
 * raw = byte & mask must be <= max; only fields whose value list does not fill the mask) */
typedef struct { u16 off; u8 mask, max; } rng;
static const rng ranges[] = {
    { 0x037, 0x03, 0x02 },  /* Ex. Tele Conv. */
    { 0x068, 0x3f, 0x25 },  /* ISO Limit Set */
    { 0x06b, 0x06, 0x04 },  /* Digital Zoom */
    { 0x070, 0x03, 0x02 },  /* Metering Mode */
    { 0x073, 0x07, 0x04 },  /* Aspect Ratio */
    { 0x079, 0xff, 0x09 },  /* Photo Style (0..7, 8/9 Cinelike with NOVA) */
    { 0x07a, 0xff, 0x09 },  /* Custom style base */
    { 0x095, 0x07, 0x04 },  /* Wind Cut */
    { 0x0ae, 0x07, 0x05 },  /* i.Dynamic */
    { 0x0de, 0x07, 0x04 },  /* MF Assist */
    { 0x0ef, 0x1f, 0x12 },  /* Exposure Mode (movie) */
    { 0x0f6, 0x07, 0x04 },  /* Flkr Decrease */
    { 0x115, 0x03, 0x02 },  /* Pinpoint AF Time */
    { 0x15b, 0x07, 0x04 },  /* Shutter Delay */
    { 0x1c6, 0x03, 0x02 },  /* Wind Noise Canceller */
    { 0x1d0, 0x07, 0x06 },  /* Focus Mode */
    { 0x1e6, 0x03, 0x02 },  /* 4K Live Cropping */
};

/* ---- helpers --------------------------------------------------------------------------------------------------------- */
static int detail;
static g9cs_cfg cfg = { 1, 0, 0, 0 };
static int inited = -1;
static u8 filebuf[G9CS_MAX_FILE] __attribute__((aligned(4)));   /* G9P: BSS, not FAR (FAR has ~2 KiB left in build 2) */
extern char nova_scratch[];                             /* feat.c (feat.h NOVA_SCRATCH = 6144) */
#define undo ((u8 *)nova_scratch)                       /* build 3: shared file scratch (feat.h), saves 6 KiB of image */
_Static_assert(6144 >= G9CS_MAX_FILE, "scratch too small");

static const u32 CRC_NIB[16] = {
    0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu, 0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
    0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu, 0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
};
static u32 crc_upd(u32 c, const u8 *p, u32 n)
{
    c = ~c;
    while (n--) { u8 b = *p++; c = CRC_NIB[(c ^ b) & 15u] ^ (c >> 4); c = CRC_NIB[(c ^ (b >> 4)) & 15u] ^ (c >> 4); }
    return ~c;
}
static u32 crc_mem(u32 c, u32 addr, u32 n)        /* over firmware memory, byte reads */
{
    c = ~c;
    while (n--) { u8 b = p_peek8(addr++); c = CRC_NIB[(c ^ b) & 15u] ^ (c >> 4); c = CRC_NIB[(c ^ (b >> 4)) & 15u] ^ (c >> 4); }
    return ~c;
}
static int same_mem(u32 a, const u8 *b, u32 n) { for (u32 i = 0; i < n; i++) if (p_peek8(a + i) != b[i]) return 0; return 1; }
static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static u32 get32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static u32 fp_copier(void) { return crc_mem(0, FW_CS_COPIER, FW_CS_COPIER_END - FW_CS_COPIER); }
static u32 fp_reload(void) { return crc_mem(crc_mem(0, FW_RELOAD, 0x68), FW_UTILIZE, 0x30); }
static u32 fp_image(void)  { return crc_mem(0, 0x20000u, 0x400); }
static u32 expect_len(int with_slots) { return G9CS_CUR_LEN + (with_slots ? slots_len() : 0); }
static void path_of(int slot, char *p)
{
    const char *s = "a:\\NOVACS00.BIN"; int i = 0;
    for (; s[i]; i++) p[i] = s[i];
    p[i] = 0; p[9] = (char)('0' + slot / 10); p[10] = (char)('0' + slot % 10);
}
static int sig_ok(void)
{
    for (u32 i = 0; i < sizeof sig_words / sizeof sig_words[0]; i++) {
        u32 a = U_BASE + sig_words[i];
        for (u32 j = 0; j < 5; j++) if (a >= cur_regions[j].addr && a < cur_regions[j].addr + cur_regions[j].len) return 0;
    }
    return 1;
}

/* ---- contract ----------------------------------------------------------------------------------------------------- */
int g9cs_init(void)
{
    if (!same_mem(FW_CS_COPIER, sig_copier, 16) || !same_mem(FW_RELOAD, sig_reload, 8) || !same_mem(FW_UTILIZE, sig_utilize, 48)
        || !same_mem(FW_MODE_REINIT, sig_reinit, 16) || !same_mem(FW_APPSTATE, sig_appstate, 12)) return inited = G9P_ERR_VERSION;
    if (p_peek16(U_BASE + 2) != 0x6150 || p_peek16(U_BASE + 4) != 0x616e) return inited = G9P_ERR_VERSION;   /* "Pana" */
    if (!sig_ok()) return inited = G9P_ERR_VERSION;
    return inited = 0;
}
int g9cs_apply(const g9cs_cfg *c)
{
    if (!c || c->slot < 1 || c->slot > G9CS_FILES || c->with_slots > 1) return G9P_ERR_ARG;
    cfg = *c; cfg.keep_on_format = 0;
    return 0;
}
void g9cs_remove(void) { }
int g9cs_last_detail(void) { return detail; }

/* ---- save ------------------------------------------------------------------------------------------------------------ */
int g9cs_build(u8 *buf, u32 max, int with_slots)
{
    u32 len = expect_len(with_slots);
    if (sizeof(g9cs_hdr) + len > max) return G9P_ERR_ARG;
    u8 *p = buf + sizeof(g9cs_hdr);
    for (int i = 0; i < 5; i++) for (u32 j = 0; j < cur_regions[i].len; j++) *p++ = p_peek8(cur_regions[i].addr + j);
    if (with_slots) {
        region r[6];
        for (int k = 0; k < 6; k++) { int c = slot_regions(k, r); for (int i = 0; i < c; i++) for (u32 j = 0; j < r[i].len; j++) *p++ = p_peek8(r[i].addr + j); }
    }
    u8 *h = buf;
    for (u32 i = 0; i < sizeof(g9cs_hdr); i++) h[i] = 0;
    put32(h + 0, G9CS_MAGIC); put32(h + 4, G9CS_HDR_VERSION); put32(h + 8, G9CS_MODEL); put32(h + 12, G9CS_FWVER);
    put32(h + 16, G9CS_LAYOUT); put32(h + 20, len); put32(h + 24, crc_upd(0, buf + sizeof(g9cs_hdr), len));
    put32(h + 28, fp_copier()); put32(h + 32, fp_reload()); put32(h + 36, fp_image());
    put32(h + 40, with_slots ? 3u : 1u); put32(h + 44, p_peek32(U_POWEROFF_CNT));
    put32(h + 60, crc_upd(0, h, 60));
    return (int)(sizeof(g9cs_hdr) + len);
}
/* b21 (F.43): CRC of the camera settings as they would be saved now (payload only: unchanged settings = same value) */
int g9cs_payload_crc(int with_slots, u32 *crc)
{
    if (inited) return G9P_ERR_VERSION;
    u32 len = expect_len(with_slots ? 1 : 0);
    if (sizeof(g9cs_hdr) + len > sizeof filebuf) return G9P_ERR_ARG;
    u8 *p = filebuf + sizeof(g9cs_hdr);
    for (int i = 0; i < 5; i++) for (u32 j = 0; j < cur_regions[i].len; j++) *p++ = p_peek8(cur_regions[i].addr + j);
    if (with_slots) {
        region r[6];
        for (int k = 0; k < 6; k++) { int c = slot_regions(k, r); for (int i = 0; i < c; i++) for (u32 j = 0; j < r[i].len; j++) *p++ = p_peek8(r[i].addr + j); }
    }
    *crc = crc_upd(0, filebuf + sizeof(g9cs_hdr), len);
    return 0;
}
int g9cs_current_crc(int with_slots, u32 *crc)
{
    if (inited) return G9P_ERR_VERSION;
    int n = g9cs_build(filebuf, sizeof filebuf, with_slots ? 1 : 0);
    if (n < 0) return n;
    *crc = get32(filebuf + 24); return 0;
}
/* CRC stored in a valid file (0 = no valid file) */
u32 g9cs_file_crc(int slot) { if (g9cs_check(slot)) return 0; return get32(filebuf + 24); }
int g9cs_save(int slot, int with_slots)
{
    char path[20];
    if (inited) return G9P_ERR_VERSION;
    if (slot < 1 || slot > G9CS_FILES) return G9P_ERR_ARG;
    if (p_recording()) return G9P_ERR_STATE;
    int n = g9cs_build(filebuf, sizeof filebuf, with_slots ? 1 : 0);
    if (n < 0) return n;
    path_of(slot, path);
    int w = p_file_write(path, filebuf, (u32)n);
    if (w != n) return G9P_ERR_IO;
    /* read back and validate what is on the card */
    for (int i = 0; i < n; i++) undo[i] = 0;
    if (p_file_read(path, undo, G9CS_MAX_FILE) != n) return G9P_ERR_IO;
    for (int i = 0; i < n; i++) if (undo[i] != filebuf[i]) return G9P_ERR_IO;
    return n;
}

/* ---- validation ------------------------------------------------------------------------------------------------------- */
int g9cs_validate(const u8 *buf, u32 len)
{
    detail = 0;
    if (len < sizeof(g9cs_hdr)) return G9CS_E_LEN;
    if (get32(buf) != G9CS_MAGIC || get32(buf + 4) != G9CS_HDR_VERSION) return G9CS_E_MAGIC;
    if (crc_upd(0, buf, 60) != get32(buf + 60)) return G9CS_E_CRC;
    if (get32(buf + 8) != G9CS_MODEL || get32(buf + 12) != G9CS_FWVER || get32(buf + 16) != G9CS_LAYOUT) return G9CS_E_MODEL;
    if (get32(buf + 28) != fp_copier()) { detail = 1; return G9CS_E_MODEL; }
    if (get32(buf + 32) != fp_reload()) { detail = 2; return G9CS_E_MODEL; }
    if (get32(buf + 36) != fp_image())  { detail = 3; return G9CS_E_MODEL; }
    u32 fl = get32(buf + 40);
    if (fl != 1 && fl != 3) return G9CS_E_MAGIC;
    u32 pl = get32(buf + 20);
    if (pl != expect_len(fl == 3) || len != sizeof(g9cs_hdr) + pl) return G9CS_E_LEN;
    if (crc_upd(0, buf + sizeof(g9cs_hdr), pl) != get32(buf + 24)) return G9CS_E_CRC;
    /* range checks on the current block (cur block starts at U 0x40010) and on every slot copy of the same fields */
    const u8 *cur = buf + sizeof(g9cs_hdr);
    for (u32 i = 0; i < sizeof ranges / sizeof ranges[0]; i++) {
        u32 o = ranges[i].off - 0x10;
        if ((cur[o] & ranges[i].mask) > ranges[i].max) { detail = 0x100 + (int)i; return G9CS_E_RANGE; }
    }
    if (fl == 3) {
        const u8 *s = cur + G9CS_CUR_LEN; region r[6];
        for (int k = 0; k < 6; k++) {
            for (u32 i = 0; i < sizeof ranges / sizeof ranges[0]; i++) {
                u32 o = ranges[i].off - 0x10;
                if ((s[o] & ranges[i].mask) > ranges[i].max) { detail = 0x1000 * (k + 1) + (int)i; return G9CS_E_RANGE; }
            }
            int c = slot_regions(k, r); for (int i = 0; i < c; i++) s += r[i].len;
        }
    }
    return 0;
}
int g9cs_check(int slot)
{
    char path[20];
    if (inited) return G9P_ERR_VERSION;
    if (slot < 1 || slot > G9CS_FILES) return G9P_ERR_ARG;
    path_of(slot, path);
    int n = p_file_read(path, filebuf, sizeof filebuf);
    if (n <= 0) return G9P_ERR_IO;
    return g9cs_validate(filebuf, (u32)n);
}

/* ---- apply (UI task) ---------------------------------------------------------------------------------------------------- */
/* The settings block is the camera's own data, not a patch: these bytes are written directly, not with p_poke8. p_poke8
 * notes every write into the firmware image ranges in the warm-restart journal (fw.c nj_note, unhook.h), this block included,
 * and the next NOVA load "undid" the restore: each setting still at its restored value went back to what it was before
 * (and one restore took ~90 journal entries, ~600 with the C slots, of the 878 there are). */
static void put8(u32 a, u8 v) { *(volatile u8 *)a = v; }
static u32 write_regions(const u8 *src, const region *r, int c, u8 *save, u32 pos)
{
    for (int i = 0; i < c; i++) for (u32 j = 0; j < r[i].len; j++) {
        if (save) save[pos] = p_peek8(r[i].addr + j);
        put8(r[i].addr + j, src[pos]); pos++;
    }
    return pos;
}
static void undo_regions(const region *r, int c, const u8 *save, u32 *pos)
{
    for (int i = 0; i < c; i++) for (u32 j = 0; j < r[i].len; j++) { put8(r[i].addr + j, save[*pos]); (*pos)++; }
}
/* runs in the UI task (queued with p_ui_call); buf = validated file image */
int g9cs_commit_job(u32 bufa, u32 len, u32 with_slots, u32 unused)
{
    (void)unused;
    const u8 *buf = (const u8 *)bufa;
    if (g9cs_validate(buf, len)) return G9CS_E_MAGIC;                         /* re-validate inside the job */
    if (p_peek32(CS_FLAG) != 0) return G9CS_E_CUSTOM;
    if (p_call(FW_APPSTATE | 1, 0, 0, 0, 0) != 1) return G9P_ERR_STATE;
    if (p_call(FW_U_VALID | 1, U_BASE, 0, 0, 0) != 1) return G9CS_E_SIG;      /* refuse on an already-invalid block */
    const u8 *pl = buf + sizeof(g9cs_hdr);
    int slots = with_slots && get32(buf + 40) == 3;
    u32 pos = write_regions(pl, cur_regions, 5, undo, 0);
    if (slots) { region r[6]; for (int k = 0; k < 6; k++) { int c = slot_regions(k, r); pos = write_regions(pl, r, c, undo, pos); } }
    if (p_call(FW_U_VALID | 1, U_BASE, 0, 0, 0) != 1) {                       /* cannot happen (no signature byte touched) */
        u32 q = 0; undo_regions(cur_regions, 5, undo, &q);
        if (slots) { region r[6]; for (int k = 0; k < 6; k++) { int c = slot_regions(k, r); undo_regions(r, c, undo, &q); } }
        return G9CS_E_SIG;
    }
    /* the firmware's own apply chain after a custom-set load (0xbe56e tail) */
    p_call(FW_RELOAD | 1, 0, 0, 0, 0);
    if (p_call(FW_APPSTATE | 1, 0, 0, 0, 0) == 1) p_call(FW_MODE_REINIT | 1, 0, 0, 0, 0);
    return 0;
}
int g9cs_restore(int slot, int with_slots)
{
    if (inited) return G9P_ERR_VERSION;
    if (p_recording()) return G9P_ERR_STATE;
    int r = g9cs_check(slot);
    if (r) return r;
    if (p_peek32(CS_FLAG) != 0) return G9CS_E_CUSTOM;
    u32 len = sizeof(g9cs_hdr) + get32(filebuf + 20);
    int t = p_ui_call((u32)&g9cs_commit_job | 1u, (u32)filebuf, len, (u32)(with_slots ? 1 : 0), 0);
    if (t < 0) return G9P_ERR_STATE;
    return 0;   /* queued; the job's own result is visible through the menu layer's ui_wait(ticket) */
}
int g9cs_delete(int slot)
{
    char path[20]; u8 z[64];
    if (slot < 1 || slot > G9CS_FILES) return G9P_ERR_ARG;
    for (int i = 0; i < 64; i++) z[i] = 0;
    path_of(slot, path);
    return p_file_write(path, z, 64) == 64 ? 0 : G9P_ERR_IO;
}
