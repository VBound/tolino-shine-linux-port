// SPDX-License-Identifier: GPL-2.0
/*
 * Drive screen: navigation, music and calls from tolino-carlink.
 *
 * tolino-carlink writes /run/tolino-carlink/state (key=value) and pings
 * /run/tolino-ui.sock; drive_update() re-reads the state and redraws only
 * the areas that changed (distance alone: fast DU update).
 *
 *   0..48     status bar: CarPlay / Android Auto, clock, battery
 *   60..600   navigation: manoeuvre symbol, distance, instruction, road,
 *             destination line
 *   610..1024 music: cover, title, artist, album, app/state
 *   call      banner over the music area while a call is active
 */
#include "drive.h"
#include "hostpath.h"
#include "lang.h"
#include "status.h"
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define STATE_FILE "/run/tolino-carlink/state"
#define TURN_PNG   "/run/tolino-carlink/turn.png"
#define COVER_JPG  DRIVE_COVER

static struct drive_state cur, shown;
static int have_shown;

/* ---------- state file ---------- */

static void kv_set(struct drive_state *s, const char *k, const char *v)
{
#define STR(f) if (!strcmp(k, #f)) { snprintf(s->f, sizeof(s->f), "%s", v); return; }
#define NUM(f, name) if (!strcmp(k, name)) { s->f = atoi(v); return; }
	STR(conn) STR(maneuver) STR(arrow) STR(road) STR(dest) STR(nav_app)
	STR(title) STR(artist) STR(album) STR(media_app) STR(call_name)
	STR(call_number) STR(fw) STR(bt_addr) STR(bt_connecting) STR(bt_name)
	NUM(dev_ver, "dev_ver")
	NUM(dongle, "dongle") NUM(nav_active, "nav_active") NUM(exit_no, "exit") NUM(dist_m, "dist_m")
	NUM(turn_s, "turn_s") NUM(dest_m, "dest_m") NUM(dest_s, "dest_s")
	NUM(icon_ver, "icon_ver") NUM(playing, "playing")
	NUM(cover_ver, "cover_ver") NUM(call_state, "call_state")
	NUM(call_dir, "call_dir") NUM(mic, "mic") NUM(nav_speak, "nav_speak")
	STR(phone_model) STR(phone_name) STR(pin)
	NUM(song_ms, "song_ms") NUM(pos_ms, "pos_ms")
	if (!strcmp(k, "pos_at")) { s->pos_at = atoll(v); return; }
#undef STR
#undef NUM
}

static int state_read(struct drive_state *s)
{
	FILE *f = fopen(HP(STATE_FILE), "r");
	char line[512];

	memset(s, 0, sizeof(*s));
	strcpy(s->conn, "none");
	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '='), *nl = strchr(line, '\n');

		if (nl)
			*nl = 0;
		if (!eq)
			continue;
		*eq = 0;
		kv_set(s, line, eq + 1);
	}
	fclose(f);
	return 0;
}

/* ---------- socket ---------- */

static int sock = -1;

int drive_init(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };

	sock = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (sock < 0)
		return -1;
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", HP(DRIVE_SOCK));
	unlink(a.sun_path);
	if (bind(sock, (struct sockaddr *)&a, sizeof(a)) < 0) {
		close(sock);
		sock = -1;
		return -1;
	}
	state_read(&cur);
	return sock;
}

int drive_drain(void)
{
	char b[64];
	ssize_t n;
	int cmd = 0;

	while (sock >= 0 && (n = recv(sock, b, sizeof(b) - 1, 0)) > 0) {
		b[n] = 0;
		if (!strcmp(b, "suspend"))
			cmd = DRIVE_CMD_SUSPEND;
		else if (!strcmp(b, "reboot"))
			cmd = DRIVE_CMD_REBOOT;
		else if (!strcmp(b, "poweroff"))
			cmd = DRIVE_CMD_POWEROFF;
		else if (!strcmp(b, "home"))
			cmd = DRIVE_CMD_HOME;
	}
	return cmd;
}

const struct drive_state *drive_get(void)
{
	return &cur;
}

