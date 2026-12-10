// SPDX-License-Identifier: GPL-2.0
/*
 * Home-key menu: a full-screen page with three entries, each opening its
 * own page:
 *
 *   Navigation      route running: back to the drive screen; phone not
 *                   connected: connect through the dongle first; no route:
 *                   destination prompt (starts the voice assistant, the
 *                   destination is spoken - the dongle cannot pass text)
 *   Telephony       call in progress; voice assistant (call by voice)
 *   Music control   cover, track, previous / play-pause / next
 *   Settings        phone, dongle (firmware, Bluetooth name); "connect phone":
 *                   instructions (the phone starts the connection - the
 *                   Tolino has no Bluetooth and the dongle cannot search);
 *                   "saved devices": the dongle's paired phones, forget one
 *
 * Commands go to tolino-carlink (drive_send); its state changes redraw the
 * open page, only the changed characters.
 */
#include "home.h"
#include "drive.h"
#include "hostpath.h"
#include "lang.h"
#include "status.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

enum { PG_MAIN, PG_SETTINGS, PG_PHONE, PG_MUSIC, PG_CONNECTING, PG_DEST,
       PG_PAIR, PG_SAVED, PG_FORGET };
enum { B_CLOSE = 1, B_BACK, B_NAV, B_SETTINGS, B_PHONE, B_MUSIC, B_ASSIST,
       B_ANSWER, B_REJECT, B_HANGUP,
       B_PREV, B_PLAY, B_NEXT, B_SPEAK, B_PAIR, B_SAVED, B_SETTINGS_BACK,
       B_DISCONNECT,
       B_SAVED_BACK, B_FORGET_YES, B_DEV0 = 100 };	/* B_DEV0 + n: n-th phone */
enum { IC_NONE, IC_PREV, IC_PLAY, IC_NEXT };

typedef struct {
	ui_rect r;
	int id, icon, scale;
	char label[64], sub[2 * DRIVE_S + 16];
} hbtn;

#define W 758
#define MAXB 8
#define MAXDEV 5		/* phones listed */
static hbtn btn[MAXB];
static int nbtn, page, pressed = -1;
static int direct;		/* opened from a home-screen field: back closes */
static int go_assist;		/* connecting for the voice assistant */
static int want_drive;		/* closed for the route: show the drive screen */

int home_menu_shows_music(void)
{
	return page == PG_MUSIC;
}

int home_menu_wants_drive(void)
{
	int w = want_drive;

	want_drive = 0;
	return w;
}

/* ---------- drawing helpers ---------- */

static const char *conn_label(const struct drive_state *s)
{
	return !strcmp(s->conn, "carplay") ? "CarPlay" :
	       !strcmp(s->conn, "androidauto") ? "Android Auto" :
	       !strcmp(s->conn, "none") ? NULL : tr("Phone");
}

/* previous (dir -1) / next (+1): triangle pointing to dir, bar at its tip */
static void skip_icon(int cx, int cy, int h, int dir, uint8_t g)
{
	int tri[] = { cx + dir * h / 3, cy, cx - dir * h / 2, cy - h / 2,
		      cx - dir * h / 2, cy + h / 2 };	/* tip towards dir */

	ui_poly_fill(tri, 3, g);
	ui_fill((ui_rect){ dir < 0 ? cx - h / 2 : cx + h / 2 - h / 6, cy - h / 2,
			   h / 6, h }, g);
}

static void btn_draw(const hbtn *b, int down)
{
	uint8_t fg = down ? UI_WHITE : UI_BLACK;
	int cx = b->r.x + b->r.w / 2, cy = b->r.y + b->r.h / 2;

	ui_fill(b->r, down ? UI_BLACK : UI_WHITE);
	ui_frame(b->r, 4, UI_BLACK);
	switch (b->icon) {
	case IC_PREV: skip_icon(cx, cy, 64, -1, fg); return;
	case IC_NEXT: skip_icon(cx, cy, 64, 1, fg); return;
	case IC_PLAY:	/* shows what a press does */
		drive_play_icon(cx, cy, 64, !drive_get()->playing, fg);
		return;
	}
	if (!*b->sub) {
		ui_text_center(b->r, b->label, b->scale, fg);
		return;
	}
	ui_text_fit(b->r.x + 30, b->r.y + 25, b->r.w - 60, b->label, b->scale, fg);
	ui_text_fit(b->r.x + 30, b->r.y + b->r.h - 55, b->r.w - 60, b->sub, 1, fg);
}

