// SPDX-License-Identifier: MIT
/*
 * camcheck: camera bring-up check for V4L2 capture devices.
 *
 * Streams frames by mmap and reports what you look at when a new sensor first
 * produces data: frame timing, dropped, short and error-flagged frames, and
 * per-channel raw statistics of the last frame (black level, clipping, Gr/Gb
 * balance, samples outside the bit depth).
 *
 * Exit status: 0 = all checks passed, 1 = error (no device, no frames),
 * 2 = frames arrived but a check failed.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <linux/videodev2.h>

#include "rawstats.h"

/* The portable table in rawstats.h must agree with the kernel headers. */
_Static_assert(RS_SBGGR8 == V4L2_PIX_FMT_SBGGR8, "SBGGR8");
_Static_assert(RS_SGBRG8 == V4L2_PIX_FMT_SGBRG8, "SGBRG8");
_Static_assert(RS_SGRBG8 == V4L2_PIX_FMT_SGRBG8, "SGRBG8");
_Static_assert(RS_SRGGB8 == V4L2_PIX_FMT_SRGGB8, "SRGGB8");
_Static_assert(RS_SBGGR10 == V4L2_PIX_FMT_SBGGR10, "SBGGR10");
_Static_assert(RS_SGBRG10 == V4L2_PIX_FMT_SGBRG10, "SGBRG10");
_Static_assert(RS_SGRBG10 == V4L2_PIX_FMT_SGRBG10, "SGRBG10");
_Static_assert(RS_SRGGB10 == V4L2_PIX_FMT_SRGGB10, "SRGGB10");
_Static_assert(RS_SBGGR10P == V4L2_PIX_FMT_SBGGR10P, "SBGGR10P");
_Static_assert(RS_SGBRG10P == V4L2_PIX_FMT_SGBRG10P, "SGBRG10P");
_Static_assert(RS_SGRBG10P == V4L2_PIX_FMT_SGRBG10P, "SGRBG10P");
_Static_assert(RS_SRGGB10P == V4L2_PIX_FMT_SRGGB10P, "SRGGB10P");
_Static_assert(RS_SBGGR12 == V4L2_PIX_FMT_SBGGR12, "SBGGR12");
_Static_assert(RS_SGBRG12 == V4L2_PIX_FMT_SGBRG12, "SGBRG12");
_Static_assert(RS_SGRBG12 == V4L2_PIX_FMT_SGRBG12, "SGRBG12");
_Static_assert(RS_SRGGB12 == V4L2_PIX_FMT_SRGGB12, "SRGGB12");
_Static_assert(RS_SBGGR12P == V4L2_PIX_FMT_SBGGR12P, "SBGGR12P");
_Static_assert(RS_SGBRG12P == V4L2_PIX_FMT_SGBRG12P, "SGBRG12P");
_Static_assert(RS_SGRBG12P == V4L2_PIX_FMT_SGRBG12P, "SGRBG12P");
_Static_assert(RS_SRGGB12P == V4L2_PIX_FMT_SRGGB12P, "SRGGB12P");
_Static_assert(RS_SBGGR16 == V4L2_PIX_FMT_SBGGR16, "SBGGR16");
_Static_assert(RS_SGBRG16 == V4L2_PIX_FMT_SGBRG16, "SGBRG16");
_Static_assert(RS_SGRBG16 == V4L2_PIX_FMT_SGRBG16, "SGRBG16");
_Static_assert(RS_SRGGB16 == V4L2_PIX_FMT_SRGGB16, "SRGGB16");
_Static_assert(RS_GREY == V4L2_PIX_FMT_GREY, "GREY");
_Static_assert(RS_Y10 == V4L2_PIX_FMT_Y10, "Y10");
_Static_assert(RS_Y12 == V4L2_PIX_FMT_Y12, "Y12");
_Static_assert(RS_Y16 == V4L2_PIX_FMT_Y16, "Y16");
_Static_assert(RS_YUYV == V4L2_PIX_FMT_YUYV, "YUYV");
_Static_assert(RS_UYVY == V4L2_PIX_FMT_UYVY, "UYVY");