void drive_send(const char *cmd)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	if (fd < 0)
		return;
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", HP(DRIVE_CMD_SOCK));
	sendto(fd, cmd, strlen(cmd), MSG_DONTWAIT, (struct sockaddr *)&a, sizeof(a));
	close(fd);
}

void drive_play_icon(int cx, int cy, int h, int playing, unsigned char gray)
{
	if (playing) {			/* play triangle */
		int tri[] = { cx - h * 2 / 5, cy - h / 2, cx - h * 2 / 5, cy + h / 2,
			      cx + h / 2, cy };

		ui_poly_fill(tri, 3, gray);
	} else {			/* pause bars */
		ui_fill((ui_rect){ cx - h * 2 / 5, cy - h / 2, h / 3, h }, gray);
		ui_fill((ui_rect){ cx + h / 15, cy - h / 2, h / 3, h }, gray);
	}
}

int drive_active(void)
{
	return strcmp(cur.conn, "none") != 0;
}

int drive_reload(void)
{
	state_read(&cur);
	status_set_icons(cur.mic, cur.nav_speak);	/* in every status bar */
	return drive_active();
}

/* ---------- formatting ---------- */

static void fmt_dist(int m, char *b, size_t n)
{
	if (m < 0)
		b[0] = 0;
	else if (m < 1000)
		snprintf(b, n, "%d m", m < 100 ? m / 5 * 5 : m / 10 * 10);
	else if (m < 10000)
		snprintf(b, n, tr("%d.%d km"), m / 1000, m % 1000 / 100);
	else
		snprintf(b, n, "%d km", (m + 500) / 1000);
}

/* ---------- areas ---------- */

#define W ui_width()
static const ui_rect R_BAR   = { 0, 0, 758, STATUS_H };
static const ui_rect R_NAV   = { 0, 60, 758, 545 };
static const ui_rect R_SYM   = { 20, 80, 300, 300 };
static const ui_rect R_DIST  = { 340, 90, 400, 140 };
static const ui_rect R_TURN  = { 340, 236, 400, 40 };	/* "in 25 s" */
static const ui_rect R_FOOT  = { 0, 905, 758, 90 };	/* progress + app row */
static const ui_rect R_MEDIA = { 0, 612, 758, 412 };

/* manoeuvre symbol drawn with shapes (CarPlay sends no icon) */
static void draw_arrow(ui_rect r, const char *a, int exit_no)
{
	int cx = r.x + r.w / 2, by = r.y + r.h - 20, ty = r.y + 30;
	int w = 34, hs = 60;			/* line width, head size */

#define HEAD(x, y, dx, dy) do {						\
	int _p[6] = { (x) + (dx) * hs, (y) + (dy) * hs,			\
		      (x) - (dy) * hs, (y) + (dx) * hs,			\
		      (x) + (dy) * hs, (y) - (dx) * hs };		\
	ui_poly_fill(_p, 3, UI_BLACK); } while (0)

	if (!strcmp(a, "left") || !strcmp(a, "right")) {
		int s = a[0] == 'l' ? -1 : 1, my = r.y + 120;

		ui_line(cx, by, cx, my, w, UI_BLACK);
		ui_line(cx, my, cx + s * 90, my, w, UI_BLACK);
		HEAD(cx + s * 90, my, s, 0);
	} else if (!strncmp(a, "slight", 6) || !strncmp(a, "sharp", 5)) {
		int sharp = a[1] == 'h';
		int s = strstr(a, "left") ? -1 : 1, my = r.y + 150;
		int ex = cx + s * 100, ey = sharp ? my + 90 : ty + 30;

		ui_line(cx, by, cx, my, w, UI_BLACK);
		ui_line(cx, my, ex, ey, w, UI_BLACK);
		/* head along the last segment: normalised roughly */
		{
			int dx = ex - cx, dy = ey - my;
			int l = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
			int p[6] = { ex + dx * hs / l, ey + dy * hs / l,
				     ex - dy * hs / l, ey + dx * hs / l,
				     ex + dy * hs / l, ey - dx * hs / l };

			ui_poly_fill(p, 3, UI_BLACK);
		}
	} else if (!strcmp(a, "uturn")) {
		ui_line(cx + 60, by, cx + 60, r.y + 110, w, UI_BLACK);
		ui_ring(cx, r.y + 110, 60 + w / 2, w, UI_BLACK);
		ui_fill((ui_rect){ cx - 60 - w, r.y + 110, 2 * 60 + 2 * w, 60 + w }, UI_WHITE);
		ui_line(cx - 60, r.y + 110, cx - 60, r.y + 190, w, UI_BLACK);
		HEAD(cx - 60, r.y + 200, 0, 1);
	} else if (!strcmp(a, "roundabout")) {
		char n[16];

		ui_ring(cx, r.y + r.h / 2, 120, 26, UI_BLACK);
		if (exit_no > 0) {
			snprintf(n, sizeof(n), "%d", exit_no);
			ui_text_center((ui_rect){ cx - 100, r.y + r.h / 2 - 70, 200, 140 },
				       n, 4, UI_BLACK);
		}
	} else if (!strcmp(a, "arrive")) {
		ui_ring(cx, r.y + r.h / 2, 110, 26, UI_BLACK);
		ui_disc(cx, r.y + r.h / 2, 50, UI_BLACK);
	} else if (!strcmp(a, "ferry")) {
		ui_text_center(r, tr("FERRY"), 2, UI_BLACK);
	} else {				/* straight */
		ui_line(cx, by, cx, ty + hs, w, UI_BLACK);
		HEAD(cx, ty + hs, 0, -1);
	}
