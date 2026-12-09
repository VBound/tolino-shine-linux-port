/*
 * PC backend for ui.c (TOLINO_HOST): an X11 window instead of the EPDC
 * framebuffer, mouse instead of the touchscreen, keyboard instead of the
 * buttons:
 *
 *   mouse     touch (press, drag, release)
 *   P         power button
 *   L         frontlight button (hold >= 3 s for the slider)
 *   H         home button
 *   Q / Esc   quit
 *
 * $TOLINO_SIM_SCALE   window scale (default: fit the screen height)
 * $TOLINO_SIM_SHOW_UPDATES=1   outline every e-ink update for a moment
 *   (blue: DU, red: full/GC, so the character-wise refresh can be seen)
 * Full updates flash black briefly like the panel does.
 * SIGUSR1 writes the current screen to $TOLINO_SIM/screen.pgm.
 */
#ifdef TOLINO_HOST
#include "ui_host.h"
#include "hostpath.h"

#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <linux/input-event-codes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SIM_W 758
#define SIM_H 1024

static Display *dpy;
static Window win;
static GC gc;
static XImage *img;
static uint8_t *fbuf;
static double scale = 1.0;
static int ww, wh, show_updates;
static long outline_until;
static volatile sig_atomic_t dump_req;

static void on_usr1(int sig)
{
	(void)sig;
	dump_req = 1;
}

static void dump_screen(void)
{
	FILE *f = fopen(HP("/screen.pgm.tmp"), "wb");

	dump_req = 0;
	if (!f)
		return;
	fprintf(f, "P5 %d %d 255\n", SIM_W, SIM_H);
	fwrite(fbuf, 1, SIM_W * SIM_H, f);
	fclose(f);
	rename(HP("/screen.pgm.tmp"), HP("/screen.pgm"));
}

static long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000;
}

/* framebuffer rows y0..y1 -> window image (nearest neighbour) */
static void convert(int x0, int y0, int x1, int y1, int invert)
{
	int wx0 = (int)(x0 * scale), wx1 = (int)(x1 * scale + 1);
	int wy0 = (int)(y0 * scale), wy1 = (int)(y1 * scale + 1);

	if (wx1 > ww) wx1 = ww;
	if (wy1 > wh) wy1 = wh;
	for (int wy = wy0; wy < wy1; wy++) {
		int sy = (int)(wy / scale);
		uint32_t *row = (uint32_t *)(img->data + wy * img->bytes_per_line);

		if (sy >= SIM_H)
			sy = SIM_H - 1;
		for (int wx = wx0; wx < wx1; wx++) {
			int sx = (int)(wx / scale);
			uint32_t g;

			if (sx >= SIM_W)
				sx = SIM_W - 1;
			g = fbuf[sy * SIM_W + sx];
			if (invert)
				g = 255 - g;
			g = (g * 235) / 255 + 12;	/* e-ink: no pure white/black */
			row[wx] = g << 16 | g << 8 | g;
		}
	}
	XPutImage(dpy, win, gc, img, wx0, wy0, wx0, wy0, wx1 - wx0, wy1 - wy0);
}

int host_init(int *w, int *h, int *stride, uint8_t **fb)
{
	const char *s = getenv("TOLINO_SIM_SCALE");
	int scr;

	dpy = XOpenDisplay(NULL);
	if (!dpy) {
		fprintf(stderr, "ui-host: cannot open X display\n");
		return -1;
	}
	scr = DefaultScreen(dpy);
	if (s && atof(s) > 0.1)
		scale = atof(s);
	else if (DisplayHeight(dpy, scr) - 100 < SIM_H)
		scale = (double)(DisplayHeight(dpy, scr) - 100) / SIM_H;
	ww = (int)(SIM_W * scale);
	wh = (int)(SIM_H * scale);
	show_updates = getenv("TOLINO_SIM_SHOW_UPDATES") &&
		       atoi(getenv("TOLINO_SIM_SHOW_UPDATES"));
	win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 0, 0, ww, wh, 0,
				  BlackPixel(dpy, scr), WhitePixel(dpy, scr));
	XStoreName(dpy, win, "Tolino Shine (simulated)");
	{
		XSizeHints *hints = XAllocSizeHints();

		hints->flags = PMinSize | PMaxSize;
		hints->min_width = hints->max_width = ww;
		hints->min_height = hints->max_height = wh;
		XSetWMNormalHints(dpy, win, hints);
		XFree(hints);
	}
	XSelectInput(dpy, win, ExposureMask | KeyPressMask | KeyReleaseMask |
		     ButtonPressMask | ButtonReleaseMask | Button1MotionMask |
		     StructureNotifyMask);
	{
		Atom del = XInternAtom(dpy, "WM_DELETE_WINDOW", False);

		XSetWMProtocols(dpy, win, &del, 1);
	}
	/* key held: one press, no repeated release/press pairs (this client only) */
	XkbSetDetectableAutoRepeat(dpy, True, NULL);
	XMapWindow(dpy, win);
	gc = XCreateGC(dpy, win, 0, NULL);
	img = XCreateImage(dpy, DefaultVisual(dpy, scr), DefaultDepth(dpy, scr),
			   ZPixmap, 0, calloc((size_t)ww * wh, 4), ww, wh, 32, 0);
	{
		struct sigaction sa = { .sa_handler = on_usr1 };	/* no SA_RESTART */

		sigaction(SIGUSR1, &sa, NULL);
	}
	fbuf = calloc(SIM_W, SIM_H);
	if (!img || !fbuf)
		return -1;
	memset(fbuf, 0xff, SIM_W * SIM_H);
	*w = SIM_W;
	*h = SIM_H;
	*stride = SIM_W;
	*fb = fbuf;
	XFlush(dpy);
	return 0;
}

