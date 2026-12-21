// SPDX-License-Identifier: MIT
/*
 * rawstats: pixel format table, line unpacking and per-channel statistics
 * for raw camera frames.
 */
#include "rawstats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HIST_BINS 65536u

static const struct rs_format formats[] = {
	{ RS_SBGGR8,   "SBGGR8",   RS_KIND_BAYER,  RS_PACK_8,       8,  "BGGR" },
	{ RS_SGBRG8,   "SGBRG8",   RS_KIND_BAYER,  RS_PACK_8,       8,  "GBRG" },
	{ RS_SGRBG8,   "SGRBG8",   RS_KIND_BAYER,  RS_PACK_8,       8,  "GRBG" },
	{ RS_SRGGB8,   "SRGGB8",   RS_KIND_BAYER,  RS_PACK_8,       8,  "RGGB" },
	{ RS_SBGGR10,  "SBGGR10",  RS_KIND_BAYER,  RS_PACK_16LE,    10, "BGGR" },
	{ RS_SGBRG10,  "SGBRG10",  RS_KIND_BAYER,  RS_PACK_16LE,    10, "GBRG" },
	{ RS_SGRBG10,  "SGRBG10",  RS_KIND_BAYER,  RS_PACK_16LE,    10, "GRBG" },
	{ RS_SRGGB10,  "SRGGB10",  RS_KIND_BAYER,  RS_PACK_16LE,    10, "RGGB" },
	{ RS_SBGGR10P, "SBGGR10P", RS_KIND_BAYER,  RS_PACK_CSI2_10, 10, "BGGR" },
	{ RS_SGBRG10P, "SGBRG10P", RS_KIND_BAYER,  RS_PACK_CSI2_10, 10, "GBRG" },
	{ RS_SGRBG10P, "SGRBG10P", RS_KIND_BAYER,  RS_PACK_CSI2_10, 10, "GRBG" },
	{ RS_SRGGB10P, "SRGGB10P", RS_KIND_BAYER,  RS_PACK_CSI2_10, 10, "RGGB" },
	{ RS_SBGGR12,  "SBGGR12",  RS_KIND_BAYER,  RS_PACK_16LE,    12, "BGGR" },
	{ RS_SGBRG12,  "SGBRG12",  RS_KIND_BAYER,  RS_PACK_16LE,    12, "GBRG" },
	{ RS_SGRBG12,  "SGRBG12",  RS_KIND_BAYER,  RS_PACK_16LE,    12, "GRBG" },
	{ RS_SRGGB12,  "SRGGB12",  RS_KIND_BAYER,  RS_PACK_16LE,    12, "RGGB" },
	{ RS_SBGGR12P, "SBGGR12P", RS_KIND_BAYER,  RS_PACK_CSI2_12, 12, "BGGR" },
	{ RS_SGBRG12P, "SGBRG12P", RS_KIND_BAYER,  RS_PACK_CSI2_12, 12, "GBRG" },
	{ RS_SGRBG12P, "SGRBG12P", RS_KIND_BAYER,  RS_PACK_CSI2_12, 12, "GRBG" },
	{ RS_SRGGB12P, "SRGGB12P", RS_KIND_BAYER,  RS_PACK_CSI2_12, 12, "RGGB" },
	{ RS_SBGGR16,  "SBGGR16",  RS_KIND_BAYER,  RS_PACK_16LE,    16, "BGGR" },
	{ RS_SGBRG16,  "SGBRG16",  RS_KIND_BAYER,  RS_PACK_16LE,    16, "GBRG" },
	{ RS_SGRBG16,  "SGRBG16",  RS_KIND_BAYER,  RS_PACK_16LE,    16, "GRBG" },
	{ RS_SRGGB16,  "SRGGB16",  RS_KIND_BAYER,  RS_PACK_16LE,    16, "RGGB" },
	{ RS_GREY,     "GREY",     RS_KIND_MONO,   RS_PACK_8,       8,  NULL },
	{ RS_Y10,      "Y10",      RS_KIND_MONO,   RS_PACK_16LE,    10, NULL },
	{ RS_Y12,      "Y12",      RS_KIND_MONO,   RS_PACK_16LE,    12, NULL },
	{ RS_Y16,      "Y16",      RS_KIND_MONO,   RS_PACK_16LE,    16, NULL },
	{ RS_YUYV,     "YUYV",     RS_KIND_YUV422, RS_PACK_YUYV,    8,  NULL },
	{ RS_UYVY,     "UYVY",     RS_KIND_YUV422, RS_PACK_UYVY,    8,  NULL },
};