#undef HEAD
}

static void draw_bar(const struct drive_state *s)
{
	status_draw(!strcmp(s->conn, "carplay") ? "CarPlay" :
		    !strcmp(s->conn, "androidauto") ? "Android Auto" : tr("Phone"));
}

static void draw_dist(const struct drive_state *s)
{
	char d[32];

	ui_fill(R_DIST, UI_WHITE);
	fmt_dist(s->dist_m, d, sizeof(d));
	/* scale 4 = 64 px per character: up to 6 characters */
	ui_text_fit(R_DIST.x, R_DIST.y, R_DIST.w, d, ui_text_len(d) <= 6 ? 4 : 3,
		    UI_BLACK);
}

/* time to the turn (Android Auto): 5 s steps below a minute */
static void fmt_turn(int sec, char *b, size_t n)
{
	if (sec < 0)
		b[0] = 0;
	else if (sec < 60)
		snprintf(b, n, tr("in %d s"), (sec + 4) / 5 * 5);
	else
		snprintf(b, n, tr("in %d min"), (sec + 30) / 60);
}

static void draw_turn(const struct drive_state *s)
{
	char t[32];

	ui_fill(R_TURN, UI_WHITE);
	fmt_turn(s->turn_s, t, sizeof(t));
	ui_text_fit(R_TURN.x, R_TURN.y, R_TURN.w, t, 1, UI_BLACK);
}

