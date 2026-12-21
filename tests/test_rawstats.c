// SPDX-License-Identifier: MIT
/*
 * Unit tests for rawstats: format table, CSI-2 unpacking, Bayer channel
 * mapping, statistics, stride handling and bounds checks. Host-only, no V4L2.
 */
#include "rawstats.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;

#define CHECK(cond, ...) do {						\
	checks++;							\
	if (!(cond)) {							\
		failures++;						\
		printf("FAIL %s:%d: ", __FILE__, __LINE__);		\
		printf(__VA_ARGS__);					\
		printf("\n");						\
	}								\
} while (0)

static unsigned int rng_state = 12345;

static unsigned int rnd(void)
{
	rng_state = rng_state * 1103515245u + 12345u;
	return (rng_state >> 16) & 0x7fff;
}

static void pack10(const uint16_t *px, unsigned int n, uint8_t *out)
{
	unsigned int i, k;

	for (i = 0; i < n; i += 4, out += 5) {
		out[4] = 0;
		for (k = 0; k < 4; k++) {
			out[k] = (uint8_t)(px[i + k] >> 2);
			out[4] |= (uint8_t)((px[i + k] & 3) << (2 * k));
		}
	}
}

static void pack12(const uint16_t *px, unsigned int n, uint8_t *out)
{
	unsigned int i;

	for (i = 0; i < n; i += 2, out += 3) {
		out[0] = (uint8_t)(px[i] >> 4);
		out[1] = (uint8_t)(px[i + 1] >> 4);
		out[2] = (uint8_t)((px[i] & 0xf) | ((px[i + 1] & 0xf) << 4));
	}
}

static void test_table(void)
{
	const struct rs_format *f = rs_format_find(RS_SRGGB10P);
	char s[5];

	CHECK(f && !strcmp(f->name, "SRGGB10P") && f->bits == 10, "SRGGB10P lookup");
	CHECK(rs_format_find(RS_FOURCC('N', 'V', '1', '2')) == NULL, "NV12 is not handled");
	rs_fourcc_str(RS_SGRBG10, s);
	CHECK(!strcmp(s, "BA10"), "fourcc string %s", s);
	rs_fourcc_str(RS_Y10, s);
	CHECK(!strcmp(s, "Y10 "), "fourcc string '%s'", s);
	CHECK(rs_line_bytes(f, 1920) == 2400, "RAW10P 1920 px = 2400 bytes");
	CHECK(rs_line_bytes(f, 1922) == 0, "RAW10P width not a multiple of 4 rejected");
	CHECK(rs_line_bytes(rs_format_find(RS_SRGGB12P), 1920) == 2880, "RAW12P line bytes");
	CHECK(rs_line_bytes(rs_format_find(RS_YUYV), 640) == 1280, "YUYV line bytes");
}

static void test_unpack_vectors(void)
{
	/* Hand-worked from the V4L2 pixfmt-srggb10p / srggb12p layouts */
	const uint8_t raw10[5] = { 0xff, 0x00, 0x55, 0xaa, 0x93 };
	const uint8_t raw12[3] = { 0xab, 0xcd, 0x21 };
	uint16_t out[4];

	rs_unpack_line(rs_format_find(RS_SRGGB10P), raw10, 4, out);
	CHECK(out[0] == 0x3ff && out[1] == 0x000 && out[2] == 0x155 && out[3] == 0x2aa,
	      "RAW10P vector: %03x %03x %03x %03x", out[0], out[1], out[2], out[3]);

	rs_unpack_line(rs_format_find(RS_SRGGB12P), raw12, 2, out);
	CHECK(out[0] == 0xab1 && out[1] == 0xcd2, "RAW12P vector: %03x %03x", out[0], out[1]);
}