const struct rs_format *rs_format_find(uint32_t fourcc)
{
	size_t i;

	for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
		if (formats[i].fourcc == fourcc)
			return &formats[i];
	return NULL;
}

size_t rs_line_bytes(const struct rs_format *f, unsigned int width)
{
	if (!width)
		return 0;

	switch (f->pack) {
	case RS_PACK_8:
		return width;
	case RS_PACK_16LE:
		return (size_t)width * 2;
	case RS_PACK_CSI2_10:
		return width % 4 ? 0 : (size_t)width / 4 * 5;
	case RS_PACK_CSI2_12:
		return width % 2 ? 0 : (size_t)width / 2 * 3;
	case RS_PACK_YUYV:
	case RS_PACK_UYVY:
		return width % 2 ? 0 : (size_t)width * 2;
	}
	return 0;
}

void rs_unpack_line(const struct rs_format *f, const uint8_t *src, unsigned int width,
		    uint16_t *dst)
{
	unsigned int x;

	switch (f->pack) {
	case RS_PACK_8:
		for (x = 0; x < width; x++)
			dst[x] = src[x];
		break;
	case RS_PACK_16LE:
		/* Not masked on purpose: bits above the depth show up as over-range. */
		for (x = 0; x < width; x++)
			dst[x] = (uint16_t)(src[2 * x] | (src[2 * x + 1] << 8));
		break;
	case RS_PACK_CSI2_10:
		/* Bytes 0-3: bits 9..2 of pixels 0-3. Byte 4: bits 1..0, pixel 0 in the LSBs. */
		for (x = 0; x < width; x += 4, src += 5) {
			unsigned int i;

			for (i = 0; i < 4; i++)
				dst[x + i] = (uint16_t)((src[i] << 2) | ((src[4] >> (2 * i)) & 0x3));
		}
		break;
	case RS_PACK_CSI2_12:
		/* Bytes 0-1: bits 11..4 of pixels 0-1. Byte 2: bits 3..0, pixel 0 in the low nibble. */
		for (x = 0; x < width; x += 2, src += 3) {
			dst[x] = (uint16_t)((src[0] << 4) | (src[2] & 0x0f));
			dst[x + 1] = (uint16_t)((src[1] << 4) | (src[2] >> 4));
		}
		break;
	case RS_PACK_YUYV:
		for (x = 0; x < width; x++)
			dst[x] = src[2 * x];
		break;
	case RS_PACK_UYVY:
		for (x = 0; x < width; x++)
			dst[x] = src[2 * x + 1];
		break;
	}
}

/* Maps the 2x2 tile position (row * 2 + column) to the output channel R, Gr, Gb, B. */
static void bayer_map(const char *cfa, unsigned int map[4])
{
	unsigned int pos;

	for (pos = 0; pos < 4; pos++) {
		/* The other pixel on the same row of the tile */
		char other = cfa[(pos & 2) | (~pos & 1)];

		switch (cfa[pos]) {
		case 'R':
			map[pos] = 0;
			break;
		case 'B':
			map[pos] = 3;
			break;
		default:
			map[pos] = other == 'R' ? 1 : 2;
			break;
		}
	}
}

static uint32_t percentile(const uint32_t *hist, uint64_t count, unsigned int pct)
{
	uint64_t target = (count * pct + 99) / 100;
	uint64_t cum = 0;
	uint32_t v;

	if (!target)
		target = 1;
	for (v = 0; v < HIST_BINS; v++) {
		cum += hist[v];
		if (cum >= target)
			return v;
	}
	return HIST_BINS - 1;
}