static hbtn *add(int id, ui_rect r, const char *label, int scale)
{
	hbtn *b = &btn[nbtn++];

	*b = (hbtn){ .r = r, .id = id, .scale = scale };
	snprintf(b->label, sizeof(b->label), "%s", label);
	return b;
}

static void title(const char *t)
{
	ui_text_fit(30, 72, W - 60, t, 2, UI_BLACK);
	ui_fill((ui_rect){ 30, 150, W - 60, 3 }, UI_BLACK);
}

/* small grey-free caption + big value, returns the next y */
static int field(int y, const char *caption, const char *value, const char *extra)
{
	ui_text(30, y, caption, 1, UI_BLACK);
	ui_text_fit(30, y + 40, W - 60, value, 2, UI_BLACK);
	if (extra && *extra) {
		ui_text_fit(30, y + 110, W - 60, extra, 1, UI_BLACK);
		return y + 170;
	}
	return y + 130;
}

static const char *call_text(const struct drive_state *s)
{
	return tr(s->call_state == 2 ? "Incoming call" :
		  s->call_state == 1 ? "Calling" : "On a call");
}

/* ---------- paired phones (from tolino-carlink) ---------- */

static struct dev { char addr[18], type[24], name[96]; } dev[MAXDEV];
static int ndev;

static void devices_read(void)
{
	FILE *f = fopen(HP(DRIVE_DEVICES), "r");
	char line[200];

	ndev = 0;
	if (!f)
		return;
	while (ndev < MAXDEV && fgets(line, sizeof(line), f)) {
		char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;

		if (!t2)
			continue;
		*t1 = *t2 = 0;
		t2[1 + strcspn(t2 + 1, "\n")] = 0;
		snprintf(dev[ndev].addr, sizeof(dev[ndev].addr), "%.17s", line);
		snprintf(dev[ndev].type, sizeof(dev[ndev].type), "%s", t1 + 1);
		snprintf(dev[ndev].name, sizeof(dev[ndev].name), "%s", t2 + 1);
		ndev++;
	}
	fclose(f);
}

static const char *dev_name(const char *addr)
{
	for (int i = 0; i < ndev; i++)
		if (!strcasecmp(dev[i].addr, addr))
			return dev[i].name;
	return addr;
}

/* ---------- pages ---------- */

static void page_main(const struct drive_state *s)
{
	hbtn *b;
	const char *c = conn_label(s);

	title(tr("Menu"));
	b = add(B_NAV, (ui_rect){ 30, 175, W - 60, 155 }, tr("Navigation"), 2);
	if (s->nav_active)
		snprintf(b->sub, sizeof(b->sub), "%s", *s->road ? s->road : tr("Route active"));
	else
		snprintf(b->sub, sizeof(b->sub), "%s",
			 tr(c ? "Enter destination" : "Connect to the phone"));
	b = add(B_PHONE, (ui_rect){ 30, 350, W - 60, 155 }, tr("Telephony"), 2);
	if (s->call_state)
		snprintf(b->sub, sizeof(b->sub), "%s: %s", call_text(s),
			 *s->call_name ? s->call_name : s->call_number);
	else
		snprintf(b->sub, sizeof(b->sub), "%s", tr("No active call"));
	b = add(B_MUSIC, (ui_rect){ 30, 525, W - 60, 155 }, tr("Music control"), 2);
	if (*s->title)
		snprintf(b->sub, sizeof(b->sub), "%s%s%s", s->title,
			 *s->artist ? " - " : "", s->artist);
	else
		snprintf(b->sub, sizeof(b->sub), "%s", tr("No music playing"));
	b = add(B_SETTINGS, (ui_rect){ 30, 700, W - 60, 155 }, tr("Settings"), 2);
	if (c)
		snprintf(b->sub, sizeof(b->sub), tr("Connected: %s"), c);
	else
		snprintf(b->sub, sizeof(b->sub), "%s", tr(s->dongle ? "Not connected" :
							  "Dongle not found"));
	add(B_CLOSE, (ui_rect){ 30, 885, W - 60, 110 }, tr("Close"), 2);
}

