/*
 * TrueType faces for the UI: Montserrat Medium (normal text) and SemiBold
 * (large text), rasterised with stb_truetype and cached per glyph and size.
 * Fonts: $TOLINO_UI_FONTS or /usr/local/share/tolino-ui/fonts.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb_truetype.h"
#pragma GCC diagnostic pop

#include "ui_font.h"
#include "hostpath.h"

#define FONT_DIR "/usr/local/share/tolino-ui/fonts"
static const char *const face_file[UI_FACES] = {
	"Montserrat-Medium.ttf", "Montserrat-SemiBold.ttf",
};

static struct { stbtt_fontinfo info; unsigned char *data; int ok; } faces[UI_FACES];
static int loaded, usable;

static unsigned char *read_file(const char *path)
{
	FILE *f = fopen(path, "rb");
	unsigned char *buf = NULL;
	long n;

	if (!f)
		return NULL;
	if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && n < (8 << 20) &&
	    fseek(f, 0, SEEK_SET) == 0 && (buf = malloc(n)) &&
	    fread(buf, 1, n, f) != (size_t)n) {
		free(buf);
		buf = NULL;
	}
	fclose(f);
	return buf;
}

int ui_font_ready(void)
{
	const char *dir = getenv("TOLINO_UI_FONTS");
	char path[512];

	if (loaded)
		return usable;
	loaded = 1;
	if (!dir)
		dir = HP(FONT_DIR);
	for (int i = 0; i < UI_FACES; i++) {
		snprintf(path, sizeof(path), "%s/%s", dir, face_file[i]);
		faces[i].data = read_file(path);
		faces[i].ok = faces[i].data &&
			stbtt_InitFont(&faces[i].info, faces[i].data,
				       stbtt_GetFontOffsetForIndex(faces[i].data, 0));
		if (!faces[i].ok)
			fprintf(stderr, "ui: no font %s (using the built-in font)\n", path);
	}
	if (!faces[UI_FACE_BOLD].ok && faces[UI_FACE_REGULAR].ok)
		faces[UI_FACE_BOLD] = faces[UI_FACE_REGULAR];
	if (!faces[UI_FACE_REGULAR].ok && faces[UI_FACE_BOLD].ok)
		faces[UI_FACE_REGULAR] = faces[UI_FACE_BOLD];
	usable = faces[UI_FACE_REGULAR].ok;
	return usable;
}

static float scale_of(int face, int px)
{
	return stbtt_ScaleForMappingEmToPixels(&faces[face].info, px);
}

int ui_font_ascent(int face, int px)
{
	int asc, desc, gap;

	stbtt_GetFontVMetrics(&faces[face].info, &asc, &desc, &gap);
	return (int)(asc * scale_of(face, px) + 0.5f);
}

int ui_font_kern(int face, int px, unsigned int a, unsigned int b)
{
	int k = stbtt_GetCodepointKernAdvance(&faces[face].info, a, b);

	return (int)(k * scale_of(face, px) * 64);
}

/* glyph cache: direct-mapped, a collision just re-rasterises */
#define CACHE 1024
static struct { int face, px; unsigned int cp; int valid, missing; ui_glyph g; } cache[CACHE];

const ui_glyph *ui_font_glyph(int face, int px, unsigned int cp)
{
	unsigned int h = (cp * 2654435761u ^ (unsigned)px * 40503u ^ (unsigned)face) % CACHE;
	stbtt_fontinfo *fi = &faces[face].info;
	int gi, adv, lsb;
	float sc;

	if (cache[h].valid && cache[h].face == face && cache[h].px == px &&
	    cache[h].cp == cp)
		return cache[h].missing ? NULL : &cache[h].g;
	if (cache[h].valid)
		stbtt_FreeBitmap(cache[h].g.bm, NULL);
	memset(&cache[h], 0, sizeof(cache[h]));
	cache[h].valid = 1;
	cache[h].face = face;
	cache[h].px = px;
	cache[h].cp = cp;

	gi = stbtt_FindGlyphIndex(fi, cp);
	if (!gi && cp != ' ') {
		cache[h].missing = 1;
		return NULL;
	}
	sc = scale_of(face, px);
	stbtt_GetGlyphHMetrics(fi, gi, &adv, &lsb);
	cache[h].g.adv = (int)(adv * sc * 64 + 0.5f);
	cache[h].g.bm = stbtt_GetGlyphBitmap(fi, sc, sc, gi, &cache[h].g.w,
					     &cache[h].g.h, &cache[h].g.xoff,
					     &cache[h].g.yoff);
	return &cache[h].g;
}
