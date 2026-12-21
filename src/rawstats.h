/* SPDX-License-Identifier: MIT */
/*
 * rawstats: pixel format table, line unpacking and per-channel statistics
 * for raw camera frames. No V4L2 or OS dependency, so it can be unit tested
 * on any host.
 */
#ifndef RAWSTATS_H
#define RAWSTATS_H

#include <stddef.h>
#include <stdint.h>

/* Same value as the kernel's v4l2_fourcc() */
#define RS_FOURCC(a, b, c, d) \
	((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

/* Bayer, 8 bit */
#define RS_SBGGR8	RS_FOURCC('B', 'A', '8', '1')
#define RS_SGBRG8	RS_FOURCC('G', 'B', 'R', 'G')
#define RS_SGRBG8	RS_FOURCC('G', 'R', 'B', 'G')
#define RS_SRGGB8	RS_FOURCC('R', 'G', 'G', 'B')
/* Bayer, 10 bit in 16-bit little-endian words */
#define RS_SBGGR10	RS_FOURCC('B', 'G', '1', '0')
#define RS_SGBRG10	RS_FOURCC('G', 'B', '1', '0')
#define RS_SGRBG10	RS_FOURCC('B', 'A', '1', '0')
#define RS_SRGGB10	RS_FOURCC('R', 'G', '1', '0')
/* Bayer, 10 bit, MIPI CSI-2 packed (4 pixels in 5 bytes) */
#define RS_SBGGR10P	RS_FOURCC('p', 'B', 'A', 'A')
#define RS_SGBRG10P	RS_FOURCC('p', 'G', 'A', 'A')
#define RS_SGRBG10P	RS_FOURCC('p', 'g', 'A', 'A')
#define RS_SRGGB10P	RS_FOURCC('p', 'R', 'A', 'A')
/* Bayer, 12 bit in 16-bit little-endian words */
#define RS_SBGGR12	RS_FOURCC('B', 'G', '1', '2')
#define RS_SGBRG12	RS_FOURCC('G', 'B', '1', '2')
#define RS_SGRBG12	RS_FOURCC('B', 'A', '1', '2')
#define RS_SRGGB12	RS_FOURCC('R', 'G', '1', '2')
/* Bayer, 12 bit, MIPI CSI-2 packed (2 pixels in 3 bytes) */
#define RS_SBGGR12P	RS_FOURCC('p', 'B', 'C', 'C')
#define RS_SGBRG12P	RS_FOURCC('p', 'G', 'C', 'C')
#define RS_SGRBG12P	RS_FOURCC('p', 'g', 'C', 'C')
#define RS_SRGGB12P	RS_FOURCC('p', 'R', 'C', 'C')
/* Bayer, 16 bit */
#define RS_SBGGR16	RS_FOURCC('B', 'Y', 'R', '2')
#define RS_SGBRG16	RS_FOURCC('G', 'B', '1', '6')
#define RS_SGRBG16	RS_FOURCC('G', 'R', '1', '6')
#define RS_SRGGB16	RS_FOURCC('R', 'G', '1', '6')
/* Monochrome */
#define RS_GREY		RS_FOURCC('G', 'R', 'E', 'Y')
#define RS_Y10		RS_FOURCC('Y', '1', '0', ' ')
#define RS_Y12		RS_FOURCC('Y', '1', '2', ' ')
#define RS_Y16		RS_FOURCC('Y', '1', '6', ' ')
/* Packed YUV 4:2:2 (statistics on luma only) */
#define RS_YUYV		RS_FOURCC('Y', 'U', 'Y', 'V')
#define RS_UYVY		RS_FOURCC('U', 'Y', 'V', 'Y')

enum rs_kind { RS_KIND_BAYER, RS_KIND_MONO, RS_KIND_YUV422 };

enum rs_pack {
	RS_PACK_8,		/* one byte per sample */
	RS_PACK_16LE,		/* little-endian 16-bit word, value LSB-aligned */
	RS_PACK_CSI2_10,	/* 4 pixels in 5 bytes */
	RS_PACK_CSI2_12,	/* 2 pixels in 3 bytes */
	RS_PACK_YUYV,		/* Y U Y V: luma at even bytes */
	RS_PACK_UYVY,		/* U Y V Y: luma at odd bytes */
};

struct rs_format {
	uint32_t fourcc;
	const char *name;
	enum rs_kind kind;
	enum rs_pack pack;
	unsigned int bits;	/* significant bits per sample */
	const char *cfa;	/* colour filter order of the 2x2 tile, e.g. "RGGB"; NULL if not Bayer */
};

#define RS_MAX_CHAN 4

struct rs_chan {
	char name[3];		/* "R", "Gr", "Gb", "B" or "Y" */
	uint64_t count;
	double mean;
	uint32_t min, max;
	uint32_t p01, p99;	/* 1st and 99th percentile */
	double clipped_pct;	/* samples at the top code of the bit depth */
};

struct rs_stats {
	unsigned int nchan;
	struct rs_chan ch[RS_MAX_CHAN];
	uint32_t max_code;	/* (1 << bits) - 1 */
	uint64_t over_range;	/* samples above max_code: data not LSB-aligned? */
};

/* Returns the table entry for a fourcc, or NULL if the format is not handled. */
const struct rs_format *rs_format_find(uint32_t fourcc);

/* Bytes needed for one line of 'width' pixels, or 0 if width is invalid for the packing. */
size_t rs_line_bytes(const struct rs_format *f, unsigned int width);

/* Unpacks one line into 'width' samples (luma only for YUV). */
void rs_unpack_line(const struct rs_format *f, const uint8_t *src, unsigned int width,
		    uint16_t *dst);

/*
 * Computes per-channel statistics of one frame.
 * stride is bytes per line (0 = tightly packed). buflen is the number of valid
 * bytes in buf. Returns 0, or -1 with a message in err if the frame does not fit.
 */
int rs_frame_stats(const struct rs_format *f, const uint8_t *buf, size_t buflen,
		   unsigned int width, unsigned int height, size_t stride,
		   struct rs_stats *out, char *err, size_t errlen);

/* Writes a printable fourcc (5 bytes including the terminator) into s. */
void rs_fourcc_str(uint32_t fourcc, char s[5]);

#endif /* RAWSTATS_H */