#define MAX_BUFS	16
#define MAX_WARN	16
#define WARN_LEN	200

struct opts {
	const char *dev;
	uint32_t fourcc;
	unsigned int width, height;
	unsigned int frames;
	unsigned int nbufs;
	unsigned int skip;
	int timeout_ms;
	unsigned int max_drop;
	const char *out;
	int list, json, quiet;
};

struct mapping {
	void *start;
	size_t length;
};

struct cam {
	int fd;
	int mplane;
	enum v4l2_buf_type type;
	struct mapping bufs[MAX_BUFS];
	unsigned int nbufs;
	uint32_t fourcc;
	unsigned int width, height, num_planes;
	size_t stride, sizeimage;
	char driver[33], card[33], bus[33];
};

struct frame {
	unsigned int index;
	uint32_t seq;
	uint32_t flags;
	uint64_t ts_us;
	size_t bytesused;
	size_t offset;
};

static volatile sig_atomic_t stop_requested;

static char warnings[MAX_WARN][WARN_LEN];
static unsigned int nwarn;

static void on_signal(int sig)
{
	(void)sig;
	stop_requested = 1;
}

__attribute__((format(printf, 1, 2)))
static void add_warning(const char *fmt, ...)
{
	va_list ap;

	if (nwarn >= MAX_WARN)
		return;
	va_start(ap, fmt);
	vsnprintf(warnings[nwarn++], WARN_LEN, fmt, ap);
	va_end(ap);
}

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;

	do
		r = ioctl(fd, req, arg);
	while (r < 0 && errno == EINTR);
	return r;
}

static int fail(const char *what)
{
	fprintf(stderr, "camcheck: %s: %s\n", what, strerror(errno));
	return -1;
}

static void copy_str(char *dst, size_t dlen, const uint8_t *src, size_t slen)
{
	size_t n = strnlen((const char *)src, slen);

	if (n >= dlen)
		n = dlen - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

static int cam_open(struct cam *c, const char *dev)
{
	struct v4l2_capability cap;
	uint32_t caps;

	c->fd = open(dev, O_RDWR | O_NONBLOCK);
	if (c->fd < 0)
		return fail(dev);

	memset(&cap, 0, sizeof(cap));
	if (xioctl(c->fd, VIDIOC_QUERYCAP, &cap) < 0)
		return fail("VIDIOC_QUERYCAP (not a V4L2 device?)");

	caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
	if (caps & V4L2_CAP_VIDEO_CAPTURE) {
		c->mplane = 0;
		c->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	} else if (caps & V4L2_CAP_VIDEO_CAPTURE_MPLANE) {
		c->mplane = 1;
		c->type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	} else {
		fprintf(stderr, "camcheck: %s is not a video capture node "
			"(a sub-device or metadata node? try another /dev/videoN)\n", dev);
		return -1;
	}
	if (!(caps & V4L2_CAP_STREAMING)) {
		fprintf(stderr, "camcheck: %s has no streaming I/O\n", dev);
		return -1;
	}
	copy_str(c->driver, sizeof(c->driver), cap.driver, sizeof(cap.driver));
	copy_str(c->card, sizeof(c->card), cap.card, sizeof(cap.card));
	copy_str(c->bus, sizeof(c->bus), cap.bus_info, sizeof(cap.bus_info));
	return 0;
}

static void list_intervals(int fd, uint32_t fourcc, unsigned int w, unsigned int h)
{
	struct v4l2_frmivalenum fi;

	memset(&fi, 0, sizeof(fi));
	fi.pixel_format = fourcc;
	fi.width = w;
	fi.height = h;
	for (fi.index = 0; xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &fi) == 0; fi.index++) {
		if (fi.type != V4L2_FRMIVAL_TYPE_DISCRETE || !fi.discrete.numerator)
			break;
		printf("%s %.2f", fi.index ? "" : "  fps",
		       (double)fi.discrete.denominator / fi.discrete.numerator);
	}
}

