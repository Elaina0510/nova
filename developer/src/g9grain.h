/* g9grain.h - G9G: Panasonic "Lumix" Grain Effect (G9 v2.7) as NOVA's stills grain, streamed (build 3).
 * Algorithm (map/g9-reference.md §3, this file's .c for the evidence): Gaussian noise plane -> the G9's 3x3 grain-size
 * kernel (built by G9 0x0641241a, emulated: [1 5 1; 5 40 5; 1 5 1] / 64 for size classes 0..3) -> luma add through the
 * G9 amplitude table T[n][y] (0x06411c48, bit-exact). Luma only, chroma = the original.
 * Streaming: column strips of <= G9G_STRIP pixels, a 3-row ring of raw noise, noise from a counter hash so strips join
 * seamlessly; work memory = static BSS (g9g_work_bytes()), nothing allocated during capture.
 * Hook: the Rough-Monochrome worker's blend call (0xe3b52 "bl 0xe31d2", worker 0xe36c6, task 58) -> nova_g9_blend:
 * native blend first (= the Rough result, kept as the fallback), then D = A + G9 grain. Requires grain.c's request
 * hooks (forced Rough path). Host build: -DG9G_HOST (algorithm only). */
#pragma once
#ifdef G9G_HOST
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8; typedef int i32; typedef short i16;
#else
#include "plat.h"
#endif

enum { G9G_OFF = 0, G9G_LOW = 1, G9G_STD = 2, G9G_HIGH = 3 };
#define G9G_MAXW  4800u          /* widest band accepted (GX80 L = 4592) */
#define G9G_STRIP 2400u          /* strip width: ring = 3 x (G9G_STRIP + 2) bytes */

int  g9g_sigma(int level, int cls);                  /* G9 0x0641222c table (emulated), 0 = invalid */
void g9g_kernel(int cls, int k[3]);                  /* centre, axial, diagonal weights (sum 64) = G9 0x084894e4 */
u32  g9g_work_bytes(void);
/* one band: dst = src + grain (luma). src may equal dst. Noise rows/cols indexed from the band's origin with seed.
 * Returns 0, or <0 for invalid arguments (nothing written). */
int  g9g_band(const u8 *src, u8 *dst, u32 w, u32 h, u32 stride, int level, int cls, u32 seed);
/* same as g9g_band but downsamples the noise plane by `step` (1 = native, 2 = half, 4 = quarter resolution).
 * Coarser/blockier film grain; ~step^2 fewer pixels computed (step=2 -> ~4x faster). */
int  g9g_band_step(const u8 *src, u8 *dst, u32 w, u32 h, u32 stride, int level, int cls, u32 seed, u32 step);
/* the raw noise value (before the kernel) at noise coordinates (x + 1, y + 1) of image pixel (x, y) - for references */
u32  g9g_noise_index(u32 seed, u32 nx, u32 ny);      /* 0..1023 index into the Gaussian table */
void g9g_gauss_table(int sigma, u8 *t1024);

#ifndef G9G_HOST
/* hook management (NOVA task only, never during a capture) */
int  g9g_hook_set(int level);                        /* 0 ok; <0 = bytes at 0xe3b52 not as expected (nothing changed) */
int  g9g_hook_cfg(u32 flags);                        /* extended hook config: grain level + stillfx border/date flags */
void g9g_hook_off(void);                             /* exact restore of 0xe3b52 */
int  g9g_hook_on(void);
int  nova_g9_blend(u32 *rq);
extern volatile u32 nova_g9_cfg;                     /* 0 off, 0x80000000 | level | stillfx flags */
extern volatile u32 nova_rtc_ymd;                    /* YYYYMMDD updated by NOVA task */
extern volatile u32 nova_g9_step;
void g9g_stat_flush(void);                 /* b42: write a:\\G9STAT.BIN from the idle loop (needs a G9STAT marker) */                    /* grain resolution step: 1 native, 2 half, 4 quarter */
/* [0] calls [1] bands with G9 grain [2] shots skipped: burst/backlog [3] skipped: native effect (not forced)
 * [4] bands refused (bad request) [5] last band ms [6] shots seen [7] last cls | level << 8 [8] last band seed */
extern volatile u32 nova_g9_stats[9];
#endif