static void draw_nav(const struct drive_state *s)
{
	ui_fill(R_NAV, UI_WHITE);
	if (!s->nav_active) {
		ui_text_center((ui_rect){ 0, R_NAV.y + 200, W, 64 }, tr("No route"), 2, UI_BLACK);
		ui_text_center((ui_rect){ 0, R_NAV.y + 280, W, 40 },
			       tr("Start navigation on the phone"), 1, UI_BLACK);
		return;
	}
	/* symbol: Android Auto icon if we have one, else drawn */
	{
		ui_image icon;

		if (!strcmp(s->conn, "androidauto") && s->icon_ver > 0 &&
		    ui_image_load_file(&icon, HP(TURN_PNG), R_SYM.w, R_SYM.h) == 0) {
			long sum = 0, n = (long)icon.w * icon.h;

			/* Android Auto sends a white arrow on black: invert */
			for (long i = 0; i < n; i++)
				sum += icon.px[i];
			if (n && sum / n < 128)
				for (long i = 0; i < n; i++)
					icon.px[i] = 255 - icon.px[i];
			ui_blit(&icon, R_SYM.x + (R_SYM.w - icon.w) / 2,
				R_SYM.y + (R_SYM.h - icon.h) / 2);
			ui_image_free(&icon);
		} else {
			draw_arrow(R_SYM, s->arrow, s->exit_no);
		}
	}
	draw_dist(s);
	draw_turn(s);
	ui_text_wrap((ui_rect){ 340, 285, 400, 100 }, s->maneuver, 1, UI_BLACK, 3);
	/* road: big, two lines */
	ui_text_wrap((ui_rect){ 20, 400, 718, 128 }, s->road, 2, UI_BLACK, 2);
	/* destination line */
	{
		char line[256], d[32], eta[16] = "", arr[48] = "";

		fmt_dist(s->dest_m, d, sizeof(d));
		if (s->dest_s >= 0) {
			time_t t = time(NULL) + s->dest_s;
			struct tm tm;

			localtime_r(&t, &tm);
			strftime(eta, sizeof(eta), "%H:%M", &tm);
			snprintf(arr, sizeof(arr), tr("arr. %s"), eta);
		}
		snprintf(line, sizeof(line), "%s%s%s%s%s", s->dest,
			 *d && *s->dest ? "  " : "", d,
			 *arr && (*d || *s->dest) ? "  " : "", arr);
		if (*line) {
			ui_fill((ui_rect){ 20, 548, 718, 2 }, UI_BLACK);
			ui_text_fit(20, 560, 718, line, 1, UI_BLACK);
		}
	}
}

/* call buttons below the banner: answer + reject while ringing, else hang up */
enum { CB_ANSWER, CB_REJECT, CB_HANGUP };
static const ui_rect R_CB_ANSWER = { 20, 885, 349, 120 };
static const ui_rect R_CB_REJECT = { 389, 885, 349, 120 };
static const ui_rect R_CB_HANGUP = { 20, 885, 718, 120 };
static const ui_rect R_CB_ALL    = { 0, 885, 758, 120 };
static int cb_pressed = -1;

static void call_button(ui_rect r, const char *label, int down)
{
	ui_fill(r, down ? UI_BLACK : UI_WHITE);
	ui_frame(r, 4, UI_BLACK);
	ui_text_center(r, label, 2, down ? UI_WHITE : UI_BLACK);
}

static void call_buttons(const struct drive_state *s, int down)
{
	if (s->call_state == 2) {
		call_button(R_CB_ANSWER, tr("Answer"), down == CB_ANSWER);
		call_button(R_CB_REJECT, tr("Reject"), down == CB_REJECT);
	} else {
		call_button(R_CB_HANGUP, tr("Hang up"), down == CB_HANGUP);
	}
}

static int call_hit(const struct drive_state *s, int x, int y)
{
	if (!s->call_state)
		return -1;
	if (s->call_state == 2)
		return ui_hit(R_CB_ANSWER, x, y) ? CB_ANSWER :
		       ui_hit(R_CB_REJECT, x, y) ? CB_REJECT : -1;
	return ui_hit(R_CB_HANGUP, x, y) ? CB_HANGUP : -1;
}

int drive_song_pos(const struct drive_state *s)
{
	struct timespec ts;
	long long now, p;

	if (s->song_ms <= 0 || s->pos_at <= 0)
		return -1;
	clock_gettime(CLOCK_REALTIME, &ts);
	now = ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
	p = s->pos_ms + (s->playing && now > s->pos_at ? now - s->pos_at : 0);
	return p > s->song_ms ? s->song_ms : (int)p;
}

void drive_fmt_time(int ms, char *b, size_t n)
{
	int sec = ms < 0 ? 0 : ms / 1000;

	snprintf(b, n, "%d:%02d", sec / 60, sec % 60);
}

void drive_progress_draw(ui_rect r, const struct drive_state *s)
{
	int pos = drive_song_pos(s), t = 3, inner = r.w - 2 * t - 2;

	ui_fill(r, UI_WHITE);
	if (pos < 0)
		return;
	ui_frame(r, t, UI_BLACK);
	ui_fill((ui_rect){ r.x + t + 1, r.y + t + 1,
			   (int)((long long)inner * pos / s->song_ms), r.h - 2 * t - 2 }, UI_BLACK);
}