int rs_frame_stats(const struct rs_format *f, const uint8_t *buf, size_t buflen,
		   unsigned int width, unsigned int height, size_t stride,
		   struct rs_stats *out, char *err, size_t errlen)
{
	static const char *const bayer_names[RS_MAX_CHAN] = { "R", "Gr", "Gb", "B" };
	size_t lb = rs_line_bytes(f, width);
	unsigned int map[4] = { 0, 0, 0, 0 };
	uint64_t sum[RS_MAX_CHAN] = { 0 };
	uint32_t *hist;
	uint16_t *line;
	unsigned int x, y, c;

	memset(out, 0, sizeof(*out));
	if (!lb || !height) {
		snprintf(err, errlen, "invalid size %ux%u for %s", width, height, f->name);
		return -1;
	}
	if (!stride)
		stride = lb;
	if (stride < lb) {
		snprintf(err, errlen, "stride %zu is smaller than one line (%zu bytes)", stride, lb);
		return -1;
	}
	if ((size_t)(height - 1) * stride + lb > buflen) {
		snprintf(err, errlen, "frame needs %zu bytes, buffer holds %zu",
			 (size_t)(height - 1) * stride + lb, buflen);
		return -1;
	}
	if (f->kind == RS_KIND_BAYER && (width < 2 || height < 2)) {
		snprintf(err, errlen, "a Bayer frame needs at least 2x2 pixels");
		return -1;
	}

	hist = calloc((size_t)RS_MAX_CHAN * HIST_BINS, sizeof(*hist));
	line = malloc((size_t)width * sizeof(*line));
	if (!hist || !line) {
		free(hist);
		free(line);
		snprintf(err, errlen, "out of memory");
		return -1;
	}

	if (f->kind == RS_KIND_BAYER) {
		bayer_map(f->cfa, map);
		out->nchan = 4;
		for (c = 0; c < 4; c++)
			strcpy(out->ch[c].name, bayer_names[c]);
	} else {
		out->nchan = 1;
		strcpy(out->ch[0].name, "Y");
	}

	for (y = 0; y < height; y++) {
		rs_unpack_line(f, buf + (size_t)y * stride, width, line);
		for (x = 0; x < width; x++) {
			c = f->kind == RS_KIND_BAYER ? map[((y & 1) << 1) | (x & 1)] : 0;
			hist[(size_t)c * HIST_BINS + line[x]]++;
			sum[c] += line[x];
		}
	}

	out->max_code = f->bits >= 16 ? 0xffff : (1u << f->bits) - 1;
	for (c = 0; c < out->nchan; c++) {
		const uint32_t *h = hist + (size_t)c * HIST_BINS;
		struct rs_chan *ch = &out->ch[c];
		uint32_t v;

		for (v = 0; v < HIST_BINS; v++)
			ch->count += h[v];
		if (!ch->count)
			continue;
		for (v = 0; !h[v]; v++)
			;
		ch->min = v;
		for (v = HIST_BINS - 1; !h[v]; v--)
			;
		ch->max = v;
		ch->mean = (double)sum[c] / (double)ch->count;
		ch->p01 = percentile(h, ch->count, 1);
		ch->p99 = percentile(h, ch->count, 99);
		ch->clipped_pct = 100.0 * (double)h[out->max_code] / (double)ch->count;
		for (v = out->max_code + 1; v < HIST_BINS; v++)
			out->over_range += h[v];
	}

	free(hist);
	free(line);
	return 0;
}

void rs_fourcc_str(uint32_t fourcc, char s[5])
{
	unsigned int i;

	for (i = 0; i < 4; i++) {
		char ch = (char)((fourcc >> (8 * i)) & 0xff);

		s[i] = (ch >= 0x20 && ch < 0x7f) ? ch : '.';
	}
	s[4] = '\0';
}