static void list_formats(const struct cam *c)
{
	struct v4l2_fmtdesc fd;

	memset(&fd, 0, sizeof(fd));
	fd.type = c->type;
	for (fd.index = 0; xioctl(c->fd, VIDIOC_ENUM_FMT, &fd) == 0; fd.index++) {
		struct v4l2_frmsizeenum fs;
		char cc[5];

		rs_fourcc_str(fd.pixelformat, cc);
		printf("%-4s  %-32.32s%s\n", cc, (const char *)fd.description,
		       rs_format_find(fd.pixelformat) ? "" : "  (timing checks only)");

		memset(&fs, 0, sizeof(fs));
		fs.pixel_format = fd.pixelformat;
		for (fs.index = 0; xioctl(c->fd, VIDIOC_ENUM_FRAMESIZES, &fs) == 0; fs.index++) {
			if (fs.type != V4L2_FRMSIZE_TYPE_DISCRETE) {
				printf("      %ux%u to %ux%u, step %ux%u\n",
				       fs.stepwise.min_width, fs.stepwise.min_height,
				       fs.stepwise.max_width, fs.stepwise.max_height,
				       fs.stepwise.step_width, fs.stepwise.step_height);
				break;
			}
			printf("      %ux%u", fs.discrete.width, fs.discrete.height);
			list_intervals(c->fd, fd.pixelformat, fs.discrete.width, fs.discrete.height);
			printf("\n");
		}
	}
}

static int setup_format(struct cam *c, const struct opts *o)
{
	struct v4l2_format fmt;
	char want[5], got[5];

	memset(&fmt, 0, sizeof(fmt));
	fmt.type = c->type;
	if (xioctl(c->fd, VIDIOC_G_FMT, &fmt) < 0)
		return fail("VIDIOC_G_FMT");

	if (o->fourcc || o->width) {
		if (c->mplane) {
			struct v4l2_pix_format_mplane *mp = &fmt.fmt.pix_mp;

			if (o->fourcc)
				mp->pixelformat = o->fourcc;
			if (o->width) {
				mp->width = o->width;
				mp->height = o->height;
			}
			mp->plane_fmt[0].bytesperline = 0;
			mp->plane_fmt[0].sizeimage = 0;
		} else {
			struct v4l2_pix_format *p = &fmt.fmt.pix;

			if (o->fourcc)
				p->pixelformat = o->fourcc;
			if (o->width) {
				p->width = o->width;
				p->height = o->height;
			}
			p->bytesperline = 0;
			p->sizeimage = 0;
		}
		if (xioctl(c->fd, VIDIOC_S_FMT, &fmt) < 0)
			return fail("VIDIOC_S_FMT");
	}

	if (c->mplane) {
		const struct v4l2_pix_format_mplane *mp = &fmt.fmt.pix_mp;

		c->fourcc = mp->pixelformat;
		c->width = mp->width;
		c->height = mp->height;
		c->num_planes = mp->num_planes ? mp->num_planes : 1;
		c->stride = mp->plane_fmt[0].bytesperline;
		c->sizeimage = mp->plane_fmt[0].sizeimage;
	} else {
		const struct v4l2_pix_format *p = &fmt.fmt.pix;

		c->fourcc = p->pixelformat;
		c->width = p->width;
		c->height = p->height;
		c->num_planes = 1;
		c->stride = p->bytesperline;
		c->sizeimage = p->sizeimage;
	}

	rs_fourcc_str(o->fourcc, want);
	rs_fourcc_str(c->fourcc, got);
	if (o->fourcc && c->fourcc != o->fourcc)
		add_warning("asked for format %s, the driver chose %s", want, got);
	if (o->width && (c->width != o->width || c->height != o->height))
		add_warning("asked for %ux%u, the driver chose %ux%u",
		     o->width, o->height, c->width, c->height);
	return 0;
}

