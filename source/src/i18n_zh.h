/* R8.150 Simplified Chinese display layer - runtime (card-loaded) assets.
 *
 * The translation table is no longer linked into autoexec.bin: it lives in
 * ML/ZH/I18N.BIN and is loaded once into the heap by zh_i18n_load(), called
 * from _load_fonts() after the RBF fonts.  Missing/corrupt file -> ml_tr()
 * returns the original English pointer (safe English fallback).
 */
#ifndef I18N_ZH_H
#define I18N_ZH_H

#define ZH_I18N_PATH "ML/ZH/I18N.BIN"

/* Load + validate ML/ZH/I18N.BIN.  Returns 1 on success; idempotent. */
extern int zh_i18n_load(void);

/* Look up a Chinese display string by its exact original English string.
 * Returns the original pointer when untranslated or when the asset failed
 * to load (English fallback). */
extern const char* ml_tr(const char* en);

/* Remove an incomplete UTF-8 sequence from the tail of a buffer that
 * was truncated by bounded appends (keeps display valid after clipping). */
extern void zh_trim_utf8_tail(char* s);

/* Set by _load_fonts() once RBF + CJK font + I18N assets are usable. */
extern int zh_ui_ready;

#endif
