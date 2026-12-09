/*
 * Language database: tr("English text") returns the translation from
 * /usr/local/share/tolino-ui/lang/<code>.lang, or the English text itself.
 *
 * Language code: first word of /etc/tolino-ui/language, else $LANG
 * ("de_DE.UTF-8" -> "de"), else English. $TOLINO_UI_LANG_DIR overrides the
 * directory. File format: UTF-8, one "English = Translation" per line,
 * '#' comments; printf/strftime placeholders (%d, %s, %H, %%) must match
 * the English text in number and order, otherwise the line is ignored.
 */
#ifndef TOLINO_LANG_H
#define TOLINO_LANG_H

const char *tr(const char *en);
const char *lang_code(void);	/* "de", "en", ... */

#endif
