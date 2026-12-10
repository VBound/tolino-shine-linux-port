// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal e-ink UI framework for the Tolino Shine - implementation.
 */
#include "ui.h"
#include "font_ter16x32.h"
#include "ui_font.h"
#include "ui_host.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* --- i.MX EPDC ioctls (drivers/video/fbdev/mxc/mxcfb.h) --- */
struct mxcfb_rect { uint32_t top, left, width, height; };
struct mxcfb_alt_buffer_data {
	uint32_t phys_addr, width, height;
	struct mxcfb_rect alt_update_region;
};
struct mxcfb_update_data {
	struct mxcfb_rect update_region;
	uint32_t waveform_mode, update_mode, update_marker;
	int temp;
	unsigned int flags;
	struct mxcfb_alt_buffer_data alt_buffer_data;
};
#define MXCFB_SET_AUTO_UPDATE_MODE	_IOW('F', 0x2D, uint32_t)
#define MXCFB_SEND_UPDATE		_IOW('F', 0x2E, struct mxcfb_update_data)
#define MXCFB_WAIT_FOR_UPDATE_COMPLETE	_IOW('F', 0x2F, uint32_t)
#define AUTO_UPDATE_MODE_REGION_MODE	0
#define UPDATE_MODE_PARTIAL		0
#define UPDATE_MODE_FULL		1
#define TEMP_USE_AMBIENT		0x1000

#define FONT_W 16
#define FONT_H 32

static int fb_fd = -1;
static uint8_t *fb;		/* visible origin */
static int W, H, stride;
static uint32_t marker;
#ifndef TOLINO_HOST
static uint8_t *fb_mem;		/* mapping */
static size_t fb_len;
static int keys_fd = -1, touch_fd = -1;
static int t_x, t_y, t_down, t_prev_down, t_moved;
#endif

volatile sig_atomic_t ui_quit;

static int extra_fd = -1;

void ui_watch_fd(int fd) { extra_fd = fd; }

long ui_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000;
}

