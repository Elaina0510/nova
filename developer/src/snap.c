/* snap.c -- Ricoh GR-style Snap Focus for Panasonic Lumix GX80/GX85 (NOVA Phase 1 + Phase 2 prep).
 *
 * Architecture:
 *   1. Preset distance slots (1.0m, 1.5m, 2.0m, 3.0m, 5.0m, INF) with per-lens stepper-count
 *      calibration stored on SD card in a:\SNAPCAL.CFG (keyed by st_lens_name()).
 *   2. Automatic MF switch & restore via natmenu (item 0x030 Focus Mode -> ST_FOCUS_MF = 3).
 *   3. Pure integer M4/3 hyperfocal & depth-of-field calculator (CoC = 0.015 mm) for the
 *      Live View HUD chip (176 px wide) and Focus -> Snap focus menu side panel.
 *   4. Closed-loop focus motor controller bound to the verified lens-drive hook site
 *      0x268668 (v1.2) -> 0x2686ec (v1.3) (b.w lens_disp) with cmd 0x0b motor wake.
 *   5. Phase 2 Full Press Snap key-edge detector (snap_key_filter) wired into fw.c key_after().
 *
 * NOTE: SNAP_MOTOR_HOOK_READY defaults to 0 until the final literal-pool pointers
 * (0x26795c/60/78) and 0x2676f6 cmd 0x22 speed/step field format are verified from decrypted_v13.
 * Host unit tests can define SNAP_MOTOR_HOOK_READY=1 with a mock snap_hw_step_cmd().
 */
#include "snap.h"
#ifndef SNAP_HOST_STUBS_LOADED
#include "gx80_state.h"
#include "natmenu.h"
#include "feat.h"
#include "i18n.h"
#include "assets.h"
#else
#ifndef tr
#define tr(s) (s)
#endif
#endif

#ifndef SNAP_MOTOR_HOOK_READY
#define SNAP_MOTOR_HOOK_READY 1
#endif

#define N(a) ((int)(sizeof(a) / sizeof((a)[0])))

#define SNAP_CAL_PATH     "a:\\SNAPCAL.CFG"
#define SNAP_CAL_NEW      "a:\\SNAPCAL.NEW"
#define SNAP_NAME_MAX     32
#define SNAP_TOL_STEPS    4
#define SNAP_SEEK_MS      2500u
#define SNAP_MF_WAIT_MS   1200u
#define SNAP_STALL_N      15
#define SNAP_FP_WINDOW_MS 80u   /* max delay between K_HALF and K_FULL to count as fast full-press */
#define SNAP_FP_HOLD_MS   350u  /* max time to hold shutter while seeking during Full Press Snap */

const char *const SNAP_DIST_LABELS[SNAP_SLOTS] = { "1.0m", "1.5m", "2.0m", "3.0m", "5.0m", "INF" };
const int SNAP_DIST_MM[SNAP_SLOTS] = { 1000, 1500, 2000, 3000, 5000, 0 };

int snap_on = 0;
int snap_slot = 2;       /* default 2.0m */
int snap_hud = 1;
int snap_fullpress = 0;  /* Phase 2: off by default */
static int snap_cmd = 1; /* 0=0x22, 1=0x1f (dir 1=pos+), 2=0x1f inv (dir 0=pos+), 3=0x20 */
static const char *const SNAP_CMD_LABELS[4] = { "cmd 0x22", "cmd 0x1f", "cmd 0x1f inv", "cmd 0x20" };
static volatile u32 dbg_hooks = 0;
static volatile u32 dbg_sent = 0;
static volatile int dbg_mode_seen = -1;
static volatile int dbg_spd = 0;
static volatile int dbg_hook_err = 0;

typedef struct {
    char name[SNAP_NAME_MAX];
    u8   valid_mask;
    u8   pad;
    i16  pos[SNAP_SLOTS];
} snap_lens_cal;

static snap_lens_cal cal_db[SNAP_MAX_LENSES];
static int cal_count = 0;
static int cal_loaded = 0;
static int cal_dirty = 0;
static char cal_io_buf[1024];

/* Runtime state */
static int prev_fmode = -1;            /* saved Focus Mode before entering Snap Focus (4/5/6) */
static int nm_fmode_idx = -1;          /* cached nm_find(0x030) */
static volatile int drv_state = SNAP_DRV_IDLE;
static volatile int drv_target = 0;
static volatile int drv_last_pos = 0;
static volatile int drv_stall_cnt = 0;
static volatile int last_step_sign = 0;
static u32 drv_t0 = 0;
static u32 mf_t0 = 0;
static int applied_on = 0;
static int applied_slot = -1;
static volatile int fn_pending_apply = 0;
static volatile int fn_pending_note = 0;

/* Phase 2: Full Press Snap state (key task + NOVA tick) */
enum { FP_IDLE = 0, FP_SEEKING, FP_RELEASE, FP_RESTORE };
static volatile int fp_state = FP_IDLE;
#if SNAP_MOTOR_HOOK_READY
static volatile u32 fp_half_t0 = 0;
static volatile u32 fp_seek_t0 = 0;
#endif
static volatile u32 fp_prev_keys = 0;
static volatile int fp_want_trigger = 0;
static volatile int fp_want_restore = 0;

/* ---------------- small freestanding string / number helpers ---------------- */
static int s_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

static void s_copy_clean(char *dst, int max, const char *src)
{
    int n = 0;
    if (!src) { if (max > 0) dst[0] = 0; return; }
    while (src[n] && n < max - 1) {
        char c = src[n];
        /* strip control chars and our field delimiter '|' */
        if (c < 0x20 || c > 0x7e || c == '|') c = ' ';
        dst[n++] = c;
    }
    while (n > 0 && dst[n - 1] == ' ') n--;
    dst[n] = 0;
}

static char *append_str(char *p, char *end, const char *s)
{
    if (!s) return p;
    while (*s && p < end - 1) *p++ = *s++;
    *p = 0;
    return p;
}

static char *append_int(char *p, char *end, int v)
{
    char tmp[16];
    fmt_int(tmp, v);
    return append_str(p, end, tmp);
}

