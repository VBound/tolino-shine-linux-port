// SPDX-License-Identifier: GPL-2.0
/*
 * tolino-ui - system overlay daemon for the Tolino Shine
 *
 *   power button                 -> menu: Suspend / Reboot / Power off / Cancel
 *   frontlight button held >= 3 s -> frontlight slider (0..max_brightness)
 *   home screen: white with the logo centered, overlays on top
 *   drive screen: navigation / music / calls from tolino-carlink while a
 *                 phone is connected through the Carlinkit dongle
 *   home button                  -> full-screen menu: navigation, telephony,
 *                                   music control, settings (home.c)
 *   home button / tap outside / 20 s idle -> close the overlay
 *                                   (home menu: 60 s idle)
 */
#include "drive.h"
#include "home.h"
#include "hostpath.h"
#include "lang.h"
#include "status.h"
#include "ui.h"

#include <linux/input.h>
#include <signal.h>
#include <time.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/socket.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef KEY_BRIGHTNESS_CYCLE
#define KEY_BRIGHTNESS_CYCLE 243
#endif

#define LONG_PRESS_MS	3000
#define IDLE_CLOSE_MS	20000
#define HOME_IDLE_MS	60000
#define WAKE_IGNORE_MS	1500
#define BL "/sys/class/backlight/tolino-frontlight/"
#define HOME_LOGO "/usr/local/share/tolino-ui/home-logo.pgm"

enum { ST_IDLE, ST_MENU, ST_SLIDER, ST_HOME };
enum { ACT_SUSPEND = 1, ACT_REBOOT, ACT_POWEROFF, ACT_CANCEL };

static ui_overlay ov;
static int state = ST_IDLE;
static int drive_pending;	/* state changed while an overlay was open */
static int drive_shown;		/* drive screen (not home) is on the panel */
/*
 * Home key while the drive screen is up: the home screen (logo and fields)
 * is shown instead until the home key again, a minute without touches or
 * the phone going away; a phone connecting otherwise switches to the drive
 * screen by itself.
 */
static int home_forced;

static void home_draw(void);
static void home_draw_noupdate(void);
#ifdef TOLINO_HOST
static void sim_wait_power(const char *what);
#endif

/* progress bar visible and moving: redraw it every PROGRESS_MS */
#define PROGRESS_MS 5000

static int progress_active(void)
{
	const struct drive_state *s = drive_get();

	if (!s->playing || s->song_ms <= 0 || s->call_state || !strcmp(s->conn, "none"))
		return 0;
	return (state == ST_IDLE && drive_shown) ||
	       (state == ST_HOME && home_menu_shows_music());
}

/* bring the background (home or drive screen) up to date */
static void background_refresh(void)
{
	int active = drive_reload();

	if (!active)
		home_forced = 0;
	active = active && !home_forced;
	drive_pending = 0;
	if (active && !drive_shown) {
		drive_draw_full();
		drive_shown = 1;
	} else if (active) {
		drive_update();
	} else if (drive_shown) {
		drive_forget();
		drive_shown = 0;
		home_draw();
	} else {		/* home screen: field texts (dongle, music) */
		ui_snap snap;

		ui_snap_take(&snap, (ui_rect){ 0, 0, ui_width(), ui_height() });
		home_draw_noupdate();
		ui_update_changed(&snap, 0);
	}
}

/* ---------- helpers ---------- */

static int read_int(const char *path, int def)
{
	FILE *f = fopen(HP(path), "r");
	int v = def;

	if (f) {
		if (fscanf(f, "%d", &v) != 1)
			v = def;
		fclose(f);
	}
	return v;
}

static void write_str(const char *path, const char *s)
{
	FILE *f = fopen(HP(path), "w");

	if (f) {
		fputs(s, f);
		fclose(f);
	}
}

static ui_snap sl_snap;		/* slider area before the current drag */

/*
 * Frontlight on by default: the last level set with the slider is kept in
 * FL_SAVE and restored at start; FL_DEFAULT before anything was saved.
 * Level 0 is not saved, so the light always comes back on at boot.
 */
#define FL_SAVE		"/var/lib/tolino-ui/frontlight"
#define FL_DEFAULT	8

