/* SPDX-License-Identifier: GPL-2.0 */
#ifndef TOLINO_DRIVE_H
#define TOLINO_DRIVE_H

#include "ui.h"

#define DRIVE_SOCK "/run/tolino-ui.sock"
#define DRIVE_CMD_SOCK "/run/tolino-carlink/cmd.sock"	/* tolino-carlink */
#define DRIVE_COVER "/run/tolino-carlink/cover.jpg"
#define DRIVE_DEVICES "/run/tolino-carlink/devices"	/* addr TAB type TAB name */

/* what tolino-carlink reports (/run/tolino-carlink/state) */
#define DRIVE_S 192
struct drive_state {
	char conn[16];		/* none / carplay / androidauto / phone */
	int  dongle;		/* Carlinkit dongle found and opened */
	char fw[48];		/* its firmware version */
	char bt_addr[18];	/* phone connected over Bluetooth */
	char bt_connecting[18];	/* phone the dongle is trying */
	char bt_name[48];	/* the dongle's Bluetooth name (pair with this) */
	int  dev_ver;		/* paired-phone list changed */
	int  nav_active;
	char maneuver[64], arrow[16], road[DRIVE_S], dest[DRIVE_S], nav_app[64];
	int  exit_no, dist_m, turn_s, dest_m, dest_s, icon_ver;
	char title[DRIVE_S], artist[DRIVE_S], album[DRIVE_S], media_app[64];
	int  playing, cover_ver;
	int  call_state, call_dir;
	char call_name[DRIVE_S], call_number[64];
	int  mic;		/* the phone is listening (assistant, call) */
	int  nav_speak;		/* navigation announcement playing */
	char phone_model[64], phone_name[64];	/* "Example Phone", BT name */
	char pin[16];		/* pairing PIN, while pairing */
	int  song_ms, pos_ms;	/* track length, position at pos_at */
	long long pos_at;	/* wall clock ms */
};

const struct drive_state *drive_get(void);	/* as of the last reload */
/* send "playpause", "next", "prev", "assistant", "answer" or "hangup" */
void drive_send(const char *cmd);
/* play triangle (playing) or pause bars, centred on cx/cy, height h */
void drive_play_icon(int cx, int cy, int h, int playing, unsigned char gray);

/*
 * touch on the drive screen (call buttons: answer / reject / hang up);
 * returns 1 if it was used
 */
int  drive_touch(const ui_event *ev);

int  drive_init(void);		/* returns the notification socket fd */
/*
 * Read pending notifications; returns a command if one came in:
 * DRIVE_CMD_* ("suspend", "reboot", "poweroff", "home" sent to the socket, e.g.
 * with tolino-ui --cmd suspend), else 0.
 */
enum { DRIVE_CMD_SUSPEND = 1, DRIVE_CMD_REBOOT, DRIVE_CMD_POWEROFF, DRIVE_CMD_HOME };
int drive_drain(void);
int  drive_reload(void);	/* re-read state; 1 = phone connected */
int  drive_active(void);
void drive_draw_full(void);	/* whole screen, GC16 */
void drive_update(void);	/* changed areas only */
void drive_tick(void);		/* clock */
/* track position now (ms, extrapolated while playing), -1 if unknown */
int  drive_song_pos(const struct drive_state *s);
void drive_fmt_time(int ms, char *b, size_t n);		/* "3:07" */
/* progress bar: frame like the battery symbol, filled to the position */
void drive_progress_draw(ui_rect r, const struct drive_state *s);
/* every few seconds while music plays: only the bar and the times */
void drive_progress_tick(void);
void drive_forget(void);	/* screen was overwritten: next update is full */

#endif
