/*
 * Soie - the 2D canvas: the bitmap of a <canvas> element and what
 * draws on it. The script extension builds CanvasRenderingContext2D
 * on these; the engine paints the bitmap in the element's box.
 *
 * A canvas' bitmap is made at the first call that names its element,
 * as large as its width and height attributes say (300 x 150 without
 * them, 8192 a side and 16 million pixels at most: past that, and past
 * the memory all bitmaps of the process may take, it has no pixels and
 * nothing is drawn). It goes with its element.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef SOIE_CANVAS_H
#define SOIE_CANVAS_H

#include <stddef.h>
#include "dom.h"

/*
 * soie_canvas_op(): one call of the 2D context, its numbers in a[0..n).
 * Coordinates are the context's (user space): paths take the transform
 * as they are built, paints, line widths and images when they are
 * drawn. What is missing from a is 0; numbers that are not finite make
 * the call do nothing, as the standard says.
 */
enum {
	/* a new bitmap, transparent, of the element's size now, and the
	 * state of a new context: canvas.width = ..., reset() */
	SOIE_CANVAS_RESET,
	/* the clip is kept, taken back: the rest of the state is the
	 * caller's to keep (SOIE_CANVAS_STATE says it again) */
	SOIE_CANVAS_SAVE,
	SOIE_CANVAS_RESTORE,
	SOIE_CANVAS_TRANSFORM,	/* a b c d e f: the transform is this now */
	/*
	 * line width, cap (0 butt, 1 round, 2 square), join (0 miter, 1
	 * round, 2 bevel), miter limit, global alpha, composite
	 * operation (SOIE_CANVAS_OP_*), dash offset, shadow blur, shadow
	 * offset x and y, shadow color r g b a (0 to 255), image
	 * smoothing (0 or 1), then the dashes (an even count)
	 */
	SOIE_CANVAS_STATE,
	/* which (0 fill, 1 stroke), r g b a (0 to 255) */
	SOIE_CANVAS_COLOR,
	/*
	 * which, kind (1 linear: x0 y0 x1 y1 next; 2 radial: x0 y0 r0
	 * x1 y1 r1; 3 conic: angle x y), then its stops: offset r g b a
	 * each
	 */
	SOIE_CANVAS_GRADIENT,
	SOIE_CANVAS_BEGIN,	/* beginPath() */
	SOIE_CANVAS_MOVE,	/* x y */
	SOIE_CANVAS_LINE,	/* x y */
	SOIE_CANVAS_QUAD,	/* cpx cpy x y */
	SOIE_CANVAS_CUBIC,	/* cp1x cp1y cp2x cp2y x y */
	SOIE_CANVAS_ARC,	/* x y rx ry rotation start end ccw */
	SOIE_CANVAS_ARC_TO,	/* x1 y1 x2 y2 r */
	SOIE_CANVAS_RECT,	/* x y w h */
	SOIE_CANVAS_ROUND_RECT,	/* x y w h, radii x and y: top left, top
				 * right, bottom right, bottom left */
	SOIE_CANVAS_CLOSE,
	SOIE_CANVAS_FILL,	/* evenodd */
	SOIE_CANVAS_STROKE,
	SOIE_CANVAS_CLIP,	/* evenodd */
	SOIE_CANVAS_CLEAR_RECT,	/* x y w h */
	SOIE_CANVAS_FILL_RECT,
	SOIE_CANVAS_STROKE_RECT,
	/* x y evenodd, x y: 1 when the point (bitmap pixels) is in the
	 * path, on its stroke */
	SOIE_CANVAS_IN_PATH,
	SOIE_CANVAS_IN_STROKE,
	/* the path and a spare one change places: a Path2D is built
	 * (SOIE_CANVAS_BEGIN first) and used between two of these */
	SOIE_CANVAS_SWAP_PATH,
	SOIE_CANVAS_TAINTED	/* 1 when its pixels may not be read */
};