static void frontlight_save(void)
{
	int v = read_int(BL "brightness", 0);
	char buf[16];

	if (v <= 0)
		return;
	mkdir(HP("/var/lib/tolino-ui"), 0755);
	snprintf(buf, sizeof(buf), "%d\n", v);
	write_str(FL_SAVE ".tmp", buf);
	rename(HP(FL_SAVE ".tmp"), HP(FL_SAVE));
}

static void frontlight_restore(void)
{
	int v = read_int(FL_SAVE, FL_DEFAULT), max = read_int(BL "max_brightness", 15);
	char buf[16];

	if (v <= 0 || v > max)
		v = FL_DEFAULT < max ? FL_DEFAULT : max;
	snprintf(buf, sizeof(buf), "%d", v);
	write_str(BL "brightness", buf);
}

static void close_overlay(void)
{
	if (home_menu_wants_drive()) {	/* Navigation with a route */
		home_forced = 0;
		drive_pending = 1;
	}
	ui_snap_drop(&sl_snap);
	if (state == ST_SLIDER)
		frontlight_save();
	if (ui_overlay_is_open(&ov)) {
		ui_overlay_restore(&ov);
		ui_refresh(0);	/* GC16 flash: removes the panel's ghost */
	}
	state = ST_IDLE;
	if (drive_pending)
		background_refresh();
}

/* ---------- home screen ---------- */

/*
 * The logo's box (centre of the screen, as in the boot splash): screens
 * that keep it there refresh only around it, so it does not flash.
 */
static void logo_snap(ui_snap *s)
{
	static ui_rect box;
	ui_image logo;

	if (!box.w && ui_image_load(&logo, HP(HOME_LOGO)) == 0) {
		box = (ui_rect){ (ui_width() - logo.w) / 2, (ui_height() - logo.h) / 2,
				 logo.w, logo.h };
		ui_image_free(&logo);
	}
	if (!box.w || ui_snap_take(s, box))
		*s = (ui_snap){ { 0, 0, 0, 0 }, NULL };
}

/* white screen with the logo centered; everything else draws on top */
static void home_draw_noupdate(void)
{
	ui_rect all = { 0, 0, ui_width(), ui_height() };
	ui_image logo;

	ui_fill(all, UI_WHITE);
	if (ui_image_load(&logo, HP(HOME_LOGO)) == 0) {
		ui_blit(&logo, (ui_width() - logo.w) / 2, (ui_height() - logo.h) / 2);
		ui_image_free(&logo);
	} else {
		fprintf(stderr, "tolino-ui: no %s\n", HP(HOME_LOGO));
	}
	status_draw(NULL);
	home_screen_draw();	/* menu fields around the logo */
}

static void home_draw(void)
{
	ui_snap s;

	logo_snap(&s);		/* e.g. the boot splash: logo stays */
	home_draw_noupdate();
	ui_refresh_around(&s, 1);
}

/* ---------- state screens (sleeping / powered off / restarting) ---------- */

/*
 * Full-screen status in the splash style: logo (same position as the boot
 * splash and the home screen), the state in
 * large letters, a hint and the battery level. e-ink keeps the picture
 * without power, so this is what the device shows while it sleeps or is
 * switched off.
 */
enum { SCR_SLEEP, SCR_OFF, SCR_RESTART };
static int final_drawn = -1;

static void battery_line(char *b, size_t n)
{
	char st[32] = "";
	int cap = read_int("/sys/class/power_supply/ntxec-battery/capacity", -1);
	FILE *f = fopen(HP("/sys/class/power_supply/ntxec-battery/status"), "r");

	if (f) {
		if (fgets(st, sizeof(st), f))
			st[strcspn(st, "\n")] = 0;
		fclose(f);
	}
	if (cap < 0)
		b[0] = 0;
	else if (!strcmp(st, "Charging"))
		snprintf(b, n, tr("Battery %d %% - charging"), cap);
	else if (!strcmp(st, "Full"))
		snprintf(b, n, tr("Battery %d %% - full"), cap);
	else
		snprintf(b, n, tr("Battery %d %%"), cap);
}

/*
 * Small L-shaped arrow up to the power button (top edge, about 2 cm from
 * the left corner = ~170 px at 212 dpi) with a note to its right.
 */
