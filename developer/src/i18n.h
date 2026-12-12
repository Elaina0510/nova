/* i18n.h -- NOVA's languages (phase 4, i18n.c). tr(english) returns the text in the current language, or the English text. */
#pragma once
#include "plat.h"
#include "assets.h"
#define NOVA_LANG_MAX 19                 /* cfg.lang: 0 = follow the camera, 1.. = i18n.c LANGS[] (1 English) */
#define I18N_NFONTS 8                    /* glyph packs per language: F_XS F_SM F_MD F_MDB F_LG F_ROW F_XL F_S9L */
#define I18N_DIRENT 44                   /* NOVALANG.BIN directory entry: code[4], offset u32, size u32, name[32] */
const char *tr(const char *en);
const glyph *i18n_glyph(const font *f, unsigned cp, const u8 **blob);   /* a letter from the language's glyph pack, or 0 */
/* b34: the advance of cp in 1/16 px, for text that is only being measured. Non-zero only for packs whose advance is
 * constant (the Chinese one), so that laying out a screen does not pull glyphs from the card: measuring happens once
 * per band, i.e. ten times per frame, for the same characters. 0 = measure the normal way. */
int i18n_adv16(const font *f, unsigned cp);
void i18n_init(void);
void i18n_tick(void);                    /* NOVA's task: (re)load when cfg.lang or the camera language changed */
int  i18n_lang(void);                    /* LANGS index in RAM (1 = English) */
int  i18n_wanted(void);
u32  i18n_generation(void);              /* changes whenever the language changes (caches of drawn text) */
const char *i18n_lang_name(int i); int i18n_nlangs(void);
