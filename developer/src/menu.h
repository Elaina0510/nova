#pragma once
#include "gfx.h"
enum { IT_TOGGLE, IT_CHOICE, IT_INT, IT_ACTION, IT_SUB, IT_INFO, IT_HEADER };
enum { FL_EXP = 1, FL_RESEARCH = 2, FL_DANGER = 4, FL_LIVE = 8, FL_NEW = 16 };   /* experimental / not implemented yet / risky (asks first) / applies immediately */
struct page;
typedef struct item {
    const char *label; u8 type, flags; i16 icon;
    int *val; const char *const *choices; int nch; int min, max, step; const char *unit;
    void (*changed)(const struct item *); const struct page *sub; const char *help;
    const char *(*info)(const struct item *);                      /* dynamic value text for IT_INFO / IT_ACTION */
} item;
typedef struct page { const char *title; i16 icon; const item *items; int n; void (*side)(const struct page *, int sel, int x, int y, int w, int h);
                      const char *sub; } page;               /* sub: optional subtitle under the page title (added; may be left out) */
typedef struct { u32 bg, rail, row, row_sel, text, dim, accent, accent_text, warn, ok, line; } theme;
extern theme T;
void menu_init(const page *const *tabs, int ntabs);
void menu_open(void); void menu_close(void); int menu_is_open(void);
void menu_open_classic(void);                          /* S9 (build 3): NOVA's own menu even when the S9 style is on (held MENU) */
void menu_key(u32 pressed_mask, u32 held_mask);        /* newly pressed keys / all held keys (for repeat) */
void menu_tick(u32 now_ms);                            /* once per frame */
int  menu_animating(void);
void menu_draw(void);                                  /* renders the current band; call once per band */
void menu_toast(const char *msg, u32 ms);
void menu_goto_tab(int t);
int  menu_compact(void);                                 /* peek mode: one line, picture visible */
int  menu_dirty_top(void);                             /* b31: first row that may have changed this frame (0 = all) */
void menu_touch(int x, int y, int state);               /* LCD coordinates 720x480; 1 press, 3 move, 2 release */
void menu_run_app(void (*draw)(int x, int y, int w, int h, u32 now), int (*key)(u32 pressed));   /* key returns 0 to exit */
int  fmt_int(char *d, int v); int fmt_hex(char *d, u32 v, int digits);
/* s_cat appends to a char array and never writes past it (a cut keeps whole UTF-8 characters); texts come from the language
 * pack and from names on the card, so their length is not NOVA's to choose. It does not compile for a pointer: use s_catn
 * with the end of the buffer there. s_cat_raw has no limit: only for text of a known length. */
char *s_catn(char *d, const char *s, const char *end); char *s_cat_raw(char *d, const char *s);
#define s_cat(d, s) s_catn((d), (s), (d) + sizeof(d) + 0 * sizeof(char[__builtin_types_compatible_p(__typeof__(d), char *) ? -1 : 1]))
/* added by the restyle */
extern int ui_lut_strength;                              /* Live LUT strength 0..100 (shown and previewed; feat.c should blend the table by it) */
extern int menu_smooth;                                  /* kept for compatibility (animations are always on now) */
/* test entry points (emu.py): -1 closed, else screen | depth << 8 | peek << 12; select a row / film by label */
extern int menu_touch_on;                                /* touch pass: Interface > Touch control (1 by default); the touch hook itself stays installed (cfg.touch) */
void menu_set_touch_mode(int on);                        /* touch pass: the simulator shows a screen as after a touch (no key hints) */
int menu_test_screen(void); int menu_test_sel(void); int menu_test_select(const char *label); int menu_test_row_y(int i);
/* S9: added for the S9-style menu (s9menu.c) */
const page *const *menu_pages(int *n);                   /* the pages.c tabs given to menu_init */
void menu_delegate(int what, const page *pg, void (*ret)(int closed));   /* open a NOVA screen for the S9 menu: 0 film shelf, 1 Real Time LUT, 2 page pg; ret(0) on back, ret(1) when closed */
int pages_is_hsl(const page *p);                         /* 0 = Hue, 1 = Sat, 2 = Lum, -1 = not an HSL subpage */
const page *pages_hsl_page(int mode);                    /* 0..2 -> pg_mixh / pg_mixs / pg_mixl */
