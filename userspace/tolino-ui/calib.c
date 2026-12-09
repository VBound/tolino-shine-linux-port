// SPDX-License-Identifier: GPL-2.0
/* touch calibration helper: tap the cross; prints target vs. reported position */
#include "ui.h"
#include <stdio.h>

int main(void)
{
	int W, H, pts[4][2];
	ui_event ev;

	if (ui_init())
		return 1;
	W = ui_width(); H = ui_height();
	int t[4][2] = { { 80, 80 }, { W - 80, 80 }, { W - 80, H - 80 }, { 80, H - 80 } };
	ui_rect all = { 0, 0, W, H };

	for (int i = 0; i < 4; i++) {
		char buf[32];

		ui_fill(all, UI_WHITE);
		ui_fill((ui_rect){ t[i][0] - 40, t[i][1] - 3, 80, 6 }, UI_BLACK);
		ui_fill((ui_rect){ t[i][0] - 3, t[i][1] - 40, 6, 80 }, UI_BLACK);
		snprintf(buf, sizeof(buf), "Tap the cross (%d/4)", i + 1);
		ui_text_center((ui_rect){ 0, H / 2 - 40, W, 80 }, buf, 1, UI_BLACK);
		ui_update(all, UI_GC16, 1);
		ui_flush_input();
		do {
			if (ui_wait_event(&ev, 60000) <= 0)
				goto out;
		} while (ev.type != UI_EV_TOUCH || ev.value != UI_TOUCH_DOWN);
		pts[i][0] = ev.x; pts[i][1] = ev.y;
		printf("target %4d,%4d  touch %4d,%4d\n", t[i][0], t[i][1], ev.x, ev.y);
		fflush(stdout);
	}
out:
	ui_fill(all, UI_WHITE);
	ui_text_center((ui_rect){ 0, H / 2 - 40, W, 80 }, "Calibration done", 1, UI_BLACK);
	ui_update(all, UI_GC16, 1);
	(void)pts;
	ui_exit();
	return 0;
}
