/* SPDX-License-Identifier: GPL-2.0 */
#ifndef TOLINO_HOME_H
#define TOLINO_HOME_H
#include "ui.h"

/*
 * Home-key menu (full screen): navigation, telephony, music control,
 * settings. Opened on top of whatever is shown (overlay ov).
 */
void home_menu_open(ui_overlay *ov);
/* touch event; returns 1 when the menu should close */
int  home_menu_touch(const ui_event *ev);
/*
 * tolino-carlink state changed (drive_reload() done) or a minute passed:
 * redraw what changed; returns 1 when the menu should close (a route
 * started from the navigation pages)
 */
int  home_menu_changed(void);

/*
 * Home screen (no phone connected): four fields around the logo divided by
 * lines - navigation, music, telephony, voice assistant - and a small
 * settings button. A tap opens the matching page directly ("back" returns
 * to the home screen).
 */
/* after a close: 1 if it closed to show the route (drive screen) */
int  home_menu_wants_drive(void);

enum { HOME_GO_NAV = 1, HOME_GO_MUSIC, HOME_GO_PHONE, HOME_GO_ASSIST, HOME_GO_SETTINGS,
       HOME_GO_PAIR };
int  home_menu_shows_music(void);	/* music page open (progress ticks) */
void home_screen_draw(void);		/* into the framebuffer, no update */
int  home_screen_hit(int x, int y);	/* HOME_GO_* or 0 */
/* open the menu at a page; returns 1 when nothing stays open */
int  home_menu_open_at(ui_overlay *ov, int go);

#endif