#define PB_X 172		/* arrow tip, screen x */
static void power_button_hint(const char *what)
{
	int head[] = { PB_X, 6, PB_X - 11, 26, PB_X + 11, 26 };

	ui_poly_fill(head, 3, UI_BLACK);
	ui_fill((ui_rect){ PB_X - 2, 24, 4, 44 }, UI_BLACK);	/* stem */
	ui_fill((ui_rect){ PB_X - 2, 64, 34, 4 }, UI_BLACK);	/* foot */
	ui_text(PB_X + 42, 46, tr("Power button"), 1, UI_BLACK);
	ui_text(PB_X + 42, 80, what, 1, UI_BLACK);
}

static void state_screen(int kind)
{
	ui_rect all = { 0, 0, ui_width(), ui_height() };
	int W = ui_width(), cx = W / 2, y;
	const char *title = "", *hint = "";
	char extra[64] = "", bat[64];
	ui_image logo;
	ui_snap before;

	logo_snap(&before);
	ui_fill(all, UI_WHITE);
	/* logo exactly where the boot splash and the home screen have it */
	if (ui_image_load(&logo, HP(HOME_LOGO)) == 0) {
		ui_blit(&logo, (W - logo.w) / 2, (ui_height() - logo.h) / 2);
		ui_image_free(&logo);
	}
	switch (kind) {
	case SCR_SLEEP: {
		time_t t = time(NULL);
		struct tm tm;

		title = tr("Sleeping");
		hint = tr("Press the power button to wake");
		localtime_r(&t, &tm);
		strftime(extra, sizeof(extra), tr("since %H:%M"), &tm);
		break;
	}
	case SCR_OFF:
		title = tr("Powered off");
		hint = tr("Press the power button to start");
		break;
	case SCR_RESTART:
		title = tr("Restarting");
		hint = tr("Please wait");
		break;
	}
	y = (ui_height() + 240) / 2 + 40;	/* text block, below the logo */
	ui_text_center((ui_rect){ 0, y, W, 70 }, title, 2, UI_BLACK);
	y += 80;
	ui_fill((ui_rect){ cx - 160, y, 320, 3 }, UI_BLACK);
	y += 20;
	ui_text_center((ui_rect){ 0, y, W, 40 }, hint, 1, UI_BLACK);
	y += 44;
	if (*extra) {
		ui_text_center((ui_rect){ 0, y, W, 40 }, extra, 1, UI_BLACK);
		y += 44;
	}
	if (kind == SCR_SLEEP)
		power_button_hint(tr("press to wake up"));
	else if (kind == SCR_OFF)
		power_button_hint(tr("press to switch on"));
	battery_line(bat, sizeof(bat));
	if (*bat)
		ui_text_center((ui_rect){ 0, ui_height() - 80, W, 40 }, bat, 1, UI_BLACK);
	/* stays on the panel for a long time: no ghosts (the logo stays) */
	ui_refresh_around(&before, 1);
}

/* ---------- shutdown screen ---------- */

/* which shutdown is systemd running? ("poweroff", "reboot" or NULL) */
static const char *shutdown_kind(void)
{
#ifdef TOLINO_HOST
	return NULL;	/* PC: never look at the machine's own shutdown */
#endif
	FILE *p = popen("systemctl list-jobs --no-legend 2>/dev/null", "r");
	const char *kind = NULL;
	char line[256];

	if (!p)
		return NULL;
	while (fgets(line, sizeof(line), p)) {
		if (strstr(line, "poweroff.target") || strstr(line, "halt.target"))
			kind = "poweroff";
		else if (!kind && strstr(line, "reboot.target"))
			kind = "reboot";
	}
	pclose(p);
	if (!kind) {	/* second opinion: a start job pending on the target */
		static const char *tg[] = { "poweroff", "halt", "reboot" };

		for (int i = 0; i < 3 && !kind; i++) {
			snprintf(line, sizeof(line), "systemctl show -p Job --value "
				 "%s.target 2>/dev/null", tg[i]);
			p = popen(line, "r");
			if (p && fgets(line, sizeof(line), p) && atoi(line) > 0)
				kind = i < 2 ? "poweroff" : "reboot";
			if (p)
				pclose(p);
		}
	}
	printf("tolino-ui: stopping, shutdown: %s\n", kind ? kind : "none");
	return kind;
}