static int setup_buffers(struct cam *c, unsigned int count)
{
	struct v4l2_requestbuffers req;
	unsigned int i;

	memset(&req, 0, sizeof(req));
	req.count = count;
	req.type = c->type;
	req.memory = V4L2_MEMORY_MMAP;
	if (xioctl(c->fd, VIDIOC_REQBUFS, &req) < 0)
		return fail("VIDIOC_REQBUFS (mmap)");
	if (req.count < 2 || req.count > MAX_BUFS) {
		fprintf(stderr, "camcheck: driver allocated %u buffers, need 2 to %d\n",
			req.count, MAX_BUFS);
		return -1;
	}
	c->nbufs = req.count;

	for (i = 0; i < c->nbufs; i++) {
		struct v4l2_plane planes[VIDEO_MAX_PLANES];
		struct v4l2_buffer b;
		size_t len;
		off_t off;

		memset(&b, 0, sizeof(b));
		memset(planes, 0, sizeof(planes));
		b.type = c->type;
		b.memory = V4L2_MEMORY_MMAP;
		b.index = i;
		if (c->mplane) {
			b.m.planes = planes;
			b.length = VIDEO_MAX_PLANES;
		}
		if (xioctl(c->fd, VIDIOC_QUERYBUF, &b) < 0)
			return fail("VIDIOC_QUERYBUF");

		/* Only plane 0 is read: raw formats are single-plane. */
		len = c->mplane ? planes[0].length : b.length;
		off = c->mplane ? (off_t)planes[0].m.mem_offset : (off_t)b.m.offset;
		c->bufs[i].start = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, c->fd, off);
		if (c->bufs[i].start == MAP_FAILED) {
			c->bufs[i].start = NULL;
			return fail("mmap");
		}
		c->bufs[i].length = len;
	}
	return 0;
}

static int queue_buffer(const struct cam *c, unsigned int index)
{
	struct v4l2_plane planes[VIDEO_MAX_PLANES];
	struct v4l2_buffer b;

	memset(&b, 0, sizeof(b));
	memset(planes, 0, sizeof(planes));
	b.type = c->type;
	b.memory = V4L2_MEMORY_MMAP;
	b.index = index;
	if (c->mplane) {
		b.m.planes = planes;
		b.length = c->num_planes;
	}
	if (xioctl(c->fd, VIDIOC_QBUF, &b) < 0)
		return fail("VIDIOC_QBUF");
	return 0;
}

/* Returns 0 with a frame, 1 on timeout, 2 if interrupted, -1 on error. */
static int dequeue_buffer(const struct cam *c, int timeout_ms, struct frame *fr)
{
	struct v4l2_plane planes[VIDEO_MAX_PLANES];
	struct pollfd pfd = { .fd = c->fd, .events = POLLIN };
	struct v4l2_buffer b;
	int r;

	r = poll(&pfd, 1, timeout_ms);
	if (r < 0)
		return errno == EINTR ? 2 : fail("poll");
	if (r == 0)
		return 1;

	memset(&b, 0, sizeof(b));
	memset(planes, 0, sizeof(planes));
	b.type = c->type;
	b.memory = V4L2_MEMORY_MMAP;
	if (c->mplane) {
		b.m.planes = planes;
		b.length = c->num_planes;
	}
	if (xioctl(c->fd, VIDIOC_DQBUF, &b) < 0)
		return fail("VIDIOC_DQBUF");

	fr->index = b.index;
	fr->seq = b.sequence;
	fr->flags = b.flags;
	fr->ts_us = (uint64_t)b.timestamp.tv_sec * 1000000u + (uint64_t)b.timestamp.tv_usec;
	if (c->mplane) {
		fr->offset = planes[0].data_offset;
		fr->bytesused = planes[0].bytesused > planes[0].data_offset ?
				planes[0].bytesused - planes[0].data_offset : 0;
	} else {
		fr->offset = 0;
		fr->bytesused = b.bytesused;
	}
	return 0;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;

	return x < y ? -1 : x > y;
}

static void json_str(const char *s)
{
	putchar('"');
	for (; *s; s++) {
		unsigned char ch = (unsigned char)*s;

		if (ch == '"' || ch == '\\')
			printf("\\%c", ch);
		else if (ch < 0x20)
			printf("\\u%04x", ch);
		else
			putchar(ch);
	}
	putchar('"');
}

