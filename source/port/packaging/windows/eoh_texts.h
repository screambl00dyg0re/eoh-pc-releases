/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's languages. Its texts are written in English where they are used, inside Tr(); eoh_texts.c has the
 * others. Tn() marks a text that goes through Tr() later. */
#ifndef EOH_TEXTS_H
#define EOH_TEXTS_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { EOH_ENGLISH, EOH_SPANISH, EOH_FRENCH, EOH_ITALIAN, EOH_LANGUAGES };
#define Tn(text) text
/* The text in the language in use, or itself when there is none. */
const char *Tr(const char *english) __attribute__((format_arg(1)));
/* A finished English text whose %s are filled in already (from another program), in the language in use. */
void eoh_text_filled(const char *text, char *out, size_t size);
void eoh_texts_use(int language);
int eoh_texts_language(void);
/* The language for a code of spartanport.ini: "en", "es", "fr" or "it", Windows' own for "", English for others. */
int eoh_texts_find(const char *code);
#ifdef __cplusplus
}
#endif
#endif