/*
 * e-ink keeps its picture without power: leave a screen that says what
 * happened, otherwise a switched-off device looks like it is still on.
 */
static void shutdown_screen(void)
{
	const char *kind = shutdown_kind();
	int scr;

	if (!kind)	/* plain "systemctl stop": leave the screen alone */
		return;
	scr = !strcmp(kind, "poweroff") ? SCR_OFF : SCR_RESTART;
	if (scr != final_drawn)		/* not already shown by the menu */
		state_screen(scr);
}

static void on_signal(int sig)
{
	(void)sig;
	ui_quit = 1;
}

/* ---------- power menu ---------- */

static ui_button menu_btn[4];
static ui_rect menu_panel;

static void menu_open(void)
{
	static const char *labels[] = { "Suspend", "Reboot", "Power off", "Cancel" };
	const int bw = 440, bh = 90, gap = 22, title_h = 110;
	int ph = title_h + 4 * bh + 3 * gap + 40;

	menu_panel = ui_centered(bw + 80, ph);
	ui_overlay_open(&ov, menu_panel);
	ui_fill(menu_panel, UI_WHITE);
	ui_frame(menu_panel, 5, UI_BLACK);
	ui_text_center((ui_rect){ menu_panel.x, menu_panel.y + 10, menu_panel.w,
				  title_h - 20 }, tr("Power"), 2, UI_BLACK);
	for (int i = 0; i < 4; i++) {
		menu_btn[i] = (ui_button){
			{ menu_panel.x + 40, menu_panel.y + title_h + i * (bh + gap),
			  bw, bh }, tr(labels[i]), ACT_SUSPEND + i };
		ui_button_draw(&menu_btn[i], 0);
	}
	ui_update(menu_panel, UI_GC16, 0);
	state = ST_MENU;
}

static void do_suspend(void)
{
	ui_overlay whole;
	int light = read_int(BL "brightness", 0);
	char buf[16];

	/* keep the current screen to restore it after wake-up */
	ui_overlay_open(&whole, (ui_rect){ 0, 0, ui_width(), ui_height() });
	state_screen(SCR_SLEEP);
	write_str(BL "brightness", "0");	/* no frontlight while asleep */
	sync();
#ifdef TOLINO_HOST
	sim_wait_power("asleep");
#else
	write_str("/sys/power/state", "mem");	/* returns after wake-up */
#endif
	snprintf(buf, sizeof(buf), "%d", light);
	write_str(BL "brightness", buf);
	{
		ui_snap s;

		logo_snap(&s);		/* Sleeping -> home: logo stays */
		ui_overlay_restore(&whole);
		ui_refresh_around(&s, 1);
	}
	ui_flush_input();
	if (drive_pending || drive_active())
		background_refresh();
}

#ifdef TOLINO_HOST
/*
 * PC simulation: suspend, reboot and power off never touch the machine.
 * Wait for the power key (P), then come back like after a wake-up/boot.
 */
static void sim_wait_power(const char *what)
{
	ui_event e;

	printf("sim: %s - press P\n", what);
	while (ui_wait_event(&e, -1) >= 0)
		if (e.type == UI_EV_KEY && e.code == KEY_POWER && e.value == 1)
			return;
}

static void sim_boot(void)
{
	final_drawn = -1;
	drive_forget();
	drive_shown = 0;
	home_draw();
	background_refresh();
}
#endif

#ifndef TOLINO_HOST
/*
 * The final screen is on the panel: start the shutdown and draw nothing
 * any more, only wait for SIGTERM. The event loop must not run here: a
 * stopping tolino-carlink reports "disconnected", and that (or the
 * clock) would draw the home screen over "Powered off".
 */
static void system_down(const char *cmd)
{
	int ok = system(cmd) == 0;
	long end = ui_now_ms() + 120 * 1000;

	while (ok && !ui_quit && ui_now_ms() < end)
		usleep(100 * 1000);
	if (ui_quit)
		return;
	fprintf(stderr, "tolino-ui: \"%s\" did not shut down\n", cmd);
	final_drawn = -1;	/* still running: back to normal */
	drive_forget();
	drive_shown = 0;
	home_draw();
	background_refresh();
}
#endif