static unsigned int parse_uint(const char *s, const char *what)
{
	char *end;
	unsigned long v;

	errno = 0;
	v = strtoul(s, &end, 0);
	if (errno || *end || end == s || v > 1000000) {
		fprintf(stderr, "camcheck: bad %s '%s'\n", what, s);
		exit(1);
	}
	return (unsigned int)v;
}

static uint32_t parse_fourcc(const char *s)
{
	char c[4] = { ' ', ' ', ' ', ' ' };
	size_t n = strlen(s);

	if (!n || n > 4) {
		fprintf(stderr, "camcheck: format must be 1-4 characters, e.g. RG10, pRAA, YUYV\n");
		exit(1);
	}
	memcpy(c, s, n);
	return RS_FOURCC(c[0], c[1], c[2], c[3]);
}

static void usage(void)
{
	puts("usage: camcheck [options]\n"
	     "  -d DEV     video capture node (default /dev/video0)\n"
	     "  -l         list formats, frame sizes and rates, then exit\n"
	     "  -f FOURCC  set the pixel format, e.g. RG10, pRAA, GREY, YUYV\n"
	     "  -s WxH     set the frame size\n"
	     "  -n N       frames to check (default 30)\n"
	     "  -k N       frames to skip first while the sensor settles (default 2)\n"
	     "  -b N       buffers to request (default 4)\n"
	     "  -t MS      timeout per frame in ms (default 2000)\n"
	     "  -m N       dropped frames allowed before FAIL (default 0)\n"
	     "  -o FILE    save the last frame's raw bytes to FILE\n"
	     "  -j         print the summary as JSON\n"
	     "  -q         no per-frame lines\n"
	     "exit status: 0 pass, 1 error, 2 a check failed");
}