static void page_settings(const struct drive_state *s)
{
	const char *c = conn_label(s);
	char ph[160] = "", info[160] = "";
	int y = 185;

	title(tr("Settings"));
	devices_read();
	if (c) {
		/* name big; model and connection type below */
		const char *name = *s->phone_name ? s->phone_name :
				   *s->bt_addr ? dev_name(s->bt_addr) : c;
		char sub[160];

		snprintf(sub, sizeof(sub), "%s%s%s", s->phone_model,
			 *s->phone_model ? " - " : "", c);
		snprintf(ph, sizeof(ph), "%s", name);
		y = field(y, tr("Phone"), ph, strcmp(name, c) ? sub : s->phone_model);
	} else {
		y = field(y, tr("Phone"), tr("Not connected"), NULL);
	}
	if (*s->bt_name && *s->fw)
		snprintf(info, sizeof(info), tr("Bluetooth name: %s - firmware %s"),
			 s->bt_name, s->fw);
	field(y, tr("Carlinkit dongle"), tr(s->dongle ? "Connected" : "Not found"), info);
	/* connected: offer to disconnect, else how to connect */
	if (c)
		add(B_DISCONNECT, (ui_rect){ 30, 605, W - 60, 120 }, tr("Disconnect phone"), 2);
	else
		add(B_PAIR, (ui_rect){ 30, 605, W - 60, 120 }, tr("Connect phone"), 2);
	add(B_SAVED, (ui_rect){ 30, 745, W - 60, 120 }, tr("Saved devices"), 2);
	add(B_BACK, (ui_rect){ 30, 885, W - 60, 110 }, tr("Back"), 2);
}

/* pairing code from the dongle, big, with a hint; returns the next y */
static int pin_block(const struct drive_state *s, int y)
{
	if (!*s->pin)
		return y;
	ui_text(30, y, tr("Pairing code"), 1, UI_BLACK);
	ui_text_fit(30, y + 40, W - 60, s->pin, 3, UI_BLACK);
	ui_text_wrap((ui_rect){ 30, y + 140, W - 60, 64 },
		     tr("Enter or confirm this code on the phone."), 1, UI_BLACK, 2);
	return y + 220;
}

/*
 * How to connect: the phone starts it (the Tolino has no Bluetooth, the
 * dongle cannot search). Returns the y below the text.
 */
static int pair_steps(const struct drive_state *s, int y)
{
	char step[256];
	const char *name = *s->bt_name ? s->bt_name : tr("the Carlinkit dongle");

	ui_text_fit(30, y, 40, "1.", 1, UI_BLACK);
	y += 32 * ui_text_wrap((ui_rect){ 75, y, W - 105, 64 },
			       tr("Open the Bluetooth settings on the phone."), 1, UI_BLACK, 2) + 16;
	snprintf(step, sizeof(step), tr("Select \"%s\" - the first time: pair it."), name);
	ui_text_fit(30, y, 40, "2.", 1, UI_BLACK);
	y += 32 * ui_text_wrap((ui_rect){ 75, y, W - 105, 96 }, step, 1, UI_BLACK, 3) + 16;
	ui_text_fit(30, y, 40, "3.", 1, UI_BLACK);
	y += 32 * ui_text_wrap((ui_rect){ 75, y, W - 105, 96 },
			       tr("Allow Android Auto or CarPlay on the phone. Wi-Fi must be on."),
			       1, UI_BLACK, 3) + 16;
	return y;
}

static void page_pair(const struct drive_state *s)
{
	const char *c = conn_label(s);
	char ok[160];
	int y;

	title(tr("Connect phone"));
	y = pair_steps(s, 190) + 30;
	ui_fill((ui_rect){ 30, y, W - 60, 2 }, UI_BLACK);
	y += 30;
	if (!s->dongle) {
		ui_text_wrap((ui_rect){ 30, y, W - 60, 128 }, tr("Dongle not found"), 2, UI_BLACK, 2);
	} else if (c) {
		snprintf(ok, sizeof(ok), tr("Connected: %s"),
			 *s->phone_name ? s->phone_name : *s->bt_addr ? dev_name(s->bt_addr) : c);
		ui_text_wrap((ui_rect){ 30, y, W - 60, 128 }, ok, 2, UI_BLACK, 2);
	} else if (*s->pin) {
		pin_block(s, y);
	} else {
		ui_text_wrap((ui_rect){ 30, y, W - 60, 128 },
			     tr("Waiting for the phone ..."), 2, UI_BLACK, 2);
	}
	add(B_SETTINGS_BACK, (ui_rect){ 30, 885, W - 60, 110 }, tr("Back"), 2);
}