static long menu_action(int act)
{
	close_overlay();
	switch (act) {
	case ACT_SUSPEND:
		do_suspend();
		return ui_now_ms() + WAKE_IGNORE_MS;	/* swallow the wake press */
	case ACT_REBOOT:
		state_screen(SCR_RESTART);
		final_drawn = SCR_RESTART;
#ifdef TOLINO_HOST
		printf("sim: reboot\n");
		usleep(2500 * 1000);
		sim_boot();
		return ui_now_ms() + WAKE_IGNORE_MS;
#else
		system_down("systemctl reboot");
#endif
		break;
	case ACT_POWEROFF:
		state_screen(SCR_OFF);
		final_drawn = SCR_OFF;
#ifdef TOLINO_HOST
		sim_wait_power("powered off");
		sim_boot();
		return ui_now_ms() + WAKE_IGNORE_MS;
#else
		system_down("systemctl poweroff");
#endif
		break;
	}
	return 0;
}

/* ---------- frontlight slider ---------- */

static ui_slider sl;
static ui_button sl_close;
static ui_rect sl_panel, sl_label;

static void slider_label(void)
{
	char buf[32];

	snprintf(buf, sizeof(buf), tr("Level %d / %d"), sl.value, sl.max);
	ui_fill(sl_label, UI_WHITE);
	ui_text_center(sl_label, buf, 1, UI_BLACK);
}

static void slider_open(void)
{
	sl_panel = ui_centered(660, 400);
	ui_overlay_open(&ov, sl_panel);
	ui_fill(sl_panel, UI_WHITE);
	ui_frame(sl_panel, 5, UI_BLACK);
	ui_text_center((ui_rect){ sl_panel.x, sl_panel.y + 15, sl_panel.w, 80 },
		       tr("Frontlight"), 2, UI_BLACK);
	sl = (ui_slider){ { sl_panel.x + 40, sl_panel.y + 120, sl_panel.w - 80, 70 },
			  0, read_int(BL "max_brightness", 15),
			  read_int(BL "brightness", 0) };
	sl_label = (ui_rect){ sl_panel.x + 40, sl_panel.y + 215, sl_panel.w - 80, 40 };
	sl_close = (ui_button){ { sl_panel.x + (sl_panel.w - 240) / 2,
				  sl_panel.y + 290, 240, 80 }, tr("Close"), 0 };
	ui_slider_draw(&sl);
	slider_label();
	ui_button_draw(&sl_close, 0);
	ui_update(sl_panel, UI_GC16, 0);
	state = ST_SLIDER;
}

static void slider_set(int v)
{
	char buf[16];

	if (v == sl.value)
		return;
	sl.value = v;
	snprintf(buf, sizeof(buf), "%d", v);
	write_str(BL "brightness", buf);
	ui_slider_draw(&sl);
	slider_label();
	ui_update((ui_rect){ sl.r.x, sl.r.y, sl.r.w, sl_label.y + sl_label.h - sl.r.y },
		  UI_DU, 0);
}

/* ---------- main loop ---------- */

/* tolino-ui --cmd suspend|reboot|poweroff|home: tell the running UI */
static int send_cmd(const char *cmd)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	snprintf(a.sun_path, sizeof(a.sun_path), "%s", HP(DRIVE_SOCK));
	if (fd < 0 || sendto(fd, cmd, strlen(cmd), 0, (struct sockaddr *)&a,
			     sizeof(a)) < 0) {
		perror("tolino-ui --cmd");
		return 1;
	}
	close(fd);
	return 0;
}