int main(int argc, char **argv)
{
	struct opts o = {
		.dev = "/dev/video0", .frames = 30, .nbufs = 4, .skip = 2,
		.timeout_ms = 2000,
	};
	struct cam c;
	struct frame *frames = NULL;
	struct rs_stats st;
	const struct rs_format *f;
	uint64_t *dt = NULL;
	unsigned int total, got = 0, i, ndt = 0, errors = 0, short_frames = 0;
	uint64_t dropped = 0, med = 0, dmin = 0, dmax = 0, dsum = 0;
	int seq_reported = 0, have_stats = 0, timed_out = 0, io_error = 0, ret = 1, opt;
	enum v4l2_buf_type type;
	char cc[5], err[160] = "";

	memset(&c, 0, sizeof(c));
	c.fd = -1;

	while ((opt = getopt(argc, argv, "d:lf:s:n:k:b:t:m:o:jqh")) != -1) {
		switch (opt) {
		case 'd': o.dev = optarg; break;
		case 'l': o.list = 1; break;
		case 'f': o.fourcc = parse_fourcc(optarg); break;
		case 's':
			if (sscanf(optarg, "%ux%u", &o.width, &o.height) != 2 || !o.width || !o.height) {
				fprintf(stderr, "camcheck: size must be WxH, e.g. 1920x1080\n");
				return 1;
			}
			break;
		case 'n': o.frames = parse_uint(optarg, "frame count"); break;
		case 'k': o.skip = parse_uint(optarg, "skip count"); break;
		case 'b': o.nbufs = parse_uint(optarg, "buffer count"); break;
		case 't': o.timeout_ms = (int)parse_uint(optarg, "timeout"); break;
		case 'm': o.max_drop = parse_uint(optarg, "drop limit"); break;
		case 'o': o.out = optarg; break;
		case 'j': o.json = 1; break;
		case 'q': o.quiet = 1; break;
		case 'h': usage(); return 0;
		default: usage(); return 1;
		}
	}
	if (o.frames < 2 || o.nbufs < 2 || o.nbufs > MAX_BUFS) {
		fprintf(stderr, "camcheck: need -n >= 2 and -b between 2 and %d\n", MAX_BUFS);
		return 1;
	}

	if (cam_open(&c, o.dev) < 0)
		goto out;
	if (o.list) {
		list_formats(&c);
		ret = 0;
		goto out;
	}
	if (setup_format(&c, &o) < 0 || setup_buffers(&c, o.nbufs) < 0)
		goto out;

	total = o.skip + o.frames;
	frames = calloc(total, sizeof(*frames));
	dt = calloc(total, sizeof(*dt));
	if (!frames || !dt) {
		fprintf(stderr, "camcheck: out of memory\n");
		goto out;
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	for (i = 0; i < c.nbufs; i++)
		if (queue_buffer(&c, i) < 0)
			goto out;
	type = c.type;
	if (xioctl(c.fd, VIDIOC_STREAMON, &type) < 0) {
		fail("VIDIOC_STREAMON (check media links and pad formats: media-ctl -p)");
		goto out;
	}

	while (got < total && !stop_requested) {
		struct frame *fr = &frames[got];
		int r = dequeue_buffer(&c, o.timeout_ms, fr);

		if (r == 1) {
			timed_out = 1;
			break;
		}
		if (r == 2)
			break;
		if (r < 0) {
			io_error = 1;
			goto stream_off;
		}
		if (!o.quiet && !o.json)
			printf("frame %3u  seq %6u  dt %9.3f ms  %8zu bytes%s%s\n", got, fr->seq,
			       got ? (double)(fr->ts_us - frames[got - 1].ts_us) / 1000.0 : 0.0,
			       fr->bytesused, got < o.skip ? "  (skipped)" : "",
			       (fr->flags & V4L2_BUF_FLAG_ERROR) ? "  ERROR flag" : "");
		got++;
		/* Keep the last buffer dequeued so its data can be read after STREAMOFF. */
		if (got < total && queue_buffer(&c, fr->index) < 0) {
			io_error = 1;
			goto stream_off;
		}
	}

stream_off:
	type = c.type;
	if (xioctl(c.fd, VIDIOC_STREAMOFF, &type) < 0)
		fail("VIDIOC_STREAMOFF");
	if (io_error)
		goto out;

	if (timed_out && got == 0) {
		fprintf(stderr,
			"camcheck: no frame within %d ms. Common causes: the sensor is not streaming\n"
			"  (check its I2C writes), the CSI-2 lane count or link frequency differs between\n"
			"  sensor and receiver, or a media link is disabled (media-ctl -p). Check dmesg for\n"
			"  receiver errors.\n", o.timeout_ms);
		goto out;
	}
	if (got <= o.skip) {
		fprintf(stderr, "camcheck: only %u frame(s) arrived, none after the %u skipped\n",
			got, o.skip);
		goto out;
	}
	if (timed_out)
		add_warning("stream stopped after %u of %u frames (timeout %d ms)", got, total, o.timeout_ms);

	/* Frame records after the settle frames */
	for (i = o.skip; i < got; i++) {
		if (frames[i].flags & V4L2_BUF_FLAG_ERROR)
			errors++;
		/*
		 * Multi-planar: compare the plane's raw bytesused (payload +
		 * data_offset) with sizeimage. Some drivers (vivid among them)
		 * count data_offset in sizeimage, so the payload alone would
		 * look short on every frame.
		 */
		if (c.sizeimage && frames[i].offset + frames[i].bytesused < c.sizeimage)
			short_frames++;
		if (i > o.skip) {
			dt[ndt++] = frames[i].ts_us - frames[i - 1].ts_us;
			if (frames[i].seq != frames[i - 1].seq)
				seq_reported = 1;
		}
	}
	if (seq_reported) {
		for (i = o.skip + 1; i < got; i++)
			if (frames[i].seq > frames[i - 1].seq + 1)
				dropped += frames[i].seq - frames[i - 1].seq - 1;
	}
	if (ndt) {
		uint64_t *sorted = malloc(ndt * sizeof(*sorted));

		if (!sorted) {
			fprintf(stderr, "camcheck: out of memory\n");
			goto out;
		}
		memcpy(sorted, dt, ndt * sizeof(*sorted));
		qsort(sorted, ndt, sizeof(*sorted), cmp_u64);
		med = sorted[ndt / 2];
		dmin = sorted[0];
		dmax = sorted[ndt - 1];
		for (i = 0; i < ndt; i++)
			dsum += sorted[i];
		free(sorted);
		if (!seq_reported && med) {
			/* No sequence numbers: estimate drops from gaps in the timestamps. */
			for (i = 0; i < ndt; i++)
				if (dt[i] * 2 > med * 3)
					dropped += (dt[i] + med / 2) / med - 1;
			add_warning("driver does not fill the sequence field: drops estimated from timestamps");
		}
		if (!med)
			add_warning("all frame timestamps are equal: the driver does not timestamp buffers");
	}
	if (short_frames)
		add_warning("%u frame(s) shorter than sizeimage (%zu bytes): truncated frames?",
		     short_frames, c.sizeimage);

	/* Statistics of the last frame */
	f = rs_format_find(c.fourcc);
	rs_fourcc_str(c.fourcc, cc);
	if (f && c.num_planes == 1) {
		const struct frame *last = &frames[got - 1];
		const uint8_t *data = (const uint8_t *)c.bufs[last->index].start + last->offset;
		size_t len = last->bytesused;

		if (last->offset + len > c.bufs[last->index].length)
			len = c.bufs[last->index].length - last->offset;
		if (rs_frame_stats(f, data, len, c.width, c.height, c.stride, &st, err, sizeof(err)) == 0)
			have_stats = 1;
		else
			add_warning("no statistics: %s", err);
	} else {
		add_warning("no statistics for format %s (%u plane(s)): timing checks only", cc, c.num_planes);
	}

	if (have_stats) {
		unsigned int same = 1;

		for (i = 0; i < st.nchan; i++) {
			if (st.ch[i].min != st.ch[0].min || st.ch[i].max != st.ch[0].max ||
			    st.ch[i].min != st.ch[i].max)
				same = 0;
			if (st.ch[i].clipped_pct > 5.0)
				add_warning("%.1f%% of %s samples at full scale: overexposed or gain too high",
				     st.ch[i].clipped_pct, st.ch[i].name);
		}
		if (same) {
			snprintf(err, sizeof(err), "every sample is %u", st.ch[0].min);
			add_warning("constant frame (%s): no real image data", err);
		}
		if (st.over_range)
			add_warning("%llu samples above the %u-bit range: data may be MSB-aligned, or the "
			     "format does not match the sensor output",
			     (unsigned long long)st.over_range, f->bits);
		if (st.nchan == 4 && st.ch[1].mean + st.ch[2].mean > 0) {
			double gr = st.ch[1].mean, gb = st.ch[2].mean;
			double diff = 200.0 * (gr > gb ? gr - gb : gb - gr) / (gr + gb);

			if (diff > 5.0)
				add_warning("Gr and Gb means differ by %.1f%%: on a grey scene this points to a "
				     "wrong Bayer order", diff);
		}
		if (same)
			have_stats = 2;	/* marks a failed check */
	}

	if (o.out) {
		const struct frame *last = &frames[got - 1];
		FILE *fp = fopen(o.out, "wb");

		if (!fp || fwrite((const uint8_t *)c.bufs[last->index].start + last->offset, 1,
				  last->bytesused, fp) != last->bytesused) {
			add_warning("could not write %s: %s", o.out, strerror(errno));
		}
		if (fp)
			fclose(fp);
	}

	ret = (dropped > o.max_drop || errors || have_stats == 2) ? 2 : 0;

	if (o.json) {
		printf("{\n  \"device\": ");
		json_str(o.dev);
		printf(",\n  \"driver\": ");
		json_str(c.driver);
		printf(",\n  \"card\": ");
		json_str(c.card);
		printf(",\n  \"bus\": ");
		json_str(c.bus);
		printf(",\n  \"format\": ");
		json_str(cc);
		printf(",\n  \"width\": %u, \"height\": %u, \"stride\": %zu, \"sizeimage\": %zu,\n",
		       c.width, c.height, c.stride, c.sizeimage);
		printf("  \"frames\": %u, \"skipped\": %u, \"dropped\": %llu, "
		       "\"dropped_estimated\": %s, \"error_frames\": %u, \"short_frames\": %u,\n",
		       got - o.skip, o.skip, (unsigned long long)dropped,
		       seq_reported ? "false" : "true", errors, short_frames);
		printf("  \"interval_ms\": { \"median\": %.3f, \"mean\": %.3f, \"min\": %.3f, "
		       "\"max\": %.3f },\n  \"fps\": %.3f,\n",
		       med / 1000.0, ndt ? (double)dsum / ndt / 1000.0 : 0.0, dmin / 1000.0,
		       dmax / 1000.0, med ? 1e6 / (double)med : 0.0);
		if (have_stats) {
			printf("  \"stats\": { \"bits\": %u, \"max_code\": %u, \"over_range\": %llu, "
			       "\"channels\": [\n", f->bits, st.max_code,
			       (unsigned long long)st.over_range);
			for (i = 0; i < st.nchan; i++)
				printf("    { \"name\": \"%s\", \"mean\": %.2f, \"min\": %u, \"p01\": %u, "
				       "\"p99\": %u, \"max\": %u, \"clipped_pct\": %.3f }%s\n",
				       st.ch[i].name, st.ch[i].mean, st.ch[i].min, st.ch[i].p01,
				       st.ch[i].p99, st.ch[i].max, st.ch[i].clipped_pct,
				       i + 1 < st.nchan ? "," : "");
			printf("  ] },\n");
		} else {
			printf("  \"stats\": null,\n");
		}
		printf("  \"warnings\": [");
		for (i = 0; i < nwarn; i++) {
			printf("%s\n    ", i ? "," : "");
			json_str(warnings[i]);
		}
		printf("%s],\n  \"result\": \"%s\"\n}\n", nwarn ? "\n  " : "", ret ? "FAIL" : "PASS");
	} else {
		printf("\ndevice   %s  (%s, \"%s\", %s)\n", o.dev, c.driver, c.card, c.bus);
		printf("format   %s %s  %ux%u  stride %zu  sizeimage %zu\n", cc, f ? f->name : "",
		       c.width, c.height, c.stride, c.sizeimage);
		printf("frames   %u checked (%u skipped), %llu dropped%s, %u error-flagged, %u short\n",
		       got - o.skip, o.skip, (unsigned long long)dropped,
		       seq_reported ? "" : " (estimated)", errors, short_frames);
		if (ndt)
			printf("timing   median %.3f ms (%.2f fps)  min %.3f  max %.3f ms\n",
			       med / 1000.0, med ? 1e6 / (double)med : 0.0, dmin / 1000.0,
			       dmax / 1000.0);
		if (have_stats) {
			printf("stats    last frame, %u-bit (full scale %u)\n", f->bits, st.max_code);
			printf("  chan       mean    min    p01    p99    max  clipped\n");
			for (i = 0; i < st.nchan; i++)
				printf("  %-4s %10.2f %6u %6u %6u %6u  %6.2f%%\n", st.ch[i].name,
				       st.ch[i].mean, st.ch[i].min, st.ch[i].p01, st.ch[i].p99,
				       st.ch[i].max, st.ch[i].clipped_pct);
		}
		for (i = 0; i < nwarn; i++)
			printf("warning  %s\n", warnings[i]);
		if (o.out)
			printf("saved    %s  (convert: tools/raw2pnm.py %s -f %s -s %ux%u -p %zu)\n",
			       o.out, o.out, cc, c.width, c.height, c.stride);
		printf("result   %s\n", ret ? "FAIL" : "PASS");
	}

out:
	for (i = 0; i < c.nbufs; i++)
		if (c.bufs[i].start)
			munmap(c.bufs[i].start, c.bufs[i].length);
	if (c.fd >= 0)
		close(c.fd);
	free(frames);
	free(dt);
	return ret;
}