/* the phones stored on the dongle; tap one to forget it */
static char forget_addr[18], forget_name[96];

static void page_saved(const struct drive_state *s)
{
	title(tr("Saved devices"));
	devices_read();
	if (!ndev)
		ui_text_wrap((ui_rect){ 30, 200, W - 60, 128 },
			     tr("No phone saved on the dongle."), 1, UI_BLACK, 4);
	for (int i = 0; i < ndev; i++) {
		hbtn *b = add(B_DEV0 + i, (ui_rect){ 30, 180 + i * 135, W - 60, 120 },
			      dev[i].name, 1);
		const char *type = !strcmp(dev[i].type, "AndroidAuto") ? "Android Auto" :
				   *dev[i].type ? dev[i].type : tr("Phone");
		int on = !strcasecmp(dev[i].addr, s->bt_addr) && strcmp(s->conn, "none");

		snprintf(b->sub, sizeof(b->sub), "%s%s%s", type, on ? " - " : "",
			 on ? tr("connected") : "");
	}
	if (ndev)
		ui_text_center((ui_rect){ 30, 840, W - 60, 36 },
			       tr("Tap a device to forget it."), 1, UI_BLACK);
	add(B_SETTINGS_BACK, (ui_rect){ 30, 885, W - 60, 110 }, tr("Back"), 2);
}

static void page_forget(const struct drive_state *s)
{
	char q[200];

	(void)s;
	title(tr("Forget device"));
	snprintf(q, sizeof(q), tr("Forget \"%s\"?"), forget_name);
	ui_text_wrap((ui_rect){ 30, 200, W - 60, 128 }, q, 2, UI_BLACK, 2);
	ui_text_wrap((ui_rect){ 30, 360, W - 60, 160 },
		     tr("The dongle removes the pairing. To use the phone again, pair it again in the phone's Bluetooth settings."),
		     1, UI_BLACK, 5);
	add(B_FORGET_YES, (ui_rect){ 30, 745, W - 60, 120 }, tr("Forget"), 2);
	add(B_SAVED_BACK, (ui_rect){ 30, 885, W - 60, 110 }, tr("Cancel"), 2);
}

static void page_connecting(const struct drive_state *s)
{
	int y;

	title(go_assist ? tr("Voice assistant") : tr("Navigation"));
	if (!s->dongle) {
		ui_text_wrap((ui_rect){ 30, 200, W - 60, 128 }, tr("Dongle not found"), 2, UI_BLACK, 2);
		ui_text_wrap((ui_rect){ 30, 340, W - 60, 96 },
			     tr("Plug the Carlinkit dongle into the Tolino."), 1, UI_BLACK, 3);
	} else {
		ui_text_wrap((ui_rect){ 30, 190, W - 60, 128 }, tr("Connect phone"), 2, UI_BLACK, 2);
		y = pair_steps(s, 290) + 20;
		if (*s->pin)
			pin_block(s, y);
		else if (!go_assist)
			ui_text_wrap((ui_rect){ 30, y, W - 60, 96 },
				     tr("The route appears here as soon as the phone is connected."),
				     1, UI_BLACK, 3);
	}
	add(B_BACK, (ui_rect){ 30, 885, W - 60, 110 }, tr("Back"), 2);
}