void host_exit(void)
{
	if (dpy) {
		XCloseDisplay(dpy);
		dpy = NULL;
	}
}

void host_update(int x, int y, int w, int h, int full, int du, int wait)
{
	(void)wait;
	if (!dpy || w <= 0 || h <= 0)
		return;
	if (full && !du) {			/* the panel's flash */
		convert(x, y, x + w, y + h, 1);
		XFlush(dpy);
		usleep(90000);
	}
	convert(x, y, x + w, y + h, 0);
	if (show_updates) {
		XSetForeground(dpy, gc, du ? 0x2060ff : 0xff2020);
		XDrawRectangle(dpy, win, gc, (int)(x * scale), (int)(y * scale),
			       (unsigned)(w * scale), (unsigned)(h * scale));
		outline_until = now_ms() + 600;
	}
	XFlush(dpy);
}

int host_fd(void)
{
	return dpy ? ConnectionNumber(dpy) : -1;
}

/* timeout_ms for poll(): shorten it while update outlines are visible */
int host_poll_timeout(int timeout_ms)
{
	long left;

	if (!outline_until)
		return timeout_ms;
	left = outline_until - now_ms();
	if (left < 0)
		left = 0;
	return timeout_ms < 0 || left < timeout_ms ? (int)left : timeout_ms;
}

static int key_down[3];		/* power, frontlight, home: held */

static int key_slot(int code)
{
	return code == KEY_POWER ? 0 : code == KEY_BRIGHTNESS_CYCLE ? 1 : 2;
}

static int key_code(KeySym k)
{
	switch (k) {
	case XK_p: case XK_P: return KEY_POWER;
	case XK_l: case XK_L: return KEY_BRIGHTNESS_CYCLE;
	case XK_h: case XK_H: return KEY_HOME;
	default: return 0;
	}
}

/*
 * One translated event, or 0 if none is pending.
 * type: 1 key (code/value), 2 touch (value 0 up, 1 down, 2 move; x/y),
 * -1 quit
 */
int host_event(int *type, int *code, int *value, int *x, int *y)
{
	if (dump_req)
		dump_screen();
	if (outline_until && now_ms() >= outline_until) {
		outline_until = 0;
		convert(0, 0, SIM_W, SIM_H, 0);	/* remove the outlines */
		XFlush(dpy);
	}
	while (dpy && XPending(dpy)) {
		XEvent e;

		XNextEvent(dpy, &e);
		switch (e.type) {
		case Expose:
			if (e.xexpose.count == 0)
				convert(0, 0, SIM_W, SIM_H, 0);
			break;
		case ClientMessage:
			*type = -1;
			return 1;
		case KeyPress:
		case KeyRelease: {
			KeySym k = XLookupKeysym(&e.xkey, 0);

			if (k == XK_q || k == XK_Escape) {
				*type = -1;
				return 1;
			}
			if (!key_code(k))
				break;
			if (e.type == KeyPress && key_down[key_slot(key_code(k))])
				break;		/* auto-repeat */
			key_down[key_slot(key_code(k))] = e.type == KeyPress;
			*type = 1;
			*code = key_code(k);
			*value = e.type == KeyPress;
			return 1;
		}
		case ButtonPress:
		case ButtonRelease:
		case MotionNotify:
			if (e.type != MotionNotify && e.xbutton.button != Button1)
				break;
			*type = 2;
			*value = e.type == ButtonPress ? 1 :
				 e.type == ButtonRelease ? 0 : 2;
			*x = (int)((e.type == MotionNotify ? e.xmotion.x : e.xbutton.x) / scale);
			*y = (int)((e.type == MotionNotify ? e.xmotion.y : e.xbutton.y) / scale);
			if (*x < 0) *x = 0;
			if (*y < 0) *y = 0;
			if (*x >= SIM_W) *x = SIM_W - 1;
			if (*y >= SIM_H) *y = SIM_H - 1;
			return 1;
		}
	}
	return 0;
}

void host_flush_input(void)
{
	XEvent e;

	if (!dpy)
		return;
	XSync(dpy, False);
	while (XCheckMaskEvent(dpy, KeyPressMask | KeyReleaseMask | ButtonPressMask |
			       ButtonReleaseMask | Button1MotionMask, &e))
		;
}
#endif