/* globalCompositeOperation, in the standard's order */
enum {
	SOIE_CANVAS_OP_OVER, SOIE_CANVAS_OP_IN, SOIE_CANVAS_OP_OUT,
	SOIE_CANVAS_OP_ATOP, SOIE_CANVAS_OP_DEST_OVER,
	SOIE_CANVAS_OP_DEST_IN, SOIE_CANVAS_OP_DEST_OUT,
	SOIE_CANVAS_OP_DEST_ATOP, SOIE_CANVAS_OP_LIGHTER,
	SOIE_CANVAS_OP_COPY, SOIE_CANVAS_OP_XOR, SOIE_CANVAS_OP_MULTIPLY,
	SOIE_CANVAS_OP_SCREEN, SOIE_CANVAS_OP_OVERLAY,
	SOIE_CANVAS_OP_DARKEN, SOIE_CANVAS_OP_LIGHTEN,
	SOIE_CANVAS_OP_DODGE, SOIE_CANVAS_OP_BURN,
	SOIE_CANVAS_OP_HARD_LIGHT, SOIE_CANVAS_OP_SOFT_LIGHT,
	SOIE_CANVAS_OP_DIFFERENCE, SOIE_CANVAS_OP_EXCLUSION,
	SOIE_CANVAS_OP_HUE, SOIE_CANVAS_OP_SATURATION, SOIE_CANVAS_OP_COLOR,
	SOIE_CANVAS_OP_LUMINOSITY
};

double soie_canvas_op(soie_node *el, int op, const double *a, int n);

/* A CSS color for the element (currentcolor is its own) into rgba,
 * straight alpha; 0 when css is not a color. */
int soie_canvas_color(const soie_node *el, const char *css,
	unsigned char rgba[4]);

/*
 * Text in font, a `font` shorthand value (relative sizes against the
 * element's): how 0 fills it and 1 strokes it at x, y, no wider than
 * max when max is positive; 2 only measures, 4 measures the ink (m
 * gets four numbers: its reach left, right, above and below the point).
 * align is 0 left, 1
 * center, 2 right; baseline 0 alphabetic, 1 top, 2 hanging, 3 middle,
 * 4 ideographic, 5 bottom. m, when not NULL, gets eight numbers: the
 * width, the text's reach left, right, above and below the point, how
 * far under the point the alphabetic baseline is, and the em box's
 * ascent and descent from that baseline. -1 when font is not a font
 * value (how 3 asks only that).
 */
int soie_canvas_text(soie_node *el, int how, const char *font,
	const char *text, size_t len, double x, double y, double max,
	int align, int baseline, double *m);

/*
 * An image a script fetched for element el (an <img>): decoded, its
 * natural size in w and h, and kept for the canvases that draw it (its
 * file, decoded again then, when no canvas takes it at once).
 * clean: its pixels may be read by the page (same origin, or CORS said
 * so); a canvas that draws another one is tainted. -1 when the bytes
 * are no image: one too large for a canvas is still an image.
 */
int soie_canvas_image(soie_node *el, const void *data, size_t len,
	int clean, int *w, int *h);

/* The natural size of what el draws as: a canvas' bitmap, an image
 * given by soie_canvas_image() or shown by the page. -1 when it has
 * nothing to draw (yet). */
int soie_canvas_size(soie_node *el, int *w, int *h);

/* drawImage(): the rect r[0..3] (x y w h) of src's pixels into the
 * rect r[4..7] of el's space. -1 when src has nothing to draw. */
int soie_canvas_draw(soie_node *el, soie_node *src, const double *r);

/* createPattern(): src's pixels now are which's paint (0 fill, 1
 * stroke), repeated along x (repeat & 1) and y (repeat & 2) from the
 * origin. -1 when src has nothing to draw. */
int soie_canvas_pattern(soie_node *el, int which, soie_node *src,
	int repeat);

/*
 * getImageData() and putImageData(): the w x h pixels at x, y, straight
 * RGBA, out of the bitmap into rgba or from it (put), then only those
 * of the rect dirty[0..3] (x y w h, in the data) when dirty is not
 * NULL. Pixels out of the bitmap read transparent. -1 when the canvas
 * is tainted and its pixels may not be read.
 */
int soie_canvas_pixels(soie_node *el, int put, int x, int y, int w, int h,
	unsigned char *rgba, const int *dirty);

/* toDataURL(), toBlob(): the bitmap as a PNG file, or a JPEG one of
 * that quality (0 to 1) when jpeg is set; to free. NULL when the
 * canvas is tainted, has no pixels or memory lacks. */
unsigned char *soie_canvas_encode(soie_node *el, int jpeg, double quality,
	size_t *len);

/*
 * For a host whose scripts are collected: the bitmaps are in a budget,
 * and an element out of the tree lives as long as its document.
 * soie_canvas_forget(): no script holds el any more; if it is in no
 * tree, its canvas or its image gives its memory back.
 * soie_canvas_starved(): 1 when el's canvas has no bitmap because the
 * budget is spent, once for each size it takes: the host collects and
 * calls again, which tries the bitmap again.
 */
void soie_canvas_forget(const soie_node *el);
int soie_canvas_starved(soie_node *el);

#endif