static void page_dest(const struct drive_state *s)
{
	hbtn *b;

	(void)s;
	title(tr("Destination"));
	ui_text_fit(30, 200, W - 60, tr("Say the destination"), 2, UI_BLACK);
	ui_text_wrap((ui_rect){ 30, 290, W - 60, 160 },
		     tr("The voice assistant of the phone is listening. Say for example: \"Navigate to the main station\"."),
		     1, UI_BLACK, 5);
	b = add(B_SPEAK, (ui_rect){ 30, 560, W - 60, 160 }, tr("Speak again"), 2);
	snprintf(b->sub, sizeof(b->sub), "%s", tr("Starts the voice assistant"));
	ui_text_wrap((ui_rect){ 30, 750, W - 60, 96 },
		     tr("The route appears here as soon as the phone starts it."), 1, UI_BLACK, 3);
	add(B_BACK, (ui_rect){ 30, 885, W - 60, 110 }, tr("Back"), 2);
}

static void page_phone(const struct drive_state *s)
{
	hbtn *b;

	title(tr("Telephony"));
	if (s->call_state) {
		ui_text(30, 190, call_text(s), 1, UI_BLACK);
		ui_text_wrap((ui_rect){ 30, 240, W - 60, 128 },
			     *s->call_name ? s->call_name : s->call_number, 2, UI_BLACK, 2);
		if (*s->call_name && *s->call_number)
			ui_text_fit(30, 380, W - 60, s->call_number, 1, UI_BLACK);
	} else {
		ui_text_fit(30, 220, W - 60, tr("No active call"), 2, UI_BLACK);
	}
	if (s->call_state == 2) {		/* ringing */
		add(B_ANSWER, (ui_rect){ 30, 470, (W - 80) / 2, 160 }, tr("Answer"), 2);
		add(B_REJECT, (ui_rect){ 50 + (W - 80) / 2, 470, (W - 80) / 2, 160 },
		    tr("Reject"), 2);
	} else if (s->call_state) {
		add(B_HANGUP, (ui_rect){ 30, 470, W - 60, 160 }, tr("Hang up"), 2);
	} else {
		b = add(B_ASSIST, (ui_rect){ 30, 470, W - 60, 190 }, tr("Voice assistant"), 2);
		snprintf(b->sub, sizeof(b->sub), "%s", tr("Call by voice command"));
	}
	add(B_BACK, (ui_rect){ 30, 885, W - 60, 110 }, tr("Back"), 2);
}

static void page_music(const struct drive_state *s)
{
	ui_image cover;
	int tx = 30, tw = W - 60, y = 185;

	title(tr("Music control"));
	if (!*s->title && !*s->artist) {
		ui_text_fit(30, 220, W - 60, tr("No music playing"), 2, UI_BLACK);
	} else {
		if (s->cover_ver > 0 &&
		    ui_image_load_file(&cover, HP(DRIVE_COVER), 300, 300) == 0) {
			ui_blit(&cover, 30, y + (300 - cover.h) / 2);
			ui_image_free(&cover);
			tx = 360;
			tw = W - 30 - tx;
		}
		y += 32 * ui_text_wrap((ui_rect){ tx, y, tw, 128 }, s->title, 1, UI_BLACK, 4);
		y += 16;
		y += 32 * ui_text_wrap((ui_rect){ tx, y, tw, 64 }, s->artist, 1, UI_BLACK, 2);
		y += 16;
		y += 32 * ui_text_wrap((ui_rect){ tx, y, tw, 64 }, s->album, 1, UI_BLACK, 2);
		if (*s->media_app)
			ui_text_fit(tx, y + 16, tw, s->media_app, 1, UI_BLACK);
	}
	btn[nbtn++] = (hbtn){ .r = { 30, 560, 210, 200 }, .id = B_PREV, .icon = IC_PREV };
	btn[nbtn++] = (hbtn){ .r = { 274, 560, 210, 200 }, .id = B_PLAY, .icon = IC_PLAY };
	btn[nbtn++] = (hbtn){ .r = { 518, 560, 210, 200 }, .id = B_NEXT, .icon = IC_NEXT };
	{
		int pos = drive_song_pos(s);
		char line[96], a[12], b[12];

		if (pos >= 0 && *s->title) {
			drive_progress_draw((ui_rect){ 30, 520, W - 60, 16 }, s);
			drive_fmt_time(pos, a, sizeof(a));
			drive_fmt_time(s->song_ms, b, sizeof(b));
			snprintf(line, sizeof(line), "%s  -  %s / %s",
				 tr(s->playing ? "Playing" : "Paused"), a, b);
		} else {
			snprintf(line, sizeof(line), "%s", tr(s->playing ? "Playing" : "Paused"));
		}
		ui_text_center((ui_rect){ 30, 780, W - 60, 40 }, line, 1, UI_BLACK);
	}
	add(B_BACK, (ui_rect){ 30, 885, W - 60, 110 }, tr("Back"), 2);
}

