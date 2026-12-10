/* SPDX-License-Identifier: GPL-2.0 */
#ifndef TOLINO_STATUS_H
#define TOLINO_STATUS_H

#include "ui.h"

#define STATUS_H 48

/* top bar: optional label left, clock centre, battery right */
void status_draw(const char *label);
/*
 * symbols next to the battery (drive_reload sets them): microphone while
 * the phone listens, speaker while navigation speaks
 */
void status_set_icons(int mic, int speak);
ui_rect status_rect(void);

#endif
