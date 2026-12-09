/* TrueType text for the tolino UI (stb_truetype); internal to ui.c */
#ifndef TOLINO_UI_FONT_H
#define TOLINO_UI_FONT_H

enum { UI_FACE_REGULAR, UI_FACE_BOLD, UI_FACES };

typedef struct {
	int w, h, xoff, yoff;	/* bitmap and its offset from the pen/baseline */
	int adv;		/* advance, 1/64 px */
	unsigned char *bm;	/* 8-bit coverage */
} ui_glyph;

int  ui_font_ready(void);	/* loads the faces once; 0 = TrueType unavailable */
int  ui_font_ascent(int face, int px);
const ui_glyph *ui_font_glyph(int face, int px, unsigned int cp);	/* NULL: no glyph */
int  ui_font_kern(int face, int px, unsigned int a, unsigned int b);	/* 1/64 px */

#endif