/* the whole page into the framebuffer (no panel update) */
static void page_draw(void)
{
	const struct drive_state *s = drive_get();

	ui_fill((ui_rect){ 0, 0, W, ui_height() }, UI_WHITE);
	status_draw(conn_label(s));
	nbtn = 0;
	pressed = -1;
	switch (page) {
	case PG_MAIN:  page_main(s);  break;
	case PG_SETTINGS: page_settings(s); break;
	case PG_CONNECTING: page_connecting(s); break;
	case PG_DEST:  page_dest(s);  break;
	case PG_PAIR:  page_pair(s);  break;
	case PG_SAVED: page_saved(s); break;
	case PG_FORGET: page_forget(s); break;
	case PG_PHONE: page_phone(s); break;
	case PG_MUSIC: page_music(s); break;
	}
	for (int i = 0; i < nbtn; i++)
		btn_draw(&btn[i], 0);
}

static void page_show(int p)
{
	page = p;
	page_draw();
	ui_refresh(0);		/* new page: one clean flash */
}

/* Navigation pressed (or the phone state changed on a navigation page) */
static int nav_step(int from_button)
{
	const struct drive_state *s = drive_get();

	if (s->nav_active && strcmp(s->conn, "none")) {
		want_drive = 1;
		return 1;			/* close: drive screen */
	}
	if (strcmp(s->conn, "none")) {		/* connected, no route */
		if (page != PG_DEST) {
			page_show(PG_DEST);
			drive_send("assistant");
		}
		return 0;
	}
	if (from_button || page != PG_CONNECTING) {
		drive_send("connect");
		page_show(PG_CONNECTING);
	}
	return 0;
}

/* ---------- API ---------- */

void home_menu_open(ui_overlay *ov)
{
	direct = go_assist = 0;
	ui_overlay_open(ov, (ui_rect){ 0, 0, ui_width(), ui_height() });
	page_show(PG_MAIN);
}

int home_menu_open_at(ui_overlay *ov, int go)
{
	const struct drive_state *s = drive_get();

	if (go == HOME_GO_ASSIST && strcmp(s->conn, "none")) {
		drive_send("assistant");	/* phone there: nothing to show */
		return 1;
	}
	direct = 1;
	go_assist = go == HOME_GO_ASSIST;
	ui_overlay_open(ov, (ui_rect){ 0, 0, ui_width(), ui_height() });
	switch (go) {
	case HOME_GO_NAV:
		page = PG_MAIN;
		return nav_step(1);
	case HOME_GO_ASSIST:
		drive_send("connect");
		page_show(PG_CONNECTING);
		return 0;
	case HOME_GO_MUSIC:    page_show(PG_MUSIC);    return 0;
	case HOME_GO_PAIR:     page_show(PG_PAIR);     return 0;
	case HOME_GO_PHONE:    page_show(PG_PHONE);    return 0;
	default:               page_show(PG_SETTINGS); return 0;
	}
}

/* ---------- home screen fields ---------- */

#define LOGO_R	150		/* lines stop this far from the centre */
static const ui_rect HS_SETTINGS = { 279, 950, 200, 58 };

/*
 * centred text, wrapped at spaces into up to max lines; returns lines used
 * (draw 0: only count them)
 */
static int center_wrap(ui_rect r, const char *t, int scale, int max, int draw)
{
	char line[200], rest[400];
	int n = 0, lh = ui_text_height(scale) + 6;

	snprintf(rest, sizeof(rest), "%s", t);
	while (*rest && n < max) {
		char *p = rest, *cut = NULL;

		/* longest prefix ending at a space that fits */
		for (char *q = rest; ; q++) {
			if (*q == ' ' || !*q) {
				snprintf(line, sizeof(line), "%.*s", (int)(q - rest), rest);
				if (ui_text_width(line, scale) > r.w && cut)
					break;
				cut = q;
				if (!*q)
					break;
			}
		}
		snprintf(line, sizeof(line), "%.*s", (int)(cut - p), p);
		if (draw)
			ui_text_center((ui_rect){ r.x, r.y + n * lh, r.w, lh }, line, scale,
				       UI_BLACK);
		n++;
		memmove(rest, *cut ? cut + 1 : cut, strlen(*cut ? cut + 1 : cut) + 1);
	}
	return n;
}

