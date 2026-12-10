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

static int mic_on, speak_on;

void status_set_icons(int mic, int speak)
{
	mic_on = mic;
	speak_on = speak;
}

/*
 * Symbols in the battery's style: 3 px black outlines, about 22 px high.
 * Each takes the right edge and returns its left edge.
 */

/* microphone: capsule outline, a U below it, a short stand (24 px high) */
static int draw_mic(int right, int cy)
{
	const int t = 3, r = 7;
	int cx = right - 13, top = cy - 13;

	/* U: lower half of a ring around the capsule */
	ui_ring(cx, top + 11, 12, t, UI_BLACK);
	ui_fill((ui_rect){ cx - 13, top - 2, 27, 13 }, UI_WHITE);
	/* capsule 14x17: two discs and the part between, then hollowed */
	ui_disc(cx, top + r, r, UI_BLACK);
	ui_disc(cx, top + 10, r, UI_BLACK);
	ui_fill((ui_rect){ cx - r, top + r, 2 * r + 1, 3 }, UI_BLACK);
	ui_disc(cx, top + r, r - t, UI_WHITE);
	ui_disc(cx, top + 10, r - t, UI_WHITE);
	ui_fill((ui_rect){ cx - r + t, top + r, 2 * (r - t) + 1, 3 }, UI_WHITE);
	/* stand */
	ui_fill((ui_rect){ cx - 1, top + 23, t, 4 }, UI_BLACK);
	return cx - 13;
}

/* speaker: box and cone outline, one sound wave (24 px high) */
static int draw_speaker(int right, int cy)
{
	const int t = 3;
	int x = right - 30;
	int cone[8] = { x + 9, cy - 5, x + 19, cy - 12, x + 19, cy + 12, x + 9, cy + 5 };
	int hole[8] = { x + 9, cy - 2, x + 16, cy - 7, x + 16, cy + 7, x + 9, cy + 2 };

	/* wave: part of a ring right of the cone */
	ui_ring(x + 17, cy, 12, t, UI_BLACK);
	ui_fill((ui_rect){ x, cy - 13, 24, 27 }, UI_WHITE);
	/* box + cone outline */
	ui_fill((ui_rect){ x, cy - 5, 10, 11 }, UI_BLACK);
	ui_poly_fill(cone, 4, UI_BLACK);
	ui_fill((ui_rect){ x + t, cy - 5 + t, 10 - t, 11 - 2 * t }, UI_WHITE);
	ui_poly_fill(hole, 4, UI_WHITE);
	return x;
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
			left = draw_mic(left - 14, cy);
		if (speak_on)
			draw_speaker(left - 14, cy);
	}
	ui_fill((ui_rect){ 0, STATUS_H - 2, r.w, 2 }, UI_BLACK);
}