/* bottom of the music block: progress bar, play state, app, times */
static void draw_footer(const struct drive_state *s)
{
	int y0 = R_MEDIA.y + 340, cy = y0 + 16, pos = drive_song_pos(s);
	char tm[32] = "";

	ui_fill(R_FOOT, UI_WHITE);
	drive_progress_draw((ui_rect){ 20, R_MEDIA.y + 300, 718, 16 }, s);
	if (pos >= 0) {
		char a[12], b[12];

		drive_fmt_time(pos, a, sizeof(a));
		drive_fmt_time(s->song_ms, b, sizeof(b));
		snprintf(tm, sizeof(tm), "%s / %s", a, b);
		ui_text(738 - ui_text_width(tm, 1), y0, tm, 1, UI_BLACK);
	}
	drive_play_icon(31, cy, 22, s->playing, UI_BLACK);
	ui_text_fit(56, y0, 682 - (*tm ? ui_text_width(tm, 1) + 30 : 0), s->media_app, 1,
		    UI_BLACK);
}

static void draw_media(const struct drive_state *s)
{
	int tx = 20, tw = 718;
	ui_image cover;

	ui_fill(R_MEDIA, UI_WHITE);
	ui_fill((ui_rect){ 0, R_MEDIA.y, W, 3 }, UI_BLACK);
	if (s->call_state) {				/* call banner */
		const char *what = tr(s->call_state == 2 ? "Incoming call" :
				      s->call_state == 1 ? "Calling" : "On a call");

		ui_text_center((ui_rect){ 0, R_MEDIA.y + 25, W, 64 }, what, 2, UI_BLACK);
		ui_text_wrap((ui_rect){ 20, R_MEDIA.y + 100, 718, 128 },
			     *s->call_name ? s->call_name : s->call_number, 2, UI_BLACK, 2);
		if (*s->call_name && *s->call_number)
			ui_text_center((ui_rect){ 0, R_MEDIA.y + 225, W, 40 },
				       s->call_number, 1, UI_BLACK);
		call_buttons(s, -1);
		return;
	}
	if (!*s->title && !*s->artist) {
		ui_text_center((ui_rect){ 0, R_MEDIA.y + 170, W, 40 },
			       tr("No music playing"), 1, UI_BLACK);
		return;
	}
	if (s->cover_ver > 0 &&
	    ui_image_load_file(&cover, HP(COVER_JPG), 260, 260) == 0) {
		ui_blit(&cover, 20, R_MEDIA.y + 30 + (260 - cover.h) / 2);
		ui_image_free(&cover);
		tx = 300;
		tw = 438;
	}
	{
		int y = R_MEDIA.y + 30;

		y += 32 * ui_text_wrap((ui_rect){ tx, y, tw, 96 }, s->title, 1, UI_BLACK, 3);
		y += 16;
		y += 32 * ui_text_wrap((ui_rect){ tx, y, tw, 64 }, s->artist, 1, UI_BLACK, 2);
		y += 16;
		ui_text_wrap((ui_rect){ tx, y, tw, 64 }, s->album, 1, UI_BLACK, 2);
	}
	draw_footer(s);
}

/* ---------- redraw logic ---------- */

static int nav_changed(const struct drive_state *a, const struct drive_state *b)
{
	return a->nav_active != b->nav_active || strcmp(a->maneuver, b->maneuver) ||
	       strcmp(a->arrow, b->arrow) || strcmp(a->road, b->road) ||
	       strcmp(a->dest, b->dest) || a->exit_no != b->exit_no ||
	       a->icon_ver != b->icon_ver || a->dest_m / 100 != b->dest_m / 100 ||
	       a->dest_s / 60 != b->dest_s / 60 || strcmp(a->conn, b->conn);
}

static int media_changed(const struct drive_state *a, const struct drive_state *b)
{
	return strcmp(a->title, b->title) || strcmp(a->artist, b->artist) ||
	       strcmp(a->album, b->album) || strcmp(a->media_app, b->media_app) ||
	       a->playing != b->playing || a->cover_ver != b->cover_ver ||
	       a->call_state != b->call_state || strcmp(a->call_name, b->call_name) ||
	       strcmp(a->call_number, b->call_number);
}