/*
 * Field: label (big; a '|' in the translation marks where a long word may
 * break, e.g. "Sprach-|assistent") centred vertically in q; a status
 * (music playing, route, call) goes below it.
 */
#define LABEL_H 66
#define SUB_GAP 14

static void hs_field(ui_rect q, const char *label, const char *sub)
{
	char l1[64], *bar;
	int lines = 1, h, y;
	ui_rect sr = { q.x + 20, 0, q.w - 40, 0 };

	snprintf(l1, sizeof(l1), "%s", label);
	bar = strchr(l1, '|');
	if (bar && ui_text_width(label, 2) > q.w - 30) {
		*bar = 0;
		lines = 2;
	} else if (bar) {		/* fits: no break, drop the marker */
		memmove(bar, bar + 1, strlen(bar));
		bar = NULL;
	}
	/* the title sits on the quadrant's centre, the status line below it */
	h = lines * LABEL_H;
	y = q.y + (q.h - h) / 2;	/* the title stays put; a status goes below */
	ui_text_center((ui_rect){ q.x, y, q.w, LABEL_H }, l1, 2, UI_BLACK);
	if (lines == 2)
		ui_text_center((ui_rect){ q.x, y + LABEL_H, q.w, LABEL_H }, bar + 1, 2, UI_BLACK);
	if (sub && *sub) {
		sr.y = y + lines * LABEL_H + SUB_GAP;
		center_wrap(sr, sub, 1, 2, 1);
	}
}

void home_screen_draw(void)
{
	const struct drive_state *s = drive_get();
	int cx = W / 2, cy = ui_height() / 2, top = STATUS_H + 20, bot = HS_SETTINGS.y - 20;
	char nav_sub[DRIVE_S + 32] = "", call_sub[DRIVE_S + 64] = "";

	/* cross of lines, open around the logo */
	ui_fill((ui_rect){ cx - 1, top, 3, cy - LOGO_R - top }, UI_BLACK);
	ui_fill((ui_rect){ cx - 1, cy + LOGO_R, 3, bot - cy - LOGO_R }, UI_BLACK);
	ui_fill((ui_rect){ 20, cy - 1, cx - LOGO_R - 20, 3 }, UI_BLACK);
	ui_fill((ui_rect){ cx + LOGO_R, cy - 1, W - 20 - cx - LOGO_R, 3 }, UI_BLACK);

	/* status only while something is going on */
	if (s->nav_active)
		snprintf(nav_sub, sizeof(nav_sub), "%s", *s->road ? s->road : tr("Route active"));
	if (s->call_state)
		snprintf(call_sub, sizeof(call_sub), "%s%s%s", call_text(s),
			 *s->call_name || *s->call_number ? ": " : "",
			 *s->call_name ? s->call_name : s->call_number);

	/*
	 * titles centred between the status bar line and the centre line (top)
	 * and between the centre line and the bottom of the screen (bottom)
	 */
	{
		ui_rect tq = { 0, STATUS_H, cx, cy - STATUS_H };
		ui_rect bq = { 0, cy, cx, ui_height() - cy };

		hs_field(tq, tr("Navigation"), nav_sub);
		hs_field((ui_rect){ cx, tq.y, W - cx, tq.h }, tr("Music"),
			 s->playing || *s->title ? s->title : "");
		hs_field(bq, tr("Telephony"), call_sub);
		hs_field((ui_rect){ cx, bq.y, W - cx, bq.h }, tr("Assistant"), NULL);
	}

	ui_fill(HS_SETTINGS, UI_WHITE);
	ui_frame(HS_SETTINGS, 3, UI_BLACK);
	ui_text_center(HS_SETTINGS, tr("Settings"), 1, UI_BLACK);
}

