/*
 * wavetest: which refresh gives the deepest black?  Every band is drawn black
 * (with its number in white) and refreshed with its own waveform mode /
 * temperature, after a deep INIT clear of the whole screen.
 */
#include <stdio.h>
#include "ui.h"

static const struct { int mode, temp, passes; const char *name; } t[] = {
	{ 2, -999, 1, "GC16" },
	{ 1, -999, 1, "DU" },
	{ 3, -999, 1, "mode 3" },
	{ 4, -999, 1, "mode 4" },
	{ 5, -999, 1, "mode 5" },
	{ 2, -999, 2, "GC16 x2" },
	{ 2, 10, 1, "GC16 10C" },
	{ 2, 0, 1, "GC16 0C" },
};
#define N (int)(sizeof(t) / sizeof(t[0]))

int main(void)
{
	if (ui_init() < 0)
		return 1;
	int W = ui_width(), H = ui_height(), bh = H / N;
	ui_fill((ui_rect){ 0, 0, W, H }, UI_WHITE);
	ui_refresh(1);
	for (int i = 0; i < N; i++) {
		ui_rect band = { 0, i * bh, W, bh };
		char buf[40];

		snprintf(buf, sizeof(buf), "%d", i + 1);
		ui_fill((ui_rect){ 0, band.y + 4, W, bh - 8 }, UI_BLACK);
		ui_fill((ui_rect){ 20, band.y + (bh - 80) / 2, 120, 80 }, UI_WHITE);
		ui_text_center((ui_rect){ 20, band.y + (bh - 80) / 2, 120, 80 }, buf, 2, UI_BLACK);
		ui_set_temp(t[i].temp);
		for (int p = 0; p < t[i].passes; p++)
			ui_update_mode(band, t[i].mode, 1);
		printf("%d: %s\n", i + 1, t[i].name);
	}
	ui_set_temp(-999);
	return 0;
}