static const char *parse_int(const char *p, int *out)
{
    int neg = 0, v = 0, any = 0;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '-') { neg = 1; p++; }
    else if (*p == '+') p++;
    while (*p >= '0' && *p <= '9') {
        v = v < 100000000 ? v * 10 + (*p - '0') : 1000000000;
        p++; any = 1;
    }
    if (!any) return 0;
    *out = neg ? -v : v;
    return p;
}

/* Format distance in mm as compact meters: e.g. "0.8", "1.3", "4.2", "12", "INF" */
static char *fmt_dist_m(char *p, char *end, int mm)
{
    if (mm <= 0 || mm >= 99000) return append_str(p, end, tr("INF"));
    int dm = (mm + 50) / 100;   /* decimeters (0.1 m) */
    if (dm < 1) dm = 1;
    if (dm >= 100) {
        int m = (dm + 5) / 10;
        return append_int(p, end, m);
    }
    p = append_int(p, end, dm / 10);
    p = append_str(p, end, ".");
    p = append_int(p, end, dm % 10);
    return p;
}

/* ---------------- pure integer M4/3 DOF & hyperfocal math ---------------- */
/* Av (APEX x 256) -> F-number x 10 (e.g. 0 -> 10 = F1.0, 0x500 -> 56 = F5.6, 0x900 -> 220 = F22) */
int snap_av256_to_f10(int av256)
{
    /* 1/3-stop table from Av=0.0 (F1.0) to Av=9.0 (F22.6), 28 entries */
    static const u16 F10[28] = {
        10, 11, 12, 14, 16, 18, 20, 22, 25, 28,
        32, 35, 40, 45, 50, 56, 63, 71, 80, 90,
        100, 110, 130, 140, 160, 180, 200, 220
    };
    if (av256 <= 0) return 10;
    int idx = (av256 * 3 + 128) >> 8;
    if (idx < 0) idx = 0;
    if (idx > 27) idx = 27;
    return (int)F10[idx];
}

/* M4/3 CoC = 0.015 mm = 3/200 mm -> H_mm = (f^2 * 2000) / (3 * f10) + f */
void snap_dof_calc(int dist_mm, int fl_mm, int av256, int *near_mm, int *far_mm, int *hyp_mm)
{
    if (fl_mm <= 0) fl_mm = 25;
    if (fl_mm > 300) fl_mm = 300;
    int f10 = snap_av256_to_f10(av256);
    if (f10 < 10) f10 = 10;

    u32 num = (u32)fl_mm * (u32)fl_mm * 2000u;
    u32 den = 3u * (u32)f10;
    u32 H = num / den + (u32)fl_mm;
    if (hyp_mm) *hyp_mm = (int)H;

    if (dist_mm <= 0) {
        if (near_mm) *near_mm = (int)H;
        if (far_mm)  *far_mm  = 0;   /* 0 = infinity */
        return;
    }

    u32 s = (u32)dist_mm;
    u32 sf = (s > (u32)fl_mm) ? (s - (u32)fl_mm) : 1u;

    /* Scale down by 10 when H > 400 m to avoid 32-bit overflow in H * s */
    u32 Hs = H, sfs = sf, ss = s;
    if (Hs > 400000u) { Hs /= 10u; sfs /= 10u; }

    u32 dn_den = Hs + sfs;
    u32 dn = dn_den ? (Hs * ss) / dn_den : s;
    if (near_mm) *near_mm = (int)dn;

    if (far_mm) {
        if (sfs >= Hs) {
            *far_mm = 0;
        } else {
            u32 df_den = Hs - sfs;
            u32 df = df_den ? (Hs * ss) / df_den : 0u;
            *far_mm = (df > 99000u) ? 0 : (int)df;
        }
    }
}

/* ---------------- per-lens calibration DB (a:\SNAPCAL.CFG) ---------------- */
static void cur_lens_key(char *out, int max)
{
    if (!st_lens_attached()) { out[0] = 0; return; }
    s_copy_clean(out, max, st_lens_name());
    if (!out[0]) {
        char *p = out, *end = out + max;
        p = append_str(p, end, "LENS_");
        p = append_int(p, end, st_lens_wide_mm());
        if (st_lens_tele_mm() != st_lens_wide_mm()) {
            p = append_str(p, end, "-");
            p = append_int(p, end, st_lens_tele_mm());
        }
    }
}

static int find_lens_idx(const char *key)
{
    if (!key || !key[0]) return -1;
    for (int i = 0; i < cal_count; i++) {
        if (s_eq(cal_db[i].name, key)) return i;
    }
    return -1;
}

static int find_or_add_lens(const char *key)
{
    int idx = find_lens_idx(key);
    if (idx >= 0) return idx;
    if (cal_count >= SNAP_MAX_LENSES) {
        for (int i = 1; i < SNAP_MAX_LENSES; i++)
            p_memcpy(&cal_db[i - 1], &cal_db[i], sizeof(cal_db[0]));
        cal_count = SNAP_MAX_LENSES - 1;
    }
    idx = cal_count++;
    s_copy_clean(cal_db[idx].name, SNAP_NAME_MAX, key);
    cal_db[idx].valid_mask = 0;
    for (int s = 0; s < SNAP_SLOTS; s++) cal_db[idx].pos[s] = 0;
    return idx;
}