static void test_unpack_roundtrip(void)
{
	enum { N = 4096 };
	uint16_t px[N], out[N];
	uint8_t packed[N * 2];
	unsigned int i, bad10 = 0, bad12 = 0;

	for (i = 0; i < N; i++)
		px[i] = (uint16_t)(rnd() & 0x3ff);
	pack10(px, N, packed);
	rs_unpack_line(rs_format_find(RS_SBGGR10P), packed, N, out);
	for (i = 0; i < N; i++)
		bad10 += out[i] != px[i];

	for (i = 0; i < N; i++)
		px[i] = (uint16_t)(rnd() & 0xfff);
	pack12(px, N, packed);
	rs_unpack_line(rs_format_find(RS_SBGGR12P), packed, N, out);
	for (i = 0; i < N; i++)
		bad12 += out[i] != px[i];

	CHECK(!bad10, "RAW10P round trip: %u of %d wrong", bad10, N);
	CHECK(!bad12, "RAW12P round trip: %u of %d wrong", bad12, N);
}

/* Fills a 16-bit LE Bayer frame where each tile position has a constant value. */
static uint8_t *bayer16(unsigned int w, unsigned int h, size_t stride, const uint16_t tile[4])
{
	uint8_t *buf = malloc(stride * h);
	unsigned int x, y;

	memset(buf, 0xee, stride * h);	/* padding bytes must be ignored */
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			uint16_t v = tile[((y & 1) << 1) | (x & 1)];

			buf[y * stride + 2 * x] = (uint8_t)(v & 0xff);
			buf[y * stride + 2 * x + 1] = (uint8_t)(v >> 8);
		}
	return buf;
}

static void test_bayer_channels(void)
{
	/* RGGB: tile positions are R, Gr, Gb, B */
	const uint16_t tile[4] = { 100, 200, 210, 300 };
	const unsigned int w = 16, h = 8;
	const size_t stride = 2 * w + 8;
	uint8_t *buf = bayer16(w, h, stride, tile);
	struct rs_stats st;
	char err[128];
	int r;

	r = rs_frame_stats(rs_format_find(RS_SRGGB10), buf, stride * h, w, h, stride, &st,
			   err, sizeof(err));
	CHECK(r == 0, "stats failed: %s", err);
	CHECK(st.nchan == 4, "4 Bayer channels");
	CHECK(!strcmp(st.ch[0].name, "R") && !strcmp(st.ch[1].name, "Gr") &&
	      !strcmp(st.ch[2].name, "Gb") && !strcmp(st.ch[3].name, "B"), "channel names");
	CHECK(st.ch[0].mean == 100 && st.ch[1].mean == 200 && st.ch[2].mean == 210 &&
	      st.ch[3].mean == 300, "RGGB means %.0f %.0f %.0f %.0f",
	      st.ch[0].mean, st.ch[1].mean, st.ch[2].mean, st.ch[3].mean);
	CHECK(st.ch[0].count == w * h / 4, "count per channel %llu",
	      (unsigned long long)st.ch[0].count);
	CHECK(st.max_code == 1023 && st.over_range == 0, "max code / over range");

	/* Same bytes read as GRBG: tile positions are Gr, R, B, Gb */
	r = rs_frame_stats(rs_format_find(RS_SGRBG10), buf, stride * h, w, h, stride, &st,
			   err, sizeof(err));
	CHECK(r == 0 && st.ch[0].mean == 200 && st.ch[1].mean == 100 && st.ch[2].mean == 300 &&
	      st.ch[3].mean == 210, "GRBG mapping R %.0f Gr %.0f Gb %.0f B %.0f",
	      st.ch[0].mean, st.ch[1].mean, st.ch[2].mean, st.ch[3].mean);

	/* BGGR: B, Gb, Gr, R */
	r = rs_frame_stats(rs_format_find(RS_SBGGR10), buf, stride * h, w, h, stride, &st,
			   err, sizeof(err));
	CHECK(r == 0 && st.ch[0].mean == 300 && st.ch[1].mean == 210 && st.ch[2].mean == 200 &&
	      st.ch[3].mean == 100, "BGGR mapping R %.0f Gr %.0f Gb %.0f B %.0f",
	      st.ch[0].mean, st.ch[1].mean, st.ch[2].mean, st.ch[3].mean);
	free(buf);
}