int main(int argc, char **argv)
{
	long fl_down_at = -1, ignore_power_until = 0, last_activity = 0;
	int fl_long_done = 0, pressed = -1;
	ui_event ev;

	struct sigaction sa = { .sa_handler = on_signal };	/* no SA_RESTART */

	if (argc == 3 && !strcmp(argv[1], "--cmd"))	/* to the running UI */
		return send_cmd(argv[2]);
	if (ui_init())
		return 1;
	if (argc == 3 && !strcmp(argv[1], "--screen")) {	/* test: draw and exit */
		state_screen(!strcmp(argv[2], "off") ? SCR_OFF :
			     !strcmp(argv[2], "restart") ? SCR_RESTART : SCR_SLEEP);
#ifdef TOLINO_HOST
		sim_wait_power("test screen");
#endif
		ui_exit();
		return 0;
	}
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	setvbuf(stdout, NULL, _IOLBF, 0);
	printf("tolino-ui: %dx%d\n", ui_width(), ui_height());
	frontlight_restore();
	{
		int fd = drive_init();

		if (fd >= 0)
			ui_watch_fd(fd);
		else
			fprintf(stderr, "tolino-ui: no %s\n", DRIVE_SOCK);
	}
	if (drive_reload()) {
		drive_draw_full();
		drive_shown = 1;
	} else {
		home_draw();
	}
	last_activity = ui_now_ms();

	for (;;) {
		long now = ui_now_ms();
		int timeout = -1;

		if (fl_down_at >= 0 && !fl_long_done)
			timeout = (int)(fl_down_at + LONG_PRESS_MS - now);
		if (state != ST_IDLE || home_forced) {
			int idle = (int)(last_activity + (state != ST_MENU && state != ST_SLIDER ?
							  HOME_IDLE_MS : IDLE_CLOSE_MS) - now);

			if (timeout < 0 || idle < timeout)
				timeout = idle;
		}
		if (progress_active()) {	/* next 5 s step of the bar */
			int to_p = (int)(PROGRESS_MS - (long)(ui_now_ms() % PROGRESS_MS));

			if (timeout < 0 || to_p < timeout)
				timeout = to_p;
		}
		{			/* status bar: wake at the next full minute */
			int to_min = (int)(60000 - (long)time(NULL) % 60 * 1000);

			if (timeout < 0 || to_min < timeout)
				timeout = to_min;
		}
		if (timeout < -1)
			timeout = 0;

		if (ui_wait_event(&ev, timeout) < 0)
			break;
		now = ui_now_ms();

		if (ev.type == UI_EV_FD) {
			int cmd = drive_drain();

			if (cmd == DRIVE_CMD_HOME) {	/* same as the home key */
				ev = (ui_event){ .type = UI_EV_KEY, .code = KEY_HOME, .value = 1 };
				goto key;
			}
			if (cmd) {		/* same as the menu entries */
				long t = menu_action(cmd == DRIVE_CMD_SUSPEND ? ACT_SUSPEND :
						     cmd == DRIVE_CMD_REBOOT ? ACT_REBOOT :
						     ACT_POWEROFF);

				if (t)
					ignore_power_until = t;
				continue;
			}
			/* a pairing code came: show it (connect page) */
			{
				static char last_pin[16];
				const struct drive_state *s;

				drive_reload();
				s = drive_get();
				if (*s->pin && strcmp(s->pin, last_pin) && state == ST_IDLE) {
					snprintf(last_pin, sizeof(last_pin), "%s", s->pin);
					last_activity = now;
					if (drive_shown) {
						drive_forget();
						drive_shown = 0;
					}
					if (!home_menu_open_at(&ov, HOME_GO_PAIR))
						state = ST_HOME;
					continue;
				}
				snprintf(last_pin, sizeof(last_pin), "%s", s->pin);
			}
			if (ui_overlay_is_open(&ov)) {
				drive_pending = 1;
				if (state == ST_HOME) {	/* live: the open page */
					drive_reload();
					if (home_menu_changed())
						close_overlay();
				}
			} else {
				background_refresh();
			}
			continue;
		}
		if (ev.type == UI_EV_TIMEOUT && progress_active()) {
			if (state == ST_HOME)
				home_menu_changed();
			else
				drive_progress_tick();
		}
		if (ev.type == UI_EV_TIMEOUT) {
			if (time(NULL) % 60 < 2) {	/* minute: clock, battery */
				if (state == ST_HOME) {
					if (home_menu_changed())
						close_overlay();
				} else if (drive_shown) {
					drive_tick();
				} else {
					ui_snap snap;

					ui_snap_take(&snap, status_rect());
					status_draw(NULL);
					ui_update_changed(&snap, 0);
					/* hourly full flash of the idle screen */
					if (state == ST_IDLE && ui_ghost_count() >= 60)
						ui_refresh(0);
				}
			}
			if (fl_down_at >= 0 && !fl_long_done &&
			    now - fl_down_at >= LONG_PRESS_MS) {
				fl_long_done = 1;
				close_overlay();
				slider_open();
				last_activity = now;
			} else if (state != ST_IDLE &&
				   now - last_activity >= (state == ST_HOME ? HOME_IDLE_MS :
							   IDLE_CLOSE_MS)) {
				close_overlay();
			} else if (state == ST_IDLE && home_forced &&
				   now - last_activity >= HOME_IDLE_MS) {
				home_forced = 0;	/* back to the drive screen */
				background_refresh();
			}
			continue;
		}
key:
		last_activity = now;

		if (ev.type == UI_EV_KEY) {
			if (ev.code == KEY_POWER && ev.value == 1) {
				if (now < ignore_power_until)
					continue;
				if (state == ST_MENU) {
					close_overlay();
				} else {
					close_overlay();
					menu_open();
				}
			} else if (ev.code == KEY_HOME && ev.value == 1) {
				/*
				 * open page -> home screen; drive screen -> home
				 * screen (logo and fields); home screen with a
				 * phone -> drive screen
				 */
				if (state != ST_IDLE) {
					close_overlay();
				} else if (drive_shown) {
					home_forced = 1;
					drive_forget();
					drive_shown = 0;
					home_draw();
				} else if (home_forced) {
					home_forced = 0;
					background_refresh();
				}
			} else if (ev.code == KEY_BRIGHTNESS_CYCLE) {
				if (ev.value == 1) {
					fl_down_at = now;
					fl_long_done = 0;
				} else if (ev.value == 0) {
					fl_down_at = -1;
				}
			}
			continue;
		}

		/* touch */
		if (state == ST_IDLE && !drive_shown) {	/* home screen fields */
			int go;

			if (ev.value == UI_TOUCH_UP && (go = home_screen_hit(ev.x, ev.y))) {
				drive_reload();
				if (home_menu_open_at(&ov, go))
					close_overlay();
				else
					state = ST_HOME;
			}
		} else if (state == ST_IDLE && drive_shown) {	/* call buttons */
			drive_touch(&ev);
		} else if (state == ST_HOME) {
			if (home_menu_touch(&ev))
				close_overlay();
		} else if (state == ST_MENU) {
			if (ev.value == UI_TOUCH_DOWN) {
				pressed = -1;
				for (int i = 0; i < 4; i++)
					if (ui_hit(menu_btn[i].r, ev.x, ev.y)) {
						pressed = i;
						ui_button_draw(&menu_btn[i], 1);
						ui_update(menu_btn[i].r, UI_DU, 0);
					}
			} else if (ev.value == UI_TOUCH_UP) {
				if (pressed >= 0 && ui_hit(menu_btn[pressed].r, ev.x, ev.y)) {
					long t = menu_action(menu_btn[pressed].id);

					if (t)
						ignore_power_until = t;
				} else if (pressed >= 0) {
					ui_button_draw(&menu_btn[pressed], 0);
					ui_update_clean(menu_btn[pressed].r, 0);
				} else if (!ui_hit(menu_panel, ev.x, ev.y)) {
					close_overlay();
				}
				pressed = -1;
			}
		} else if (state == ST_SLIDER) {
			int on_track = ui_hit((ui_rect){ sl.r.x - 20, sl.r.y - 30,
							 sl.r.w + 40, sl.r.h + 60 },
					      ev.x, ev.y);

			if (ev.value != UI_TOUCH_UP && on_track) {
				if (!sl_snap.px)
					ui_snap_take(&sl_snap, (ui_rect){ sl.r.x - 4, sl.r.y - 4,
						sl.r.w + 8, sl_label.y + sl_label.h - sl.r.y + 8 });
				slider_set(ui_slider_value_at(&sl, ev.x));
			} else if (ev.value == UI_TOUCH_UP) {
				/* finger lifted: redo the DU drag cleanly, changed parts only */
				if (sl_snap.px)
					ui_update_changed(&sl_snap, 0);
				if (ui_hit(sl_close.r, ev.x, ev.y) ||
				    !ui_hit(sl_panel, ev.x, ev.y))
					close_overlay();
			}
		}
	}
	if (ui_quit)
		shutdown_screen();
	ui_exit();
	return 0;
}