int home_screen_hit(int x, int y)
{
	int cx = W / 2, cy = ui_height() / 2;

	if (ui_hit((ui_rect){ HS_SETTINGS.x - 20, HS_SETTINGS.y - 15,
			      HS_SETTINGS.w + 40, HS_SETTINGS.h + 30 }, x, y))
		return HOME_GO_SETTINGS;
	if (y < STATUS_H || y >= HS_SETTINGS.y - 15)
		return 0;
	/* the logo itself is not a field */
	if ((x - cx) * (x - cx) + (y - cy) * (y - cy) < 120 * 120)
		return 0;
	if (y < cy)
		return x < cx ? HOME_GO_NAV : HOME_GO_MUSIC;
	return x < cx ? HOME_GO_PHONE : HOME_GO_ASSIST;
}

int home_menu_changed(void)
{
	ui_snap snap;

	/* navigation pages move on by themselves: connected -> destination,
	 * route started -> drive screen */
	if (page == PG_CONNECTING && go_assist && strcmp(drive_get()->conn, "none")) {
		go_assist = 0;			/* connected: start the assistant */
		drive_send("assistant");
		return 1;
	}
	if (page == PG_CONNECTING || page == PG_DEST) {
		const struct drive_state *s = drive_get();
		int want = s->nav_active || (page == PG_CONNECTING && strcmp(s->conn, "none"));

		if (want)
			return nav_step(0);
	}

	ui_snap_take(&snap, (ui_rect){ 0, 0, ui_width(), ui_height() });
	page_draw();
	ui_update_changed(&snap, 0);
	if (ui_ghost_count() >= 20)
		ui_refresh(0);
	return 0;
}

int home_menu_touch(const ui_event *ev)
{
	if (ev->value == UI_TOUCH_DOWN) {
		pressed = -1;
		for (int i = 0; i < nbtn; i++)
			if (ui_hit(btn[i].r, ev->x, ev->y)) {
				pressed = i;
				btn_draw(&btn[i], 1);
				ui_update(btn[i].r, UI_DU, 0);
			}
		return 0;
	}
	if (ev->value != UI_TOUCH_UP || pressed < 0)
		return 0;
	{
		hbtn *b = &btn[pressed];
		int id = b->id, hit = ui_hit(b->r, ev->x, ev->y);

		pressed = -1;
		btn_draw(b, 0);
		ui_update_clean(b->r, 0);
		if (!hit)
			return 0;
		switch (id) {
		case B_CLOSE:
			return 1;
		case B_NAV:
			return nav_step(1);
		case B_SPEAK: drive_send("assistant"); break;
		case B_DISCONNECT:
			drive_send("disconnect");	/* the page follows the state */
			break;
		case B_PAIR:
			drive_send("connect");
			page_show(PG_PAIR);
			break;
		case B_SAVED: page_show(PG_SAVED); break;
		case B_SAVED_BACK: page_show(PG_SAVED); break;
		case B_SETTINGS_BACK: page_show(PG_SETTINGS); break;
		case B_FORGET_YES:
			if (*forget_addr) {
				char cmd[32];

				snprintf(cmd, sizeof(cmd), "forget %s", forget_addr);
				drive_send(cmd);
			}
			forget_addr[0] = 0;
			page_show(PG_SAVED);
			break;
		case B_BACK:
			if (direct)	/* opened from the home screen */
				return 1;
			page_show(PG_MAIN);
			break;
		case B_SETTINGS: page_show(PG_SETTINGS); break;
		case B_PHONE: page_show(PG_PHONE); break;
		case B_MUSIC: page_show(PG_MUSIC); break;
		case B_ASSIST: drive_send("assistant"); break;
		case B_ANSWER: drive_send("answer"); break;
		case B_REJECT:
		case B_HANGUP: drive_send("hangup"); break;
		case B_PREV:  drive_send("prev");  break;
		case B_NEXT:  drive_send("next");  break;
		case B_PLAY:  drive_send("playpause"); break;
		default:
			if (id >= B_DEV0 && id < B_DEV0 + ndev) {	/* saved list */
				snprintf(forget_addr, sizeof(forget_addr), "%s",
					 dev[id - B_DEV0].addr);
				snprintf(forget_name, sizeof(forget_name), "%s",
					 dev[id - B_DEV0].name);
				page_show(PG_FORGET);
			}
		}
	}
	return 0;
}