static void cal_load_from_card(void)
{
    char *buf = cal_io_buf;
    int n = p_file_read(SNAP_CAL_PATH, buf, sizeof(cal_io_buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;

    cal_count = 0;
    const char *p = buf;
    while (*p) {
        while (*p == '\r' || *p == '\n' || *p == ' ') p++;
        if (!*p) break;
        const char *eol = p;
        while (*eol && *eol != '\r' && *eol != '\n') eol++;

        if (p[0] == 'L' && p[1] == '|') {
            p += 2;
            char name[SNAP_NAME_MAX];
            int ni = 0;
            while (p < eol && *p != '|' && ni < SNAP_NAME_MAX - 1) name[ni++] = *p++;
            name[ni] = 0;
            if (p < eol && *p == '|') p++;
            int mask = 0;
            const char *q = parse_int(p, &mask);
            if (q && q < eol && *q == '|' && name[0]) {
                q++;
                int vals[SNAP_SLOTS];
                int ok = 1;
                for (int s = 0; s < SNAP_SLOTS; s++) {
                    q = parse_int(q, &vals[s]);
                    if (!q) { ok = 0; break; }
                    if (s < SNAP_SLOTS - 1) {
                        if (*q == ',') q++;
                        else { ok = 0; break; }
                    }
                }
                if (ok && cal_count < SNAP_MAX_LENSES) {
                    int idx = find_or_add_lens(name);
                    cal_db[idx].valid_mask = (u8)(mask & ((1 << SNAP_SLOTS) - 1));
                    for (int s = 0; s < SNAP_SLOTS; s++) cal_db[idx].pos[s] = (i16)vals[s];
                }
            }
        }
        p = eol;
    }
}

static int cal_save_to_card(void)
{
    char *buf = cal_io_buf;
    char *p = buf, *end = buf + sizeof(cal_io_buf);
    p = append_str(p, end, "# NOVA Snap Focus per-lens calibration\n");
    for (int i = 0; i < cal_count; i++) {
        if (!cal_db[i].name[0] || !cal_db[i].valid_mask) continue;
        p = append_str(p, end, "L|");
        p = append_str(p, end, cal_db[i].name);
        p = append_str(p, end, "|");
        p = append_int(p, end, (int)cal_db[i].valid_mask);
        p = append_str(p, end, "|");
        for (int s = 0; s < SNAP_SLOTS; s++) {
            if (s > 0) p = append_str(p, end, ",");
            p = append_int(p, end, (int)cal_db[i].pos[s]);
        }
        p = append_str(p, end, "\n");
    }
    u32 len = (u32)(p - buf);
    if (p_file_write_all(SNAP_CAL_NEW, buf, len) < 0) return -1;
    if (p_file_write_all(SNAP_CAL_PATH, buf, len) < 0) return -1;
    p_file_remove(SNAP_CAL_NEW);
    cal_dirty = 0;
    return 0;
}

int snap_cal_get(const char *lens, int slot, int *out_pos)
{
    if (slot < 0 || slot >= SNAP_SLOTS) return 0;
    int idx = find_lens_idx(lens);
    if (idx < 0) return 0;
    if (!(cal_db[idx].valid_mask & (1u << slot))) return 0;
    if (out_pos) *out_pos = (int)cal_db[idx].pos[slot];
    return 1;
}

int snap_cal_record(int slot, char *msg, int max)
{
    char *p = msg, *end = msg + max;
    if (slot < 0 || slot >= SNAP_SLOTS) {
        if (msg) append_str(p, end, tr("Invalid slot"));
        return -1;
    }
    if (!st_lens_attached()) {
        if (msg) append_str(p, end, tr("No lens attached"));
        return -2;
    }
    char key[SNAP_NAME_MAX];
    cur_lens_key(key, sizeof(key));
    int pos = st_focus_pos();
    int idx = find_or_add_lens(key);
    cal_db[idx].pos[slot] = (i16)pos;
    cal_db[idx].valid_mask |= (u8)(1u << slot);
    cal_dirty = 1;
    if (!p_recording()) cal_save_to_card();

    if (msg) {
        p = append_str(p, end, tr("Saved "));
        p = append_str(p, end, tr(SNAP_DIST_LABELS[slot]));
        p = append_str(p, end, " = ");
        p = append_int(p, end, pos);
    }
    return 0;
}

int snap_cal_clear_lens(char *msg, int max)
{
    char *p = msg, *end = msg + max;
    if (!st_lens_attached()) {
        if (msg) append_str(p, end, tr("No lens attached"));
        return -1;
    }
    char key[SNAP_NAME_MAX];
    cur_lens_key(key, sizeof(key));
    int idx = find_lens_idx(key);
    if (idx < 0) {
        if (msg) append_str(p, end, tr("No calibration for this lens"));
        return 0;
    }
    cal_db[idx].valid_mask = 0;
    for (int s = 0; s < SNAP_SLOTS; s++) cal_db[idx].pos[s] = 0;
    cal_dirty = 1;
    if (!p_recording()) cal_save_to_card();
    if (msg) append_str(p, end, tr("Cleared lens calibration"));
    return 0;
}

/* ---------------- Focus Mode switch via natmenu (item 0x030) ---------------- */
static int get_focus_mode(void)
{
    if (nm_init() >= 0) {
        if (nm_fmode_idx < 0) nm_fmode_idx = nm_find(0x030);
        if (nm_fmode_idx >= 0) {
            int v = nm_get(nm_fmode_idx);
            if (v >= ST_FOCUS_MF && v <= ST_FOCUS_AFF) return v;
        }
    }
    return st_focus_mode();
}

static int set_focus_mode(int mode)
{
    if (p_recording()) return -1;
    if (nm_init() < 0) return -2;
    if (nm_fmode_idx < 0) nm_fmode_idx = nm_find(0x030);
    if (nm_fmode_idx < 0) return -3;
    return nm_set(nm_fmode_idx, (u16)mode);
}

/* ---------------- Motor-drive hook (0x268668 v1.2 -> 0x2686ec v1.3) ---------------- */
#if SNAP_MOTOR_HOOK_READY
#ifdef SNAP_HOST_TEST
extern void snap_hw_step_cmd(int delta_steps);
static int lens_hook_ensure(int on) { (void)on; return 0; }
static int snap_hw_ready_or_wake(void) { return 1; }
void snap_lens_hook_after(void) {}
#else
extern void lens_tramp(void);
#define SNAP_LENS_SITE     0x00268668u   /* v1.2 b.w 0x2676d8 (v1.3: 0x002686ec -> b.w 0x26775c) */
#define SNAP_LENS_DISP     0x002676d8u   /* lens dispatcher (+0x200->r8, +0x204->r4, +0x21c->ip) */
#define SNAP_LENS_ENQ0     0x002604e4u   /* lens_enq0(u32 cmd): calls lens_enq(cmd, 0, 0) */
#define SNAP_LENS_ENQ      (SNAP_LENS_ENQ0 - 0x6au)   /* lens_enq(cmd, cb1, cb2): 0x26047a v1.2 */
#define SNAP_LENS_ACTIVE   (SNAP_LENS_ENQ0 + 0x5eu)   /* lens_cmd_active(cmd): 0x260542 v1.2 */
#define SNAP_LENS_WAKE_CB  (SNAP_LENS_DISP + 0x1d4u) /* cb sets [r4+0x9b4]=0: 0x2678ac v1.2 */
#define SNAP_LENS_SLEEP_BL (SNAP_LENS_DISP + 0x246u) /* BL fw_motor_sleeping(): 0x26791e v1.2 */
static const u8 LENS_ORIG[4] = { 0xff, 0xf7, 0x36, 0xb8 };
static int lens_hooked = 0;
static volatile int lens_mode_injected = 0;
static volatile u8 step_wait_frames = 0;
static u32 lens_r8_base = 0;
static u32 lens_r4_base = 0;
static u32 lens_ip_base = 0;
static u32 lens_cmd_tab = 0;
static u32 lens_sleep_fn = 0;

static u32 decode_thumb_bl(u32 site)
{
    u16 h1 = p_peek16(site);
    u16 h2 = p_peek16(site + 2u);
    if ((h1 & 0xf800u) != 0xf000u || (h2 & 0xd000u) != 0xd000u) return 0;
    u32 s  = (h1 >> 10) & 1u;
    u32 i1 = 1u ^ ((h2 >> 13) & 1u) ^ s;
    u32 i2 = 1u ^ ((h2 >> 11) & 1u) ^ s;
    u32 imm = (s << 24) | (i1 << 23) | (i2 << 22)
            | ((u32)(h1 & 0x3ffu) << 12) | ((u32)(h2 & 0x7ffu) << 1);
    if (s) imm |= 0xfe000000u;
    return site + 4u + imm;
}

static int lens_hook_ensure(int on)
{
    if (on) {
        if (lens_hooked) return 0;
        u32 orig = (u32)p_peek16(SNAP_LENS_SITE) | ((u32)p_peek16(SNAP_LENS_SITE + 2u) << 16);
        if (orig != 0xb836f7ffu) return -1;
        u32 p_r8 = p_peek32(SNAP_LENS_DISP + 0x200u);
        u32 p_r4 = p_peek32(SNAP_LENS_DISP + 0x204u);
        u32 p_ip = p_peek32(SNAP_LENS_DISP + 0x21cu);
        u32 p_tb = p_peek32(SNAP_LENS_ENQ0 + 0x214u);
        u32 sfn  = decode_thumb_bl(SNAP_LENS_SLEEP_BL);
        if (p_r8 < 0x01000000u || p_r4 < 0x01000000u || p_ip < 0x01000000u || p_tb < 0x01000000u || sfn < 0x00020000u) return -1;
        lens_r8_base = p_r8 + 0x88u;
        lens_r4_base = p_r4;
        lens_ip_base = p_ip;
        lens_cmd_tab = p_tb;
        lens_sleep_fn = sfn;

        i32 off = (i32)(((u32)lens_tramp & ~1u) - (SNAP_LENS_SITE + 4u));
        u32 s  = ((u32)off >> 24) & 1u;
        u32 i1 = ((u32)off >> 23) & 1u;
        u32 i2 = ((u32)off >> 22) & 1u;
        u32 j1 = (~(i1 ^ s)) & 1u;
        u32 j2 = (~(i2 ^ s)) & 1u;
        u16 h1 = (u16)(0xf000u | (s << 10) | (((u32)off >> 12) & 0x3ffu));
        u16 h2 = (u16)(0x9000u | (j1 << 13) | (j2 << 11) | (((u32)off >> 1) & 0x7ffu));
        u8 b[4] = { (u8)h1, (u8)(h1 >> 8), (u8)h2, (u8)(h2 >> 8) };
        p_code_patch(SNAP_LENS_SITE, b, 4);
        lens_hooked = 1;
        return 0;
    } else if (lens_hooked) {
        p_code_patch(SNAP_LENS_SITE, LENS_ORIG, 4);
        lens_hooked = 0;
        lens_mode_injected = 0;
    }
    return 0;
}

static int snap_hw_ready_or_wake(void)
{
    if (!lens_hooked || !lens_ip_base || !lens_r8_base || !lens_r4_base) return 0;
    if (step_wait_frames > 0u) {
        step_wait_frames--;
        dbg_mode_seen = 405;
        return 0;
    }
    u8 cur_m = p_peek8(lens_ip_base + 0x6cdu);
    if (cur_m != 0u) {
        dbg_mode_seen = 300 + (int)cur_m;
        return 0;
    }
    u32 wb = p_peek32(lens_r4_base + 0x9b4u);
    if (wb != 0u) {
        dbg_mode_seen = 400 + (int)(wb & 0xffu);
        return 0;
    }
    if (lens_cmd_tab && p_peek8(lens_cmd_tab - 0x28u) != 0u) {
        dbg_mode_seen = 410;
        return 0;
    }
    {
        int (*cmd_active)(u32) = (int (*)(u32))(SNAP_LENS_ACTIVE | 1u);
        if (cmd_active(0x0bu) || cmd_active(0x1fu) || cmd_active(0x20u) || cmd_active(0x22u)) {
            dbg_mode_seen = 420;
            return 0;
        }
    }
    if (p_peek16(lens_r4_base + 0x69au) & 0x200u) {
        dbg_mode_seen = 430;
        return 0;
    }
    if (lens_sleep_fn) {
        int (*is_sleeping)(void) = (int (*)(void))(lens_sleep_fn | 1u);
        if (is_sleeping()) {
            int (*enq)(u32, u32, u32) = (int (*)(u32, u32, u32))(SNAP_LENS_ENQ | 1u);
            u32 cb = SNAP_LENS_WAKE_CB | 1u;
            p_poke32(lens_r4_base + 0x9b4u, 1u);
            int rej = enq(0x0bu, cb, cb);
            dbg_mode_seen = 90 + (int)(p_peek8(lens_r4_base + 0x434u) * 10u) + (int)(p_peek8(lens_r4_base + 0x435u) & 1u);
            dbg_hook_err = rej ? -2 : 2;
            if (rej) p_poke32(lens_r4_base + 0x9b4u, 0u);
            else { dbg_sent++; step_wait_frames = 2u; }
            return 0;
        }
    }
    return 1;
}

static void snap_hw_step_cmd(int delta_steps)
{
    if (!lens_hooked || !lens_ip_base || !lens_r8_base || !lens_r4_base) return;
    u16 spd = p_peek16(lens_r4_base + 0x4b2u);
    if (!spd) spd = 0x0040u;
    dbg_spd = (int)spd;
    int tgt = st_focus_pos() + delta_steps;
    int mag = delta_steps < 0 ? -delta_steps : delta_steps;

    if (snap_cmd == 0) {
        /* lens_disp Case 3 (cmd 0x22 relative step) */
        p_poke16(lens_r8_base + 0x0au, spd);
        p_poke16(lens_r8_base + 0x0cu, (u16)(i16)drv_target);
        p_poke16(lens_r8_base + 0x0eu, (u16)(i16)delta_steps);
        p_poke8(lens_ip_base + 0x6cdu, 3u);
        lens_mode_injected = 3;
    } else if (snap_cmd == 1 || snap_cmd == 2) {
        /* lens_disp Case 1 (cmd 0x1f target-pos seek): ip+0x6d8 is the absolute target position
         * (0x268664 / 0x14e074 / 0x2608a0), and bit0 of r4+0x544 (via ip+0x00 == 1) is 1 for pos+ (near),
         * 0 for pos- (inf); snap_cmd=2 inverts bit0. */
        u8 dir = (snap_cmd == 1) ? (delta_steps > 0 ? 1u : 0u) : (delta_steps > 0 ? 0u : 1u);
        p_poke8(lens_ip_base + 0x00u, dir);
        p_poke16(lens_ip_base + 0x6d8u, (u16)(i16)tgt);
        p_poke8(lens_ip_base + 0x6cdu, 1u);
        lens_mode_injected = 1;
    } else {
        /* lens_disp Case 2 (cmd 0x20 drive -- same ip+0 polarity: 1=near/pos+, 0=inf/pos-) */
        u8 dir = delta_steps > 0 ? 1u : 0u;
        p_poke8(lens_ip_base + 0x00u, dir);
        p_poke16(lens_ip_base + 0x06u, (u16)mag);
        p_poke16(lens_ip_base + 0x6d8u, (u16)(i16)tgt);
        p_poke8(lens_ip_base + 0x6cdu, 2u);
        lens_mode_injected = 2;
    }
    dbg_mode_seen = (int)(p_peek8(lens_r4_base + 0x434u) * 100u
                        + (p_peek8(lens_r4_base + 0x435u) & 1u) * 10u
                        + (u8)lens_mode_injected);
    step_wait_frames = 2u;
    dbg_sent++;
}

void snap_lens_hook_after(void)
{
    if (lens_mode_injected && lens_ip_base) {
        if (p_peek8(lens_ip_base + 0x6cdu) == (u8)lens_mode_injected) {
            p_poke8(lens_ip_base + 0x6cdu, 0u);
        }
        if (lens_r4_base) {
            dbg_hook_err = (p_peek16(lens_r4_base + 0x69au) & 0x200u) ? 1 : 0;
        }
        lens_mode_injected = 0;
    }
}
#endif
#else
static int lens_hook_ensure(int on) { (void)on; return -1; }
static int snap_hw_ready_or_wake(void) { return 0; }
void snap_lens_hook_after(void) {}
#endif

void snap_lens_hook_step(void)
{
#if SNAP_MOTOR_HOOK_READY
    dbg_hooks++;
    if (drv_state != SNAP_DRV_SEEKING) return;
    if (p_recording() || (get_focus_mode() != ST_FOCUS_MF && st_focus_mode() != ST_FOCUS_MF)) {
        drv_state = SNAP_DRV_IDLE;
        return;
    }
    if (!snap_hw_ready_or_wake()) return;
    int cur = st_focus_pos();
    int err = drv_target - cur;
    if (err >= -SNAP_TOL_STEPS && err <= SNAP_TOL_STEPS) {
        drv_state = SNAP_DRV_DONE;
        return;
    }
    if (cur == drv_last_pos) {
        if (++drv_stall_cnt > SNAP_STALL_N) {
            drv_state = SNAP_DRV_ERR;
            return;
        }
    } else {
        drv_last_pos = cur;
        drv_stall_cnt = 0;
    }
    int step = err;
    int sign = (err > 0) ? 1 : -1;
    if (last_step_sign && sign != last_step_sign) {
        step /= 2;
        if (step == 0) step = sign;
    }
    last_step_sign = sign;
    if (step > 120) step = 120;
    if (step < -120) step = -120;
    snap_hw_step_cmd(step);
#endif
}

static void start_seek_current_slot(void)
{
    if ((!snap_on && fp_state == FP_IDLE) || !st_lens_attached()) { drv_state = SNAP_DRV_IDLE; return; }
    if (snap_slot < 0 || snap_slot >= SNAP_SLOTS) snap_slot = 2;

    char key[SNAP_NAME_MAX];
    cur_lens_key(key, sizeof(key));
    int target = 0;
    if (!snap_cal_get(key, snap_slot, &target)) {
        drv_state = SNAP_DRV_UNCAL;
        return;
    }

    drv_target = target;
    drv_last_pos = st_focus_pos();
    drv_stall_cnt = 0;
    last_step_sign = 0;
    dbg_sent = 0;
    dbg_mode_seen = -1;
    drv_t0 = p_ticks();

#if SNAP_MOTOR_HOOK_READY
#ifndef SNAP_HOST_TEST
    step_wait_frames = 0;
#endif
    dbg_hook_err = lens_hook_ensure(1);
    if (dbg_hook_err < 0) { drv_state = SNAP_DRV_ERR; return; }
    drv_state = SNAP_DRV_SEEKING;
#else
    drv_state = SNAP_DRV_NOHOOK;
#endif
}

/* ---------------- Phase 2: Full Press Snap key filter (key task, ~100 Hz) ---------------- */
void snap_key_filter(u32 *ks)
{
    u32 raw = ks[0];
#if SNAP_MOTOR_HOOK_READY
    if (!snap_fullpress || snap_on || p_recording()) {
        fp_prev_keys = raw;
        return;
    }
    u32 now = p_ticks();
    u32 rising = raw & ~fp_prev_keys;

    if (fp_state == FP_IDLE) {
        if (rising & K_HALF) fp_half_t0 = now ? now : 1;
        if ((rising & SNAP_K_FULL) && st_focus_mode() == ST_FOCUS_AFS && st_lens_attached()) {
            u32 dt = fp_half_t0 ? (now - fp_half_t0) : 0u;
            /* Fast full-press: K_FULL arrived with K_HALF or within SNAP_FP_WINDOW_MS */
            if (dt <= SNAP_FP_WINDOW_MS) {
                char key[SNAP_NAME_MAX];
                cur_lens_key(key, sizeof(key));
                if (snap_cal_get(key, snap_slot, 0)) {
                    fp_state = FP_SEEKING;
                    fp_seek_t0 = now;
                    fp_want_trigger = 1;
                    /* Hold back full-press shutter until motor reaches snap target */
                    ks[0] &= ~SNAP_K_FULL;
                    ks[1] &= ~SNAP_K_FULL;
                }
            }
        }
        if (!(raw & K_HALF)) fp_half_t0 = 0;
    } else if (fp_state == FP_SEEKING) {
        if (drv_state == SNAP_DRV_DONE || (now - fp_seek_t0) >= SNAP_FP_HOLD_MS) {
            fp_state = FP_RELEASE;
            /* Let shutter release fire immediately */
            ks[0] |= (K_HALF | SNAP_K_FULL);
            ks[1] |= (K_HALF | SNAP_K_FULL);
        } else {
            ks[0] &= ~SNAP_K_FULL;
            ks[1] &= ~SNAP_K_FULL;
        }
    } else if (fp_state == FP_RELEASE) {
        if (!(raw & (K_HALF | SNAP_K_FULL))) {
            fp_state = FP_RESTORE;
            fp_want_restore = 1;
        }
    }
#endif
    fp_prev_keys = raw;
}

/* ---------------- Lifecycle & polling ---------------- */
void snap_init(void)
{
    if (!cal_loaded) {
        cal_load_from_card();
        cal_loaded = 1;
    }
}

void snap_apply(void)
{
    if (snap_slot < 0) snap_slot = 0;
    if (snap_slot >= SNAP_SLOTS) snap_slot = SNAP_SLOTS - 1;

    if (snap_on) {
        int cur_fm = get_focus_mode();
        if (!applied_on) {
            prev_fmode = (cur_fm >= ST_FOCUS_MF && cur_fm <= ST_FOCUS_AFF) ? cur_fm : -1;
        }
        applied_on = 1;
        applied_slot = snap_slot;

        if (cur_fm != ST_FOCUS_MF) {
            int rc = set_focus_mode(ST_FOCUS_MF);
            if (rc < 0) dbg_hook_err = rc;
            drv_state = SNAP_DRV_WAIT_MF;
            mf_t0 = p_ticks();
        } else {
            start_seek_current_slot();
        }
    } else {
        if (snap_fullpress) lens_hook_ensure(1);
        drv_state = SNAP_DRV_IDLE;
        if (applied_on) {
            int restore = (prev_fmode >= ST_FOCUS_AFS && prev_fmode <= ST_FOCUS_AFF) ? prev_fmode : ST_FOCUS_AFS;
            if (prev_fmode != ST_FOCUS_MF) set_focus_mode(restore);
            prev_fmode = -1;
        }
        applied_on = 0;
        applied_slot = -1;
        if (!snap_fullpress) lens_hook_ensure(0);
    }
}

void snap_remove(void)
{
    fp_state = FP_IDLE;
    fp_want_trigger = 0;
    fp_want_restore = 0;
    snap_fullpress = 0;
    if (snap_on || applied_on) {
        snap_on = 0;
        snap_apply();
    }
    lens_hook_ensure(0);
}

void snap_poll(u32 now, int menu_open)
{
    if (!cal_loaded) snap_init();

    if (cal_dirty && !menu_open && !p_recording() && st_fw_plain_liveview()) {
        cal_save_to_card();
    }

    /* Deferred Fn shortcut apply (runs safely in NOVA task instead of UI task) */
    if (fn_pending_apply) {
        int kind = fn_pending_note;
        fn_pending_apply = 0;
        fn_pending_note = 0;
        snap_apply();
        if (kind) {
            char note[64];
            char *p = note, *end = note + sizeof(note);
            if (kind == 1) {
                if (snap_on) {
                    p = append_str(p, end, tr("Snap ON: "));
                    p = append_str(p, end, tr(SNAP_DIST_LABELS[snap_slot]));
                    if (drv_state == SNAP_DRV_UNCAL) p = append_str(p, end, tr(" (uncal)"));
                } else {
                    p = append_str(p, end, tr("Snap OFF"));
                }
            } else {
                p = append_str(p, end, tr("Snap: "));
                p = append_str(p, end, tr(SNAP_DIST_LABELS[snap_slot]));
                if (drv_state == SNAP_DRV_UNCAL) p = append_str(p, end, tr(" (uncal)"));
            }
            feat_note(note, 1600);
        }
    }

    /* Phase 2: Full Press Snap handoff from key task to UI/NOVA task */
    if (fp_want_trigger) {
        fp_want_trigger = 0;
        prev_fmode = get_focus_mode();
        int rc = set_focus_mode(ST_FOCUS_MF);
        if (rc < 0) dbg_hook_err = rc;
        drv_state = SNAP_DRV_WAIT_MF;
        mf_t0 = now;
    }
    if (fp_want_restore) {
        fp_want_restore = 0;
        drv_state = SNAP_DRV_IDLE;
        if (prev_fmode >= ST_FOCUS_AFS && prev_fmode <= ST_FOCUS_AFF) {
            set_focus_mode(prev_fmode);
            prev_fmode = -1;
        }
        fp_state = FP_IDLE;
    }

    if (!snap_on && fp_state == FP_IDLE) return;

    if (snap_on && (!applied_on || applied_slot != snap_slot)) {
        snap_apply();
        return;
    }

    if (drv_state == SNAP_DRV_WAIT_MF) {
        if (get_focus_mode() == ST_FOCUS_MF || st_focus_mode() == ST_FOCUS_MF) {
            start_seek_current_slot();
        } else if (now - mf_t0 > SNAP_MF_WAIT_MS) {
            drv_state = SNAP_DRV_ERR;
        }
    } else if (drv_state == SNAP_DRV_SEEKING) {
        if (now - drv_t0 > SNAP_SEEK_MS) {
            drv_state = SNAP_DRV_ERR;
        }
    }
}

int snap_drv_state(void) { return (int)drv_state; }
int snap_busy(void) { return fn_pending_apply || fp_state != FP_IDLE || drv_state == SNAP_DRV_WAIT_MF || drv_state == SNAP_DRV_SEEKING; }

/* ---------------- Fn shortcuts (UI task) ---------------- */
int snap_fn_toggle(void)
{
    if (p_recording()) return -2;
    snap_on = !snap_on;
    fn_pending_apply = 1;
    fn_pending_note = 1;
    return 1;
}

int snap_fn_next(void)
{
    if (p_recording()) return -2;
    if (!snap_on) {
        snap_on = 1;
    } else {
        snap_slot = (snap_slot + 1) % SNAP_SLOTS;
    }
    fn_pending_apply = 1;
    fn_pending_note = 2;
    return 1;
}

/* ---------------- Live View HUD chip text ---------------- */
int snap_hud_text(char *b)
{
    if (!snap_on || !snap_hud) return 0;
    if (snap_slot < 0 || snap_slot >= SNAP_SLOTS) return 0;

    char *p = b, *end = b + 76;
    p = append_str(p, end, tr("SNAP "));
    p = append_str(p, end, tr(SNAP_DIST_LABELS[snap_slot]));

    if (drv_state == SNAP_DRV_UNCAL) {
        append_str(p, end, tr(" (uncal)"));
        return 1;
    }
    if (drv_state == SNAP_DRV_SEEKING || drv_state == SNAP_DRV_WAIT_MF) {
        append_str(p, end, " ...");
        return 1;
    }

    int fl = st_lens_wide_mm();
    int av = st_av_apex256();
    if (fl > 0 && av > 0) {
        int dn = 0, df = 0, hyp = 0;
        snap_dof_calc(SNAP_DIST_MM[snap_slot], fl, av, &dn, &df, &hyp);
        p = append_str(p, end, " ");
        p = fmt_dist_m(p, end, dn);
        p = append_str(p, end, "-");
        p = fmt_dist_m(p, end, df);
        if (df > 0) p = append_str(p, end, "m");
    }
    return 1;
}

/* ---------------- Focus -> Snap focus menu side panel ---------------- */
#ifndef SNAP_HOST_TEST
static void snap_panel(const page *pg, int sel, int x, int y, int w, int h)
{
    (void)pg; (void)sel; (void)h;
    g_text(&F_BOLD, x + 16, y + 12, "Snap map", T.text);

    char key[SNAP_NAME_MAX];
    cur_lens_key(key, sizeof(key));
    g_text(&F_XS, x + 16, y + 36, key[0] ? key : "No lens attached", T.dim);

    /* 2x3 calibration slot grid */
    int cw = (w - 40) / 2;
    if (cw < 90) cw = 90;
    for (int i = 0; i < SNAP_SLOTS; i++) {
        int col = i & 1, row = i >> 1;
        int bx = x + 16 + col * (cw + 8);
        int by = y + 60 + row * 48;
        int active = (i == snap_slot);
        int cal_pos = 0;
        int has_cal = key[0] ? snap_cal_get(key, i, &cal_pos) : 0;

        u32 bg = active ? T.accent : RGB(24, 24, 30);
        u32 fg = active ? T.accent_text : T.text;
        u32 sub = active ? T.accent_text : (has_cal ? T.ok : T.dim);
        g_rrect(bx, by, cw, 40, 8, bg);
        if (!active && has_cal) g_rframe(bx, by, cw, 40, 8, 1, ALPHA(T.ok, 110));
        g_text(&F_SMALL, bx + 10, by + 4, SNAP_DIST_LABELS[i], fg);

        char pb[16];
        if (has_cal) fmt_int(pb, cal_pos);
        else { pb[0] = '-'; pb[1] = '-'; pb[2] = 0; }
        g_text(&F_XS, bx + 10, by + 22, pb, sub);
    }

    /* Live DOF & Hyperfocal bar */
    int dy = y + 214;
    int fl = st_lens_wide_mm();
    int av = st_av_apex256();
    if (fl > 0 && av > 0) {
        int f10 = snap_av256_to_f10(av);
        int dn = 0, df = 0, hyp = 0;
        snap_dof_calc(SNAP_DIST_MM[snap_slot], fl, av, &dn, &df, &hyp);

        char hdr[40];
        char *p = hdr, *end = hdr + sizeof(hdr);
        p = append_int(p, end, fl);
        p = append_str(p, end, "mm  F");
        p = append_int(p, end, f10 / 10);
        p = append_str(p, end, ".");
        p = append_int(p, end, f10 % 10);
        g_text(&F_SMALL, x + 16, dy, hdr, T.text);

        char rng[44];
        p = rng; end = rng + sizeof(rng);
        p = fmt_dist_m(p, end, dn);
        p = append_str(p, end, " - ");
        p = fmt_dist_m(p, end, df);
        if (df > 0) p = append_str(p, end, "m");
        p = append_str(p, end, "  (H ");
        p = fmt_dist_m(p, end, hyp);
        p = append_str(p, end, "m)");
        g_text(&F_XS, x + 16, dy + 22, rng, T.accent);

        /* Visual DOF bar mapped to 0..10m scale */
        int bw = w - 32;
        if (bw > 40) {
            int bar_y = dy + 44;
            g_rrect(x + 16, bar_y, bw, 8, 4, RGB(34, 34, 42));
            int n_px = (dn > 10000 ? 10000 : dn) * bw / 10000;
            int f_px = (df <= 0 || df > 10000) ? bw : (df * bw / 10000);
            if (f_px < n_px + 4) f_px = n_px + 4;
            if (f_px > bw) f_px = bw;
            g_rrect(x + 16 + n_px, bar_y, f_px - n_px, 8, 4, T.accent);

            int s_mm = SNAP_DIST_MM[snap_slot];
            int s_px = (s_mm <= 0 || s_mm > 10000) ? (bw - 2) : (s_mm * bw / 10000);
            g_fill(x + 16 + s_px, bar_y - 3, 2, 14, T.text);
        }
    } else {
        g_text(&F_XS, x + 16, dy, "Attach lens for live DOF", T.dim);
    }
}
#else
#define snap_panel 0
#endif

/* ---------------- Focus -> Snap focus menu page ---------------- */
static void snap_changed(const item *it)
{
    (void)it;
    snap_apply();
    char msg[64];
    char *p = msg, *end = msg + sizeof(msg);
    if (!snap_on) {
        append_str(p, end, tr("Snap focus off"));
    } else {
        p = append_str(p, end, tr("Snap "));
        p = append_str(p, end, tr(SNAP_DIST_LABELS[snap_slot]));
        if (drv_state == SNAP_DRV_UNCAL) p = append_str(p, end, tr(" (calibrate first)"));
        else if (drv_state == SNAP_DRV_NOHOOK) p = append_str(p, end, tr(" (MF ready)"));
    }
    menu_toast(msg, 1800);
}

static void act_cal_record(const item *it)
{
    (void)it;
    char msg[64];
    snap_cal_record(snap_slot, msg, sizeof(msg));
    menu_toast(msg, 2000);
}

static void act_cal_clear(const item *it)
{
    (void)it;
    char msg[64];
    snap_cal_clear_lens(msg, sizeof(msg));
    menu_toast(msg, 1800);
}

const char *snap_inf_summary(const item *it)
{
    (void)it;
    if (!snap_on) return "Off";
    if (snap_slot < 0 || snap_slot >= SNAP_SLOTS) return "On";
    return SNAP_DIST_LABELS[snap_slot];
}

static const char *inf_lens(const item *it)
{
    (void)it;
    static char b[48];
    char *p = b, *end = b + sizeof(b);
    if (!st_lens_attached()) return tr("No lens");
    char key[SNAP_NAME_MAX];
    cur_lens_key(key, sizeof(key));
    int pos = st_focus_pos();
    int target = 0;
    p = append_str(p, end, tr("pos "));
    p = append_int(p, end, pos);
    if (snap_cal_get(key, snap_slot, &target)) {
        p = append_str(p, end, tr(" / cal "));
        p = append_int(p, end, target);
    } else {
        p = append_str(p, end, tr(" (uncal)"));
    }
    return b;
}

static const char *inf_dof(const item *it)
{
    (void)it;
    static char b[48];
    char *p = b, *end = b + sizeof(b);
    int fl = st_lens_wide_mm();
    int av = st_av_apex256();
    if (fl <= 0 || av <= 0) return "-";
    int dn = 0, df = 0, hyp = 0;
    snap_dof_calc(SNAP_DIST_MM[snap_slot], fl, av, &dn, &df, &hyp);
    p = fmt_dist_m(p, end, dn);
    p = append_str(p, end, "-");
    p = fmt_dist_m(p, end, df);
    if (df > 0) p = append_str(p, end, "m");
    p = append_str(p, end, " (H ");
    p = fmt_dist_m(p, end, hyp);
    p = append_str(p, end, "m)");
    return b;
}

static const char *inf_diag(const item *it)
{
    (void)it;
    static char b[48];
    char *p = b, *end = b + sizeof(b);
    p = append_str(p, end, "s"); p = append_int(p, end, (int)drv_state);
    p = append_str(p, end, " h"); p = append_int(p, end, (int)(dbg_hooks & 0x7fffu));
    p = append_str(p, end, " m"); p = append_int(p, end, dbg_mode_seen);
    p = append_str(p, end, " c"); p = append_int(p, end, (int)(dbg_sent & 0x7fffu));
    p = append_str(p, end, " e"); p = append_int(p, end, dbg_hook_err);
    return b;
}

static const item it_snap[] = {
    {"Snap focus", IT_TOGGLE, FL_EXP, IC_BOLT, &snap_on, 0,0, 0,0,0,0, snap_changed, 0, "GR-style zone focus: switches to MF and drives lens to the calibrated preset distance", 0},
    {"Snap distance", IT_CHOICE, FL_EXP, IC_STRAIGHTEN, &snap_slot, SNAP_DIST_LABELS, SNAP_SLOTS, 0,0,0,0, snap_changed, 0, "Target preset distance (assign Snap focus next to an Fn button for quick cycling)", 0},
    {"Show in live view HUD", IT_TOGGLE, 0, IC_VISIBILITY, &snap_hud, 0,0, 0,0,0,0, 0, 0, "Shows Snap distance and calculated depth-of-field range in the live-view status chip", 0},
    {"Full press snap (AFS)", IT_TOGGLE, FL_EXP, IC_SPEED, &snap_fullpress, 0,0, 0,0,0,0, snap_changed, 0, "Fast full-press in AFS bypasses AF and fires at the Snap distance (active once motor hook is enabled)", 0},
    {"Motor drive cmd", IT_CHOICE, FL_EXP, IC_SPEED, &snap_cmd, SNAP_CMD_LABELS, 4, 0,0,0,0, snap_changed, 0, "Test lens motor command protocol (0x1f+ default, 0x1f- inverted, 0x22, 0x20)", 0},
    {"Motor diag", IT_INFO, FL_LIVE, IC_INFO, 0, 0,0, 0,0,0,0, 0, 0, "s=drv_state h=hook_hits m=ip+6cd c=cmds_sent e=hook_err", inf_diag},
    {"Calibration", IT_HEADER, 0, -1, 0,0,0, 0,0,0,0, 0, 0, 0, 0},
    {"Focus position", IT_INFO, FL_LIVE, IC_LENS, 0, 0,0, 0,0,0,0, 0, 0, "Current lens stepper position vs calibrated target for the selected distance slot", inf_lens},
    {"DOF / hyperfocal", IT_INFO, FL_LIVE, IC_INFO, 0, 0,0, 0,0,0,0, 0, 0, "Estimated M4/3 sharp range (CoC 0.015 mm) at current aperture and focal length", inf_dof},
    {"Calibrate current slot", IT_ACTION, FL_EXP, IC_SAVE, 0, 0,0, 0,0,0,0, act_cal_record, 0, "Focus manually on the target distance, then press SET to save this lens's stepper position to SNAPCAL.CFG", 0},
    {"Clear lens calibration", IT_ACTION, FL_DANGER, IC_RESTART_ALT, 0, 0,0, 0,0,0,0, act_cal_clear, 0, "Removes all saved Snap Focus calibration slots for the currently attached lens", 0},
};

const page pg_snap = {
    "Snap focus", IC_BOLT, it_snap, N(it_snap), snap_panel,
    "Ricoh GR-style preset distance focus (per-lens calibration)"
};