#ifndef TOLINO_HOST
static int open_input(const char *name)
{
	DIR *d = opendir("/dev/input");
	struct dirent *e;
	char path[300], n[128];
	int fd;

	if (!d)
		return -1;
	while ((e = readdir(d))) {
		if (strncmp(e->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (ioctl(fd, EVIOCGNAME(sizeof(n)), n) >= 0 && strstr(n, name)) {
			closedir(d);
			return fd;
		}
		close(fd);
	}
	closedir(d);
	return -1;
}
#endif

#ifdef TOLINO_HOST
int ui_init(void)
{
	return host_init(&W, &H, &stride, &fb);
}

void ui_exit(void)
{
	host_exit();
}
#else
int ui_init(void)
{
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;
	uint32_t mode = AUTO_UPDATE_MODE_REGION_MODE;

	fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fb_fd < 0 || ioctl(fb_fd, FBIOGET_VSCREENINFO, &var) ||
	    ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix)) {
		perror("fb0");
		return -1;
	}
	if (var.bits_per_pixel != 8) {
		fprintf(stderr, "fb0: %u bpp, need 8\n", var.bits_per_pixel);
		return -1;
	}
	fb_len = fix.smem_len;
	fb_mem = mmap(NULL, fb_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
	if (fb_mem == MAP_FAILED) {
		perror("mmap fb0");
		return -1;
	}
	W = var.xres;
	H = var.yres;
	stride = fix.line_length;
	fb = fb_mem + var.yoffset * stride + var.xoffset;
	/* only explicit updates: no automatic refresh on every mmap write */
	ioctl(fb_fd, MXCFB_SET_AUTO_UPDATE_MODE, &mode);

	keys_fd = open_input("gpio-keys");
	touch_fd = open_input("zForce");
	if (keys_fd < 0)
		fprintf(stderr, "warning: gpio-keys input not found\n");
	if (touch_fd < 0)
		fprintf(stderr, "warning: touchscreen input not found\n");
	return 0;
}

void ui_exit(void)
{
	if (fb_mem && fb_mem != MAP_FAILED)
		munmap(fb_mem, fb_len);
	if (fb_fd >= 0)
		close(fb_fd);
	if (keys_fd >= 0)
		close(keys_fd);
	if (touch_fd >= 0)
		close(touch_fd);
}
#endif

int ui_width(void)  { return W; }
int ui_height(void) { return H; }

static ui_rect clip(ui_rect r)
{
	if (r.x < 0) { r.w += r.x; r.x = 0; }
	if (r.y < 0) { r.h += r.y; r.y = 0; }
	if (r.x + r.w > W) r.w = W - r.x;
	if (r.y + r.h > H) r.h = H - r.y;
	if (r.w < 0) r.w = 0;
	if (r.h < 0) r.h = 0;
	return r;
}

void ui_fill(ui_rect r, uint8_t gray)
{
	r = clip(r);
	for (int y = r.y; y < r.y + r.h; y++)
		memset(fb + y * stride + r.x, gray, r.w);
}

void ui_frame(ui_rect r, int t, uint8_t gray)
{
	ui_fill((ui_rect){ r.x, r.y, r.w, t }, gray);
	ui_fill((ui_rect){ r.x, r.y + r.h - t, r.w, t }, gray);
	ui_fill((ui_rect){ r.x, r.y, t, r.h }, gray);
	ui_fill((ui_rect){ r.x + r.w - t, r.y, t, r.h }, gray);
}

/*
 * UTF-8 -> glyph index of the (CP437) console font; unknown characters
 * become '?', a few are approximated.
 */
static unsigned int utf8_next(const char **ps)
{
	const unsigned char *s = (const unsigned char *)*ps;
	unsigned int c = *s++;

	if (c >= 0xc0 && c < 0xe0 && (*s & 0xc0) == 0x80) {
		c = (c & 0x1f) << 6 | (*s++ & 0x3f);
	} else if (c >= 0xe0 && c < 0xf0 && (s[0] & 0xc0) == 0x80 &&
		   (s[1] & 0xc0) == 0x80) {
		c = (c & 0x0f) << 12 | (s[0] & 0x3f) << 6 | (s[1] & 0x3f);
		s += 2;
	} else if (c >= 0xf0) {		/* 4-byte: skip */
		while ((*s & 0xc0) == 0x80)
			s++;
		c = '?';
	} else if (c >= 0x80) {
		c = '?';
	}
	*ps = (const char *)s;
	return c;
}

static unsigned char to_cp437(unsigned int u)
{
	static const struct { unsigned short u; unsigned char g; } map[] = {
		{ 0xa0, ' ' }, { 0xa1, 0xad }, { 0xa2, 0x9b }, { 0xa3, 0x9c },
		{ 0xa5, 0x9d }, { 0xa7, 0x15 }, { 0xaa, 0xa6 }, { 0xab, 0xae },
		{ 0xac, 0xaa }, { 0xb0, 0xf8 }, { 0xb1, 0xf1 }, { 0xb2, 0xfd },
		{ 0xb5, 0xe6 }, { 0xb7, 0xfa }, { 0xba, 0xa7 }, { 0xbb, 0xaf },
		{ 0xbc, 0xac }, { 0xbd, 0xab }, { 0xbf, 0xa8 },
		{ 0xc4, 0x8e }, { 0xc5, 0x8f }, { 0xc6, 0x92 }, { 0xc7, 0x80 },
		{ 0xc9, 0x90 }, { 0xd1, 0xa5 }, { 0xd6, 0x99 }, { 0xdc, 0x9a },
		{ 0xdf, 0xe1 }, { 0xe0, 0x85 }, { 0xe1, 0xa0 }, { 0xe2, 0x83 },
		{ 0xe4, 0x84 }, { 0xe5, 0x86 }, { 0xe6, 0x91 }, { 0xe7, 0x87 },
		{ 0xe8, 0x8a }, { 0xe9, 0x82 }, { 0xea, 0x88 }, { 0xeb, 0x89 },
		{ 0xec, 0x8d }, { 0xed, 0xa1 }, { 0xee, 0x8c }, { 0xef, 0x8b },
		{ 0xf1, 0xa4 }, { 0xf2, 0x95 }, { 0xf3, 0xa2 }, { 0xf4, 0x93 },
		{ 0xf6, 0x94 }, { 0xf7, 0xf6 }, { 0xf9, 0x97 }, { 0xfa, 0xa3 },
		{ 0xfb, 0x96 }, { 0xfc, 0x81 }, { 0xff, 0x98 },
		{ 0x2013, '-' }, { 0x2014, '-' }, { 0x2018, '\'' }, { 0x2019, '\'' },
		{ 0x201c, '"' }, { 0x201d, '"' }, { 0x2022, 0x07 }, { 0x2026, '.' },
		{ 0x2190, 0x1b }, { 0x2192, 0x1a }, { 0x2191, 0x18 }, { 0x2193, 0x19 },
	};
	static const char approx[] =	/* U+00C0..U+00FF, 0 = use map */
		"AAAA\0\0\0\0EEEEIIIIDNOOOOOxOUUUUYPsaaaa\0\0\0\0eeeeiiiidnooooo/ouuuuypy";

	if (u < 0x80)
		return u < 0x20 ? ' ' : (unsigned char)u;
	for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (map[i].u == u)
			return map[i].g;
	if (u >= 0xc0 && u <= 0xff && approx[u - 0xc0])
		return (unsigned char)approx[u - 0xc0];
	return '?';
}

int ui_text_len(const char *s)
{
	int n = 0;

	while (*s) {
		utf8_next(&s);
		n++;
	}
	return n;
}

int ui_text_height(int scale)                { return FONT_H * scale; }

static void glyph(int x0, int y0, unsigned char c, int scale, uint8_t fg)
{
	const unsigned char *g = ui_font16x32 + c * 64;

	for (int row = 0; row < FONT_H; row++) {
		unsigned int bits = g[row * 2] << 8 | g[row * 2 + 1];

		for (int col = 0; col < FONT_W; col++) {
			if (!(bits & (0x8000 >> col)))
				continue;
			ui_fill((ui_rect){ x0 + col * scale, y0 + row * scale,
					   scale, scale }, fg);
		}
	}
}

/*
 * TrueType text (Montserrat, see ui_font.c); the built-in Terminus 16x32 is
 * the fallback for missing font files and missing glyphs. "scale" keeps
 * its meaning: a line is 32 * scale pixels high.
 */
#define EM(scale)	(26 * (scale))
#define FACE(scale)	((scale) >= 2 ? UI_FACE_BOLD : UI_FACE_REGULAR)

/* digits all get the widest digit's advance, so numbers do not shift */
static int digit_cell(int scale)
{
	int w = 0;

	for (unsigned int d = '0'; d <= '9'; d++) {
		const ui_glyph *g = ui_font_glyph(FACE(scale), EM(scale), d);

		if (g && g->adv > w)
			w = g->adv;
	}
	return w;
}

static int is_digit(unsigned int cp) { return cp >= '0' && cp <= '9'; }

/*
 * advance of cp after prev, 1/64 px; *g = its glyph (NULL: fallback);
 * *pre = offset of the glyph from the pen (kerning, digit centring)
 */
static int advance(unsigned int prev, unsigned int cp, int scale,
		   const ui_glyph **g, int *pre)
{
	*pre = 0;
	*g = ui_font_glyph(FACE(scale), EM(scale), cp);
	if (!*g)
		return FONT_W * scale * 64;
	if (is_digit(cp)) {
		int cell = digit_cell(scale);

		*pre = (cell - (*g)->adv) / 2;
		return cell;
	}
	if (prev && !is_digit(prev))
		*pre = ui_font_kern(FACE(scale), EM(scale), prev, cp);
	return (*g)->adv + *pre;
}

/* coverage -> ink: a little steeper than linear so strokes stay solid */
static void blend(int x0, int y0, const ui_glyph *g, uint8_t fg)
{
	for (int r = 0; r < g->h; r++) {
		int y = y0 + r;

		if (y < 0 || y >= H)
			continue;
		for (int c = 0; c < g->w; c++) {
			int x = x0 + c, a = g->bm[r * g->w + c];
			uint8_t *p;

			if (x < 0 || x >= W || !a)
				continue;
			a = (a - 16) * 255 / 200;
			if (a <= 0)
				continue;
			if (a > 255)
				a = 255;
			p = fb + y * stride + x;
			*p = (uint8_t)(*p + (fg - *p) * a / 255);
		}
	}
}

/* width in 1/64 px of the first n characters (n < 0: all) */
static int width64(const char *s, int n, int scale)
{
	unsigned int prev = 0;
	int w = 0, pre;
	const ui_glyph *g;

	while (*s && n--) {
		unsigned int cp = utf8_next(&s);

		w += advance(prev, cp, scale, &g, &pre);
		prev = g ? cp : 0;
	}
	return w;
}

int ui_text_width(const char *s, int scale)
{
	if (!ui_font_ready())
		return ui_text_len(s) * FONT_W * scale;
	return (width64(s, -1, scale) + 63) / 64;
}

/* draw at most n characters (n < 0: all) */
static void text_n(int x, int y, const char *s, int n, int scale, uint8_t fg)
{
	unsigned int prev = 0;
	int pen = x * 64, base;
	const ui_glyph *g;

	if (!ui_font_ready()) {
		while (*s && n--) {
			glyph(x, y, to_cp437(utf8_next(&s)), scale, fg);
			x += FONT_W * scale;
		}
		return;
	}
	base = y + ui_font_ascent(FACE(scale), EM(scale)) +
	       (FONT_H * scale - (EM(scale) * 1219 / 1000)) / 2;
	while (*s && n--) {
		unsigned int cp = utf8_next(&s);
		int pre, a = advance(prev, cp, scale, &g, &pre);

		if (g) {
			if (g->bm)
				blend((pen + pre) / 64 + g->xoff, base + g->yoff, g, fg);
			pen += a;
		} else {
			glyph(pen / 64, y, to_cp437(cp), scale, fg);
			pen += a;
		}
		prev = g ? cp : 0;
	}
}

void ui_text(int x, int y, const char *s, int scale, uint8_t fg)
{
	text_n(x, y, s, -1, scale, fg);
}

/* one line, cut to max_w pixels with ".." if needed */
void ui_text_fit(int x, int y, int max_w, const char *s, int scale, uint8_t fg)
{
	int n = ui_text_len(s), dots = ui_text_width("..", scale);

	if (ui_text_width(s, scale) <= max_w) {
		ui_text(x, y, s, scale, fg);
		return;
	}
	while (n > 0 && (width64(s, n, scale) + 63) / 64 + dots > max_w)
		n--;
	text_n(x, y, s, n, scale, fg);
	ui_text(x + (width64(s, n, scale) + 63) / 64, y, "..", scale, fg);
}

/* word-wrapped text in r; returns the number of lines used */
int ui_text_wrap(ui_rect r, const char *s, int scale, uint8_t fg, int max_lines)
{
	int lines = 0;

	while (*s && lines < max_lines) {
		const char *p, *q, *brk = NULL;
		int n = 0, nbrk = 0;

		while (*s == ' ')
			s++;
		if (!*s)
			break;
		/* longest prefix that fits, broken after a word if possible */
		for (p = s; *p; p = q, n++) {
			q = p;
			utf8_next(&q);
			if (*p == ' ') {
				brk = p;
				nbrk = n;
			}
			if ((width64(s, n + 1, scale) + 63) / 64 > r.w)
				break;
		}
		if (!*p) {			/* the rest fits */
			ui_text(r.x, r.y + lines * FONT_H * scale, s, scale, fg);
			return lines + 1;
		}
		if (lines == max_lines - 1) {	/* last line: cut with ".." */
			ui_text_fit(r.x, r.y + lines * FONT_H * scale, r.w, s, scale, fg);
			return lines + 1;
		}
		if (brk && *p != ' ') {
			n = nbrk;
			p = brk;
		}
		if (n < 1) {			/* not even one character fits */
			utf8_next(&p);
			n = 1;
		}
		text_n(r.x, r.y + lines * FONT_H * scale, s, n, scale, fg);
		lines++;
		s = p;
	}
	return lines;
}

/* ---- shapes ---- */

void ui_poly_fill(const int *xy, int n, uint8_t gray)
{
	int miny = xy[1], maxy = xy[1];

	for (int i = 1; i < n; i++) {
		if (xy[2 * i + 1] < miny) miny = xy[2 * i + 1];
		if (xy[2 * i + 1] > maxy) maxy = xy[2 * i + 1];
	}
	for (int y = miny; y <= maxy; y++) {
		int xs[32], k = 0;

		for (int i = 0; i < n && k < 32; i++) {
			int x0 = xy[2 * i], y0 = xy[2 * i + 1];
			int x1 = xy[2 * ((i + 1) % n)], y1 = xy[2 * ((i + 1) % n) + 1];

			if ((y0 <= y && y1 > y) || (y1 <= y && y0 > y))
				xs[k++] = x0 + (y - y0) * (x1 - x0) / (y1 - y0);
		}
		for (int a = 1; a < k; a++)		/* sort */
			for (int b = a; b > 0 && xs[b - 1] > xs[b]; b--) {
				int t = xs[b]; xs[b] = xs[b - 1]; xs[b - 1] = t;
			}
		for (int a = 0; a + 1 < k; a += 2)
			ui_fill((ui_rect){ xs[a], y, xs[a + 1] - xs[a] + 1, 1 }, gray);
	}
}

void ui_line(int x0, int y0, int x1, int y1, int w, uint8_t gray)
{
	double dx = x1 - x0, dy = y1 - y0, len = dx * dx + dy * dy;
	int nx, ny;

	if (len <= 0)
		return;
	{
		/* integer sqrt is enough for pixel geometry */
		double l = len, g = l / 2 + 1;

		for (int i = 0; i < 20; i++)
			g = (g + l / g) / 2;
		len = g;
	}
	nx = (int)(-dy / len * w / 2);
	ny = (int)(dx / len * w / 2);
	{
		int q[8] = { x0 + nx, y0 + ny, x1 + nx, y1 + ny,
			     x1 - nx, y1 - ny, x0 - nx, y0 - ny };

		ui_poly_fill(q, 4, gray);
	}
	ui_disc(x0, y0, w / 2, gray);
	ui_disc(x1, y1, w / 2, gray);
}

void ui_disc(int cx, int cy, int r, uint8_t gray)
{
	for (int y = -r; y <= r; y++) {
		int x = 0;

		while ((x + 1) * (x + 1) + y * y <= r * r)
			x++;
		ui_fill((ui_rect){ cx - x, cy + y, 2 * x + 1, 1 }, gray);
	}
}

void ui_ring(int cx, int cy, int r, int w, uint8_t gray)
{
	for (int y = -r; y <= r; y++) {
		int xo = 0, xi = -1, ri = r - w;

		while ((xo + 1) * (xo + 1) + y * y <= r * r)
			xo++;
		if (y * y <= ri * ri)
			while ((xi + 1) * (xi + 1) + y * y <= ri * ri)
				xi++;
		if (xi < 0) {
			ui_fill((ui_rect){ cx - xo, cy + y, 2 * xo + 1, 1 }, gray);
		} else {
			ui_fill((ui_rect){ cx - xo, cy + y, xo - xi, 1 }, gray);
			ui_fill((ui_rect){ cx + xi + 1, cy + y, xo - xi, 1 }, gray);
		}
	}
}

void ui_text_center(ui_rect r, const char *s, int scale, uint8_t fg)
{
	ui_text(r.x + (r.w - ui_text_width(s, scale)) / 2,
		r.y + (r.h - ui_text_height(scale)) / 2, s, scale, fg);
}

int ui_image_load(ui_image *img, const char *path)
{
	FILE *f = fopen(path, "rb");
	int maxval;

	img->px = NULL;
	if (!f)
		return -1;
	if (fscanf(f, "P5 %d %d %d", &img->w, &img->h, &maxval) != 3 ||
	    maxval != 255 || img->w <= 0 || img->h <= 0 ||
	    img->w > 4096 || img->h > 4096 || fgetc(f) == EOF)
		goto bad;
	img->px = malloc((size_t)img->w * img->h);
	if (!img->px ||
	    fread(img->px, 1, (size_t)img->w * img->h, f) != (size_t)img->w * img->h)
		goto bad;
	fclose(f);
	return 0;
bad:
	free(img->px);
	img->px = NULL;
	fclose(f);
	return -1;
}

void ui_image_free(ui_image *img)
{
	free(img->px);
	img->px = NULL;
}

void ui_blit(const ui_image *img, int x, int y)
{
	ui_rect r = clip((ui_rect){ x, y, img->w, img->h });

	if (!img->px)
		return;
	for (int row = r.y; row < r.y + r.h; row++)
		memcpy(fb + row * stride + r.x,
		       img->px + (row - y) * img->w + (r.x - x), r.w);
}

static int ghost;

static int force_temp = TEMP_USE_AMBIENT;

/* temperature override in deg C for the waveform choice; < -100 = ambient */
void ui_set_temp(int celsius)
{
	force_temp = celsius < -100 ? TEMP_USE_AMBIENT : celsius;
}

void ui_update_mode(ui_rect r, int wave, int wait)
{
	struct mxcfb_update_data u;

	r = clip(r);
	memset(&u, 0, sizeof(u));
	u.update_region = (struct mxcfb_rect){ r.y, r.x, r.w, r.h };
	u.waveform_mode = wave;
	u.update_mode = UPDATE_MODE_FULL;
	u.temp = force_temp;
	u.update_marker = 4242;
#ifdef TOLINO_HOST
	host_update(r.x, r.y, r.w, r.h, 1, wave == UI_DU, wait);
	return;
#endif
	if (ioctl(fb_fd, MXCFB_SEND_UPDATE, &u) < 0)
		perror("MXCFB_SEND_UPDATE");
	else if (wait)
		ioctl(fb_fd, MXCFB_WAIT_FOR_UPDATE_COMPLETE, &u.update_marker);
}

static void send_update(ui_rect r, enum ui_wave wave, int full, int wait)
{
	struct mxcfb_update_data u;

	r = clip(r);
	if (!r.w || !r.h)
		return;
	memset(&u, 0, sizeof(u));
	u.update_region = (struct mxcfb_rect){ r.y, r.x, r.w, r.h };
	u.waveform_mode = wave;
	u.update_mode = full ? UPDATE_MODE_FULL : UPDATE_MODE_PARTIAL;
	u.temp = force_temp;
	if (wait) {
		if (++marker == 0)
			marker = 1;
		u.update_marker = marker;
	}
#ifdef TOLINO_HOST
	host_update(r.x, r.y, r.w, r.h, full, wave == UI_DU, wait);
	return;
#endif
	if (ioctl(fb_fd, MXCFB_SEND_UPDATE, &u) < 0) {
		perror("MXCFB_SEND_UPDATE");
		return;
	}
	if (wait)
		ioctl(fb_fd, MXCFB_WAIT_FOR_UPDATE_COMPLETE, &u.update_marker);
}

void ui_update(ui_rect r, enum ui_wave wave, int wait)
{
	if (wave == UI_DU)
		ghost++;
	send_update(r, wave, wave != UI_DU, wait);
}

void ui_update_clean(ui_rect r, int wait)
{
	/*
	 * Every pixel of the region, not only the changed ones: unchanged
	 * digits next to new ones would otherwise end up a different black.
	 * The flash stays inside the (small) region.
	 */
	send_update(r, UI_GC16, 1, wait);
}

void ui_refresh(int deep)
{
	ui_rect all = { 0, 0, W, H };

	if (deep)
		send_update(all, UI_INIT, 1, 1);
	send_update(all, UI_GC16, 1, 1);
	ghost = 0;
}

void ui_refresh_around(ui_snap *s, int deep)
{
	ui_rect k = s->r;
	int same = s->px != NULL;

	for (int y = 0; same && y < k.h; y++)
		same = !memcmp(s->px + y * k.w, fb + (k.y + y) * stride + k.x, k.w);
	ui_snap_drop(s);
	if (!same || !k.w || !k.h) {
		ui_refresh(deep);
		return;
	}
	/*
	 * One update for the whole screen, all at once: partial mode drives
	 * only the pixels that change (with the full GC16 waveform), so the
	 * unchanged logo does not flash.
	 */
	send_update((ui_rect){ 0, 0, W, H }, UI_GC16, 0, 1);
	ghost = 0;
}

int ui_ghost_count(void) { return ghost; }

int ui_snap_take(ui_snap *s, ui_rect r)
{
	s->r = clip(r);
	s->px = malloc((size_t)s->r.w * s->r.h + 1);
	if (!s->px)
		return -1;
	for (int y = 0; y < s->r.h; y++)
		memcpy(s->px + y * s->r.w, fb + (s->r.y + y) * stride + s->r.x, s->r.w);
	return 0;
}

/*
 * Refresh only the parts of the snapshot area that changed since
 * ui_snap_take(): changed pixel columns are grouped into spans (one span is
 * roughly one character; spans closer than MERGE px are joined), each span
 * gets a full update of its changed rows. Unchanged characters are not
 * touched; changed ones are driven completely, so all end up equally black.
 */
void ui_snap_drop(ui_snap *s)
{
	free(s->px);
	s->px = NULL;
}

#define MERGE 6
#define PAD 2
#define MAX_BOXES 12
void ui_update_changed(ui_snap *s, int wait)
{
	ui_rect r = s->r, box[MAX_BOXES], all = { 0, 0, 0, 0 };
	int x = 0, n = 0, too_many = 0;

	if (!s->px) {
		ui_update_clean(r, wait);
		return;
	}
	while (x < r.w) {
		int x0, x1, gap = 0, y0 = r.h, y1 = -1;

		/* next changed column */
		for (; x < r.w; x++) {
			int y;

			for (y = 0; y < r.h; y++)
				if (s->px[y * r.w + x] != fb[(r.y + y) * stride + r.x + x])
					break;
			if (y < r.h)
				break;
		}
		if (x >= r.w)
			break;
		x0 = x1 = x;
		for (; x < r.w && gap <= MERGE; x++) {
			int changed = 0;

			for (int y = 0; y < r.h; y++)
				if (s->px[y * r.w + x] != fb[(r.y + y) * stride + r.x + x]) {
					changed = 1;
					if (y < y0) y0 = y;
					if (y > y1) y1 = y;
				}
			if (changed) {
				x1 = x;
				gap = 0;
			} else {
				gap++;
			}
		}
		{
			ui_rect b = { r.x + x0 - PAD, r.y + y0 - PAD,
				      x1 - x0 + 1 + 2 * PAD, y1 - y0 + 1 + 2 * PAD };

			if (n < MAX_BOXES)
				box[n++] = b;
			else
				too_many = 1;
			if (!all.w) {
				all = b;
			} else {
				int ax1 = all.x + all.w, ay1 = all.y + all.h;

				if (b.x < all.x) all.x = b.x;
				if (b.y < all.y) all.y = b.y;
				if (b.x + b.w > ax1) ax1 = b.x + b.w;
				if (b.y + b.h > ay1) ay1 = b.y + b.h;
				all.w = ax1 - all.x;
				all.h = ay1 - all.y;
			}
		}
		x = x1 + 1;
	}
	if (too_many) {			/* big change: one box around it all */
		box[0] = all;
		n = 1;
	}
	for (int i = 0; i < n; i++) {
		if (getenv("TOLINO_UI_DEBUG"))
			fprintf(stderr, "ui: changed box x=%d y=%d w=%d h=%d\n",
				box[i].x, box[i].y, box[i].w, box[i].h);
		send_update(box[i], UI_GC16, 1, wait);
	}
	free(s->px);
	s->px = NULL;
}

int ui_overlay_open(ui_overlay *o, ui_rect r)
{
	o->r = clip(r);
	o->saved = malloc((size_t)o->r.w * o->r.h);
	if (!o->saved)
		return -1;
	for (int y = 0; y < o->r.h; y++)
		memcpy(o->saved + y * o->r.w, fb + (o->r.y + y) * stride + o->r.x,
		       o->r.w);
	return 0;
}

void ui_overlay_restore(ui_overlay *o)
{
	if (!o->saved)
		return;
	for (int y = 0; y < o->r.h; y++)
		memcpy(fb + (o->r.y + y) * stride + o->r.x, o->saved + y * o->r.w,
		       o->r.w);
	free(o->saved);
	o->saved = NULL;
}

void ui_overlay_close(ui_overlay *o)
{
	if (!o->saved)
		return;
	for (int y = 0; y < o->r.h; y++)
		memcpy(fb + (o->r.y + y) * stride + o->r.x, o->saved + y * o->r.w,
		       o->r.w);
	free(o->saved);
	o->saved = NULL;
	ui_update(o->r, UI_GC16, 1);
}

int ui_overlay_is_open(const ui_overlay *o) { return o->saved != NULL; }

void ui_button_draw(const ui_button *b, int pressed)
{
	ui_fill(b->r, pressed ? UI_BLACK : UI_WHITE);
	ui_frame(b->r, 3, UI_BLACK);
	ui_text_center(b->r, b->label, 1, pressed ? UI_WHITE : UI_BLACK);
}

void ui_slider_draw(const ui_slider *s)
{
	int range = s->max - s->min;
	int fill = range ? (s->value - s->min) * (s->r.w - 12) / range : 0;

	ui_fill(s->r, UI_WHITE);
	ui_frame(s->r, 3, UI_BLACK);
	ui_fill((ui_rect){ s->r.x + 6, s->r.y + 6, fill, s->r.h - 12 }, UI_BLACK);
	/* step marks below the track */
	for (int i = 0; i <= range; i++) {
		int x = s->r.x + 6 + i * (s->r.w - 12) / (range ? range : 1);

		ui_fill((ui_rect){ x - 1, s->r.y + s->r.h + 6, 3, 12 }, UI_BLACK);
	}
}

int ui_slider_value_at(const ui_slider *s, int x)
{
	int range = s->max - s->min;
	int pos = x - (s->r.x + 6);
	int inner = s->r.w - 12;
	int v;

	if (pos < 0)
		pos = 0;
	if (pos > inner)
		pos = inner;
	v = s->min + (pos * range + inner / 2) / inner;
	return v;
}

int ui_hit(ui_rect r, int x, int y)
{
	return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

ui_rect ui_centered(int w, int h)
{
	return (ui_rect){ (W - w) / 2, (H - h) / 2, w, h };
}

/* --- input --- */

/* one touch event per SYN_REPORT; returns 1 if *ev was filled */
#ifndef TOLINO_HOST
static int touch_read(ui_event *ev)
{
	struct input_event ie;

	while (read(touch_fd, &ie, sizeof(ie)) == sizeof(ie)) {
		if (ie.type == EV_ABS && ie.code == ABS_X) {
			t_x = ie.value; t_moved = 1;
		} else if (ie.type == EV_ABS && ie.code == ABS_Y) {
			t_y = ie.value; t_moved = 1;
		} else if (ie.type == EV_KEY && ie.code == BTN_TOUCH) {
			t_down = ie.value;
		} else if (ie.type == EV_SYN && ie.code == SYN_REPORT) {
			int was = t_prev_down, moved = t_moved;

			t_prev_down = t_down;
			t_moved = 0;
			ev->type = UI_EV_TOUCH;
			ev->x = t_x;
			ev->y = t_y;
			if (t_down && !was)
				ev->value = UI_TOUCH_DOWN;
			else if (!t_down && was)
				ev->value = UI_TOUCH_UP;
			else if (t_down && moved)
				ev->value = UI_TOUCH_MOVE;
			else
				continue;
			return 1;
		}
	}
	return 0;
}
#endif

#ifndef TOLINO_HOST
static int keys_read(ui_event *ev)
{
	struct input_event ie;

	while (read(keys_fd, &ie, sizeof(ie)) == sizeof(ie)) {
		if (ie.type != EV_KEY)
			continue;
		ev->type = UI_EV_KEY;
		ev->code = ie.code;
		ev->value = ie.value;
		return 1;
	}
	return 0;
}
#endif

#ifdef TOLINO_HOST
int ui_wait_event(ui_event *ev, int timeout_ms)
{
	long deadline = timeout_ms < 0 ? -1 : ui_now_ms() + timeout_ms;

	memset(ev, 0, sizeof(*ev));
	for (;;) {
		int left = deadline < 0 ? -1 : (int)(deadline - ui_now_ms());
		int type = 0, code = 0, value = 0, x = 0, y = 0;
		struct pollfd p[2] = {
			{ .fd = host_fd(), .events = POLLIN },
			{ .fd = extra_fd, .events = POLLIN },
		};

		if (ui_quit)
			return -1;
		if (host_event(&type, &code, &value, &x, &y)) {
			if (type < 0) {
				ui_quit = 1;
				return -1;
			}
			if (type == 1) {
				ev->type = UI_EV_KEY;
				ev->code = code;
				ev->value = value;
			} else {
				ev->type = UI_EV_TOUCH;
				ev->value = value == 1 ? UI_TOUCH_DOWN :
					    value == 0 ? UI_TOUCH_UP : UI_TOUCH_MOVE;
				ev->x = x;
				ev->y = y;
			}
			return 1;
		}
		if (deadline >= 0 && left <= 0) {
			ev->type = UI_EV_TIMEOUT;
			return 0;
		}
		if (poll(p, 2, host_poll_timeout(left)) < 0) {
			if (errno != EINTR)
				return -1;
			continue;
		}
		if (extra_fd >= 0 && (p[1].revents & POLLIN)) {
			ev->type = UI_EV_FD;
			ev->code = extra_fd;
			return 1;
		}
	}
}

void ui_flush_input(void)
{
	host_flush_input();
}
#else
int ui_wait_event(ui_event *ev, int timeout_ms)
{
	struct pollfd p[3] = {
		{ .fd = keys_fd, .events = POLLIN },
		{ .fd = touch_fd, .events = POLLIN },
		{ .fd = extra_fd, .events = POLLIN },
	};
	long deadline = timeout_ms < 0 ? -1 : ui_now_ms() + timeout_ms;

	memset(ev, 0, sizeof(*ev));
	for (;;) {
		int left = deadline < 0 ? -1 : (int)(deadline - ui_now_ms());

		if (ui_quit)
			return -1;

		/* drain what is already queued first */
		if (keys_fd >= 0 && keys_read(ev))
			return 1;
		if (touch_fd >= 0 && touch_read(ev))
			return 1;
		if (deadline >= 0 && left <= 0) {
			ev->type = UI_EV_TIMEOUT;
			return 0;
		}
		if (poll(p, 3, left) < 0) {
			if (errno != EINTR)
				return -1;
			continue;
		}
		if (extra_fd >= 0 && (p[2].revents & POLLIN)) {
			ev->type = UI_EV_FD;
			ev->code = extra_fd;
			return 1;
		}
	}
}

void ui_flush_input(void)
{
	struct input_event ie;

	while (keys_fd >= 0 && read(keys_fd, &ie, sizeof(ie)) == sizeof(ie))
		;
	while (touch_fd >= 0 && read(touch_fd, &ie, sizeof(ie)) == sizeof(ie))
		;
	t_down = t_prev_down = 0;
}
#endif
