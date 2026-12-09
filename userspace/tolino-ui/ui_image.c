// SPDX-License-Identifier: GPL-2.0
/* PNG/JPEG loading for the ui framework (stb_image, public domain/MIT) */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "stb_image.h"

#include "ui.h"
#include <stdlib.h>

/*
 * Outdoor contrast: stretch the darkest 1 % to black and the lightest 1 % to
 * white, then an S-curve so mid-grays move apart (e-ink in sunlight shows
 * little difference between neighbouring gray levels).
 */
static void contrast(unsigned char *px, int n)
{
	long hist[256] = { 0 }, acc = 0;
	int lo = 0, hi = 255;
	unsigned char lut[256];

	for (int i = 0; i < n; i++)
		hist[px[i]]++;
	for (lo = 0; lo < 255 && (acc += hist[lo]) < n / 100; lo++)
		;
	acc = 0;
	for (hi = 255; hi > 0 && (acc += hist[hi]) < n / 100; hi--)
		;
	if (hi - lo < 32)		/* flat image: leave it */
		return;
	for (int v = 0; v < 256; v++) {
		double t = (double)(v - lo) / (hi - lo);

		if (t < 0) t = 0;
		if (t > 1) t = 1;
		/* smoothstep twice: strong S-curve */
		t = t * t * (3 - 2 * t);
		t = t * t * (3 - 2 * t) * 0.5 + t * 0.5;
		lut[v] = (unsigned char)(t * 255 + 0.5);
	}
	for (int i = 0; i < n; i++)
		px[i] = lut[px[i]];
}

int ui_image_load_file(ui_image *img, const char *path, int max_w, int max_h)
{
	int w, h, n, ow, oh, light = 0, opaque = 0;
	unsigned char *src = stbi_load(path, &w, &h, &n, 4);
	unsigned char *gray;

	img->px = NULL;
	if (!src)
		return -1;
	gray = malloc((size_t)w * h);
	if (!gray) {
		stbi_image_free(src);
		return -1;
	}
	/* light ink on transparent background? (navigation icons) */
	for (int i = 0; i < w * h; i++) {
		unsigned char *p = src + 4 * i;

		if (p[3] > 128) {
			opaque++;
			if ((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8 > 128)
				light++;
		}
	}
	for (int i = 0; i < w * h; i++) {
		unsigned char *p = src + 4 * i;
		int lum = (p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8;
		int a = p[3];

		if (opaque && opaque < w * h && light * 2 > opaque)
			gray[i] = 255 - a;			/* alpha as ink */
		else
			gray[i] = (lum * a + 255 * (255 - a)) / 255;	/* on white */
	}
	stbi_image_free(src);

	/* scale to fit (area average down, bilinear-ish nearest up) */
	if (w * max_h > h * max_w) {
		ow = max_w;
		oh = h * max_w / w;
	} else {
		oh = max_h;
		ow = w * max_h / h;
	}
	if (ow < 1) ow = 1;
	if (oh < 1) oh = 1;
	img->px = malloc((size_t)ow * oh);
	if (!img->px) {
		free(gray);
		return -1;
	}
	for (int y = 0; y < oh; y++)
		for (int x = 0; x < ow; x++) {
			int x0 = x * w / ow, x1 = (x + 1) * w / ow;
			int y0 = y * h / oh, y1 = (y + 1) * h / oh;
			long sum = 0, cnt = 0;

			if (x1 <= x0) x1 = x0 + 1;
			if (y1 <= y0) y1 = y0 + 1;
			for (int yy = y0; yy < y1 && yy < h; yy++)
				for (int xx = x0; xx < x1 && xx < w; xx++) {
					sum += gray[yy * w + xx];
					cnt++;
				}
			img->px[y * ow + x] = cnt ? sum / cnt : 255;
		}
	free(gray);
	contrast(img->px, ow * oh);
	img->w = ow;
	img->h = oh;
	return 0;
}