#define GHOST_LIMIT 20	/* partial updates before a full flash */

void drive_draw_full(void)
{
	ui_fill((ui_rect){ 0, 0, ui_width(), ui_height() }, UI_WHITE);
	draw_bar(&cur);
	draw_nav(&cur);
	draw_media(&cur);
	ui_refresh(1);
	shown = cur;
	have_shown = 1;
}

void drive_update(void)
{
	char dn[32], ds[32];

	if (!have_shown) {
		drive_draw_full();
		return;
	}
	if (strcmp(cur.conn, shown.conn) || cur.mic != shown.mic ||
	    cur.nav_speak != shown.nav_speak) {
		ui_snap snap;

		ui_snap_take(&snap, R_BAR);
		draw_bar(&cur);
		ui_update_changed(&snap, 0);
	}
	if (nav_changed(&cur, &shown)) {
		ui_snap snap;

		ui_snap_take(&snap, R_NAV);	/* e.g. only the road name */
		draw_nav(&cur);
		ui_update_changed(&snap, 0);
	} else {
		fmt_dist(cur.dist_m, dn, sizeof(dn));
		fmt_dist(shown.dist_m, ds, sizeof(ds));
		if (strcmp(dn, ds)) {		/* only the number changed */
			ui_snap snap;

			ui_snap_take(&snap, R_DIST);
			draw_dist(&cur);
			ui_update_changed(&snap, 0);
		}
		fmt_turn(cur.turn_s, dn, sizeof(dn));
		fmt_turn(shown.turn_s, ds, sizeof(ds));
		if (cur.nav_active && strcmp(dn, ds)) {
			ui_snap snap;

			ui_snap_take(&snap, R_TURN);
			draw_turn(&cur);
			ui_update_changed(&snap, 0);
		}
	}
	if (media_changed(&cur, &shown)) {
		ui_snap snap;

		ui_snap_take(&snap, R_MEDIA);	/* e.g. only the title */
		draw_media(&cur);
		ui_update_changed(&snap, 0);
	} else if (!cur.call_state && (cur.pos_ms != shown.pos_ms || cur.pos_at != shown.pos_at ||
				       cur.song_ms != shown.song_ms)) {
		ui_snap snap;			/* new position from the phone */

		ui_snap_take(&snap, R_FOOT);
		draw_footer(&cur);
		ui_update_changed(&snap, 0);
	}
	shown = cur;
	/* partial updates leave faint traces: flash the screen now and then */
	if (ui_ghost_count() >= GHOST_LIMIT)
		ui_refresh(0);
}

void drive_tick(void)		/* once a minute: clock */
{
	ui_snap snap;

	if (!have_shown)
		return;
	ui_snap_take(&snap, R_BAR);
	draw_bar(&cur);
	ui_update_changed(&snap, 0);
	if (ui_ghost_count() >= GHOST_LIMIT)
		ui_refresh(0);
}

void drive_progress_tick(void)
{
	ui_snap snap;

	if (!have_shown || cur.call_state || !*cur.title)
		return;
	ui_snap_take(&snap, R_FOOT);
	draw_footer(&cur);
	ui_update_changed(&snap, 0);
}

void drive_forget(void)
{
	have_shown = 0;
}

int drive_touch(const ui_event *ev)
{
	const struct drive_state *s = &shown;
	ui_snap snap;
	int b;

	if (!have_shown)
		return 0;
	if (ev->value == UI_TOUCH_DOWN) {
		cb_pressed = call_hit(s, ev->x, ev->y);
		if (cb_pressed < 0)
			return 0;
		call_buttons(s, cb_pressed);	/* fast feedback */
		ui_update(R_CB_ALL, UI_DU, 0);
		return 1;
	}
	if (ev->value != UI_TOUCH_UP || cb_pressed < 0)
		return 0;
	b = call_hit(s, ev->x, ev->y);
	if (b == cb_pressed)
		drive_send(b == CB_ANSWER ? "answer" : "hangup");
	cb_pressed = -1;
	ui_snap_take(&snap, R_CB_ALL);
	call_buttons(s, -1);
	ui_update_changed(&snap, 0);
	return 1;
}