static void test_clip_and_range(void)
{
	const uint16_t tile[4] = { 1023, 50, 50, 0x8000 };	/* R clipped, B above 10 bits */
	const unsigned int w = 8, h = 4;
	uint8_t *buf = bayer16(w, h, 2 * w, tile);
	struct rs_stats st;
	char err[128];

	CHECK(rs_frame_stats(rs_format_find(RS_SRGGB10), buf, 2 * w * h, w, h, 0, &st,
			     err, sizeof(err)) == 0, "stats failed: %s", err);
	CHECK(fabs(st.ch[0].clipped_pct - 100.0) < 1e-9, "R fully clipped: %.2f",
	      st.ch[0].clipped_pct);
	CHECK(st.ch[1].clipped_pct == 0.0, "Gr not clipped");
	CHECK(st.over_range == w * h / 4, "over-range count %llu",
	      (unsigned long long)st.over_range);
	free(buf);
}

static void test_percentiles(void)
{
	/* GREY ramp 0..99, 100 lines: p01 = 0, p99 = 98, mean 49.5 */
	const unsigned int w = 100, h = 100;
	uint8_t *buf = malloc(w * h);
	struct rs_stats st;
	char err[128];
	unsigned int x, y;

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
			buf[y * w + x] = (uint8_t)x;
	CHECK(rs_frame_stats(rs_format_find(RS_GREY), buf, w * h, w, h, w, &st, err,
			     sizeof(err)) == 0, "stats failed: %s", err);
	CHECK(st.nchan == 1 && !strcmp(st.ch[0].name, "Y"), "mono channel");
	CHECK(st.ch[0].p01 == 0 && st.ch[0].p99 == 98, "p01 %u p99 %u", st.ch[0].p01,
	      st.ch[0].p99);
	CHECK(fabs(st.ch[0].mean - 49.5) < 1e-9, "mean %.3f", st.ch[0].mean);
	CHECK(st.ch[0].min == 0 && st.ch[0].max == 99, "min/max");
	free(buf);
}

static void test_yuv_luma(void)
{
	/* 4x2 YUYV: Y = 10, chroma = 200 (must not count) */
	uint8_t yuyv[16], uyvy[16];
	struct rs_stats st;
	char err[128];
	unsigned int i;

	for (i = 0; i < 16; i += 2) {
		yuyv[i] = 10;
		yuyv[i + 1] = 200;
		uyvy[i] = 200;
		uyvy[i + 1] = 10;
	}
	CHECK(rs_frame_stats(rs_format_find(RS_YUYV), yuyv, 16, 4, 2, 0, &st, err,
			     sizeof(err)) == 0 && st.ch[0].mean == 10 && st.ch[0].count == 8,
	      "YUYV luma mean %.1f", st.ch[0].mean);
	CHECK(rs_frame_stats(rs_format_find(RS_UYVY), uyvy, 16, 4, 2, 0, &st, err,
			     sizeof(err)) == 0 && st.ch[0].mean == 10, "UYVY luma mean %.1f",
	      st.ch[0].mean);
}

static void test_bounds(void)
{
	uint8_t buf[64] = { 0 };
	struct rs_stats st;
	char err[128];
	const struct rs_format *f = rs_format_find(RS_SRGGB10);

	CHECK(rs_frame_stats(f, buf, sizeof(buf), 8, 8, 0, &st, err, sizeof(err)) < 0,
	      "short buffer rejected");
	CHECK(strstr(err, "needs 128 bytes") != NULL, "message: %s", err);
	CHECK(rs_frame_stats(f, buf, sizeof(buf), 8, 2, 8, &st, err, sizeof(err)) < 0,
	      "stride smaller than a line rejected");
	CHECK(rs_frame_stats(rs_format_find(RS_SRGGB10P), buf, sizeof(buf), 6, 2, 0, &st, err,
			     sizeof(err)) < 0, "RAW10P width 6 rejected");
	/* Last line needs only line bytes, not a full stride */
	CHECK(rs_frame_stats(f, buf, 16 + 16, 8, 2, 16, &st, err, sizeof(err)) == 0,
	      "exact fit accepted: %s", err);
	CHECK(rs_frame_stats(f, buf, 16 + 15, 8, 2, 16, &st, err, sizeof(err)) < 0,
	      "one byte short rejected");
}

int main(void)
{
	test_table();
	test_unpack_vectors();
	test_unpack_roundtrip();
	test_bayer_channels();
	test_clip_and_range();
	test_percentiles();
	test_yuv_luma();
	test_bounds();
	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
