// SPDX-License-Identifier: GPL-2.0
/* Status bar like a phone's: label left, clock centre, battery right */
#include "status.h"
#include "hostpath.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BAT "/sys/class/power_supply/ntxec-battery/"

ui_rect status_rect(void)
{
	return (ui_rect){ 0, 0, ui_width(), STATUS_H };
}

static int read_line(const char *path, char *b, size_t n)
{
	FILE *f = fopen(HP(path), "r");

	b[0] = 0;
	if (!f)
		return -1;
	if (fgets(b, n, f))
		b[strcspn(b, "\n")] = 0;
	fclose(f);
	return 0;
}

/* battery outline 46x22 with a nub, filled to the level; returns left x */
static int draw_battery(int right, int cy, int cap, int charging)
{
	const int bw = 46, bh = 22, t = 3;
	int x = right - bw - 5, y = cy - bh / 2, inner = bw - 2 * t - 2;
	char pct[16];

	ui_frame((ui_rect){ x, y, bw, bh }, t, UI_BLACK);
	ui_fill((ui_rect){ x + bw, cy - 5, 5, 10 }, UI_BLACK);		/* nub */
	if (cap > 0)
		ui_fill((ui_rect){ x + t + 1, y + t + 1,
				   (inner * (cap > 100 ? 100 : cap) + 50) / 100,
				   bh - 2 * t - 2 }, UI_BLACK);
	if (charging) {						/* bolt */
		int bx = x - 22;
		int p[12] = { bx + 10, cy - 14, bx + 2, cy + 2, bx + 8, cy + 2,
			      bx + 5, cy + 14, bx + 14, cy - 3, bx + 8, cy - 3 };

		ui_poly_fill(p, 6, UI_BLACK);
		x = bx;
	}
	snprintf(pct, sizeof(pct), "%d%%", cap);
	x -= ui_text_width(pct, 1) + 8;
	ui_text(x, cy - 16, pct, 1, UI_BLACK);
	return x;
}

static int mic_on;

void status_set_mic(int on)
{
	mic_on = on;
}

/*
 * Microphone, about 26x34 with its right edge at right: capsule, holder
 * and stand, all filled black - the phone is listening.
 */
static void draw_mic(int right, int cy)
{
	int x = right - 26, cx = x + 13, top = cy - 17;

	/* capsule 12x20 with cut corners */
	ui_fill((ui_rect){ cx - 6, top + 2, 12, 16 }, UI_BLACK);
	ui_fill((ui_rect){ cx - 4, top, 8, 20 }, UI_BLACK);
	/* holder: U around the lower capsule */
	ui_fill((ui_rect){ cx - 11, top + 9, 3, 11 }, UI_BLACK);
	ui_fill((ui_rect){ cx + 8, top + 9, 3, 11 }, UI_BLACK);
	ui_fill((ui_rect){ cx - 9, top + 20, 18, 3 }, UI_BLACK);
	ui_fill((ui_rect){ cx - 11, top + 18, 4, 4 }, UI_BLACK);
	ui_fill((ui_rect){ cx + 7, top + 18, 4, 4 }, UI_BLACK);
	/* stand and base */
	ui_fill((ui_rect){ cx - 1, top + 23, 3, 7 }, UI_BLACK);
	ui_fill((ui_rect){ cx - 7, top + 30, 15, 3 }, UI_BLACK);
}

void status_draw(const char *label)
{
	ui_rect r = status_rect();
	int cy = STATUS_H / 2 - 2, cap;
	char clk[8], st[32], capb[16];
	time_t t = time(NULL);
	struct tm tm;

	ui_fill(r, UI_WHITE);
	if (label && *label)
		ui_text(14, cy - 16, label, 1, UI_BLACK);

	localtime_r(&t, &tm);
	strftime(clk, sizeof(clk), "%H:%M", &tm);
	ui_text((r.w - ui_text_width(clk, 1)) / 2, cy - 16, clk, 1, UI_BLACK);

	read_line(BAT "capacity", capb, sizeof(capb));
	read_line(BAT "status", st, sizeof(st));
	cap = *capb ? atoi(capb) : -1;
	{
		int left = r.w - 10;

		if (cap >= 0)
			left = draw_battery(r.w - 10, cy, cap, !strcmp(st, "Charging"));
		if (mic_on)
			draw_mic(left - 16, cy);
	}
	ui_fill((ui_rect){ 0, STATUS_H - 2, r.w, 2 }, UI_BLACK);
}
