/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal e-ink UI framework for the Tolino Shine (i.MX50 EPDC, 8bpp gray).
 *
 *   - framebuffer access + explicit partial e-ink updates (MXCFB ioctls)
 *   - drawing: rectangles, frames, Terminus 16x32 text (integer scaling)
 *   - input: gpio-keys + zForce touchscreen via evdev, millisecond timeouts
 *   - overlays: save the screen area underneath, restore it on close
 *   - widgets: buttons, slider
 */
#ifndef TOLINO_UI_H
#define TOLINO_UI_H

#include <signal.h>
#include <stdint.h>

#define UI_BLACK 0x00
#define UI_WHITE 0xff

/* e-ink waveform modes (indices verified on the ED060XG1 waveform) */
/*
 * UI_GC16 uses waveform 3: also 16 gray levels, but the deepest black on this
 * panel (index 2 is the classic GC16).
 */
enum ui_wave { UI_INIT = 0, UI_DU = 1, UI_GC16 = 3 };

typedef struct { int x, y, w, h; } ui_rect;

/* screen */
int  ui_init(void);
void ui_exit(void);
int  ui_width(void);
int  ui_height(void);

/* drawing (into the framebuffer, not yet visible) */
void ui_fill(ui_rect r, uint8_t gray);
void ui_frame(ui_rect r, int thick, uint8_t gray);
int  ui_text_width(const char *s, int scale);
int  ui_text_height(int scale);
void ui_text(int x, int y, const char *s, int scale, uint8_t fg);
void ui_text_center(ui_rect r, const char *s, int scale, uint8_t fg);
int  ui_text_len(const char *s);	/* characters (UTF-8) */
void ui_text_fit(int x, int y, int max_w, const char *s, int scale, uint8_t fg);
int  ui_text_wrap(ui_rect r, const char *s, int scale, uint8_t fg, int max_lines);

/* shapes */
void ui_poly_fill(const int *xy, int n, uint8_t gray);
void ui_line(int x0, int y0, int x1, int y1, int w, uint8_t gray);
void ui_disc(int cx, int cy, int r, uint8_t gray);
void ui_ring(int cx, int cy, int r, int w, uint8_t gray);

/* 8-bit grayscale images (binary PGM, P5) */
typedef struct { int w, h; uint8_t *px; } ui_image;
int  ui_image_load(ui_image *img, const char *path);
void ui_image_free(ui_image *img);
void ui_blit(const ui_image *img, int x, int y);
/*
 * PNG/JPEG file -> gray image scaled to fit max_w x max_h (aspect kept).
 * Transparent pixels become white; a light-on-transparent icon is drawn
 * dark (its alpha is used as ink).
 */
int  ui_image_load_file(ui_image *img, const char *path, int max_w, int max_h);

/*
 * Make a region visible on the panel; wait = block until the panel is done.
 *   UI_DU    fast black/white, changed pixels only - leaves ghosting, use
 *            for live feedback (pressed button, slider drag) only
 *   UI_GC16  all pixels of the region (flash): clean
 *   UI_INIT  deep reset of the region to white (then redraw with GC16)
 * ui_update_clean(): all pixels of a small region (short flash of that
 * region only) - even blacks; for content changes (clock, numbers).
 * ui_refresh(deep): whole screen GC16 flash (deep: INIT first) - removes
 * all ghosting; resets the ghost counter.
 */
void ui_update(ui_rect r, enum ui_wave wave, int wait);
void ui_update_clean(ui_rect r, int wait);
void ui_refresh(int deep);
void ui_set_temp(int celsius);	/* waveform temperature; < -100 = ambient */
void ui_update_mode(ui_rect r, int wave, int wait);	/* raw mode, full, test use */
int  ui_ghost_count(void);	/* fast/partial updates since the last refresh */

/*
 * Character-wise refresh: ui_snap_take() before redrawing an area,
 * ui_update_changed() afterwards refreshes only the changed characters
 * (each completely) and frees the snapshot.
 */
typedef struct { ui_rect r; uint8_t *px; } ui_snap;
int  ui_snap_take(ui_snap *s, ui_rect r);
void ui_update_changed(ui_snap *s, int wait);
void ui_snap_drop(ui_snap *s);

/*
 * Screen change around a fixed picture (the logo): s is a snapshot of its
 * box taken before redrawing. If the box still holds the same pixels, one
 * partial GC16 update of the whole screen drives only the changed pixels,
 * so the picture does not flash; otherwise like ui_refresh(deep). Drops s.
 */
void ui_refresh_around(ui_snap *s, int deep);

/* overlay: remember what is underneath, restore it (GC16) on close */
typedef struct { ui_rect r; uint8_t *saved; } ui_overlay;
int  ui_overlay_open(ui_overlay *o, ui_rect r);
void ui_overlay_close(ui_overlay *o);
void ui_overlay_restore(ui_overlay *o);	/* put pixels back, no update */
int  ui_overlay_is_open(const ui_overlay *o);

/* widgets */
typedef struct { ui_rect r; const char *label; int id; } ui_button;
void ui_button_draw(const ui_button *b, int pressed);

typedef struct { ui_rect r; int min, max, value; } ui_slider;
void ui_slider_draw(const ui_slider *s);
int  ui_slider_value_at(const ui_slider *s, int x);

int  ui_hit(ui_rect r, int x, int y);
ui_rect ui_centered(int w, int h);

/* events */
enum ui_ev_type { UI_EV_NONE, UI_EV_KEY, UI_EV_TOUCH, UI_EV_TIMEOUT, UI_EV_FD };
enum ui_touch { UI_TOUCH_UP = 0, UI_TOUCH_DOWN = 1, UI_TOUCH_MOVE = 2 };
typedef struct {
	enum ui_ev_type type;
	int code;	/* KEY_*: key code */
	int value;	/* key: 0 up, 1 down, 2 repeat; touch: enum ui_touch */
	int x, y;	/* touch position (portrait screen coordinates) */
} ui_event;

/* set by the caller's SIGTERM/SIGINT handler: ui_wait_event() returns -1 */
extern volatile sig_atomic_t ui_quit;

/* also wake ui_wait_event() with UI_EV_FD (code = fd) when fd is readable */
void ui_watch_fd(int fd);

/* wait for the next event; timeout_ms < 0 waits forever */
int  ui_wait_event(ui_event *ev, int timeout_ms);
void ui_flush_input(void);
long ui_now_ms(void);

#endif
