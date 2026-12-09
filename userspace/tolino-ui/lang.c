/* language database, see lang.h */
#include "lang.h"
#include "hostpath.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LANG_DIR  "/usr/local/share/tolino-ui/lang"
#define LANG_CONF "/etc/tolino-ui/language"
#define BUCKETS 256

struct entry { char *en, *tr; struct entry *next; };
static struct entry *table[BUCKETS];
static char code[16] = "en";
static int loaded;

static unsigned int hash(const char *s)
{
	unsigned int h = 5381;

	while (*s)
		h = h * 33 ^ (unsigned char)*s++;
	return h % BUCKETS;
}

static char *trim(char *s)
{
	char *e;

	while (isspace((unsigned char)*s))
		s++;
	e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = 0;
	return s;
}

/* the sequence of conversion characters: "%d km" -> "d", "%H:%M" -> "HM" */
static void placeholders(const char *s, char *out, size_t n)
{
	size_t k = 0;

	for (; *s; s++) {
		if (*s != '%')
			continue;
		s++;
		while (*s && strchr("0123456789.-+ #l", *s))
			s++;
		if (!*s)
			break;
		if (k + 1 < n)
			out[k++] = *s;
	}
	out[k] = 0;
}

static void pick_code(void)
{
	char buf[64] = "";
	FILE *f = fopen(HP(LANG_CONF), "r");
	const char *env;

	if (f) {
		if (fgets(buf, sizeof(buf), f))
			snprintf(code, sizeof(code), "%s", trim(buf));
		fclose(f);
	} else if ((env = getenv("LANG")) && *env && strcmp(env, "C") &&
		   strcmp(env, "POSIX")) {
		snprintf(code, sizeof(code), "%.2s", env);
	}
	for (char *p = code; *p; p++)
		if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-')
			*p = 0;		/* also stops at whitespace */
	if (!*code)
		strcpy(code, "en");
}

static void load(void)
{
	const char *dir = getenv("TOLINO_UI_LANG_DIR");
	char path[256], line[1024];
	FILE *f;
	int n = 0;

	loaded = 1;
	pick_code();
	if (!strcmp(code, "en"))
		return;
	snprintf(path, sizeof(path), "%s/%s.lang", dir ? dir : HP(LANG_DIR), code);
	f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "lang: no %s, using English\n", path);
		return;
	}
	while (fgets(line, sizeof(line), f)) {
		char *sep = strstr(line, " = "), *en, *tx, pa[32], pb[32];
		struct entry *e;

		if (line[0] == '#' || !sep)
			continue;
		*sep = 0;
		en = trim(line);
		tx = trim(sep + 3);
		if (!*en || !*tx)
			continue;
		placeholders(en, pa, sizeof(pa));
		placeholders(tx, pb, sizeof(pb));
		if (strcmp(pa, pb)) {
			fprintf(stderr, "lang: %s: placeholders differ, ignored: %s\n",
				path, en);
			continue;
		}
		e = malloc(sizeof(*e));
		if (!e || !(e->en = strdup(en)) || !(e->tr = strdup(tx)))
			break;
		e->next = table[hash(en)];
		table[hash(en)] = e;
		n++;
	}
	fclose(f);
	fprintf(stderr, "lang: %s, %d texts\n", code, n);
}

const char *tr(const char *en)
{
	if (!loaded)
		load();
	for (struct entry *e = table[hash(en)]; e; e = e->next)
		if (!strcmp(e->en, en))
			return e->tr;
	return en;
}

const char *lang_code(void)
{
	if (!loaded)
		load();
	return code;
}
