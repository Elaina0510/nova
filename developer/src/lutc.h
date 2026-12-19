/* lutc: integer maths on the camera's 9x9x9 YCbCr LUT (the table format of lut3d.h: 729 x {Y, Cb, Cr}, 6-bit node
 * values, node n of every axis sits at 8-bit code 32*n, n = 8 at 255; value v means 8-bit code 4*v, 63 = 255).
 * Freestanding, no plat.h dependency (also built on the PC by test/lut/compose_check.py). No floats, no 64-bit
 * division, every product fits in 32 bits. */
#pragma once
typedef unsigned char lu8;
#define LUT9_BYTES 2187

/* trilinear sample of table t at 8-bit YCbCr given in Q8 (code << 8); out[3] in Q8 6-bit units (v << 8) */
void lut9_sample(const lu8 *t, int yq8, int cbq8, int crq8, int out[3]);
/* out(node) = b(a(node)): the table that does "a, then b" in one pass. out may alias a (not b). */
void lut9_compose(const lu8 *a, const lu8 *b, lu8 *out);
/* dst = identity + s/100 * (src - identity) (s 0..100; 0 = identity, 100 = src); dst may alias src */
void lut9_strength(const lu8 *src, lu8 *dst, int s);
/* dst = base + s/100 * (src - base); dst may alias src or base */
void lut9_blend(const lu8 *base, const lu8 *src, lu8 *dst, int s);
void lut9_identity(lu8 *dst);
/* output Y (8-bit code, Q4: 0..4080) of t for a neutral input of 8-bit code y (0..255): the LUT's tone curve */
int  lut9_luma_q4(const lu8 *t, int y);
/* apply t to one 8-bit full-range BT.601 YCbCr pixel (previews) */
void lut9_apply_ycc(const lu8 *t, int y, int cb, int cr, int *oy, int *ocb, int *ocr);
/* in-place 8-band HSL luminance shift (-50..50 per band: R,O,Y,G,C,B,V,M) on a 9x9x9 table */
void lut9_apply_hsl_luma(lu8 *t, const int luma[8]);
