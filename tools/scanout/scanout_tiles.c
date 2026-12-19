// SPDX-License-Identifier: MIT
// Copyright © 2026 Andrew Haines
/*
 * scanout_tiles: what the display really scans out, tile by tile.
 *
 *   scanout_tiles grab [-D CARD] [-c CRTC_INDEX] [-t SECONDS] -o FILE
 *   scanout_tiles check [-r TOLERANCE] [-k RGB] [-v] FILE
 *   scanout_tiles thumbs FILE DIR
 *
 * grab: at every vblank of the CRTC, the framebuffer on its primary plane (GETCRTC's fb,
 * GETFB2's handle, mapped as a dumb buffer or else through its dma-buf) is sampled at the
 * centre of every 32 x 32 render tile, and one record per vblank goes to FILE: the time, the
 * vblank sequence, the fb id, the size and the tile samples (XRGB, top row first). The card
 * is opened before the compositor and its master dropped at once, so the compositor still
 * becomes master. Run as root (GETFB2 hands out handles to CAP_SYS_ADMIN). Nothing is written
 * to the display device.
 *
 * check: for a client that clears the whole window to one colour a frame (glmark2's clear
 * scene), every tile of a scanned-out frame should hold the same colour. Per record: the
 * tiles that differ from the frame's most common colour by more than TOLERANCE in any
 * channel ("wrong tiles"), their bounding box, and with -v a map of them. With -k RGB (hex) the
 * wrong tiles are instead those within TOLERANCE of that colour: -k 000000 counts the black of
 * a buffer's pages never rendered, for any client that draws no pure black. Key mode counts from the
 * first frame with no tile of the key colour (the compositor's black start before it), up to the first
 * frame wholly of it (the client gone). A summary line at
 * the end. Records with no fb (before the compositor's first flip) are skipped.
 *
 * thumbs: each distinct frame's samples as a 64 x 48 PPM, DIR/NNNN.ppm, for looking at.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <drm/drm.h>
#include <drm/drm_mode.h>

#define TILE_PX		32u	/* a render tile, SGX544_TILE_PX */
#define TILES_X_MAX	64u	/* 2048 px */
#define TILES_Y_MAX	64u
#define DEFAULT_CARD	"/dev/dri/card1"
#define DEFAULT_SECONDS	12u
#define CRTCS_MAX	8u
#define NS_PER_S	1000000000ull
#define NS_PER_MS	1000000ull
#define POLL_FALLBACK_US	4000u	/* no vblank events: poll this often */
#define XRGB_RGB_MASK	0x00ffffffu
#define CHANNEL_BITS	8u
#define CHANNEL_MAX	0xffu
#define CHANNELS	3u
#define RECORD_MAGIC	0x544c4b46u	/* "FKLT" */
#define DIR_MODE	0755

struct record {
	uint32_t magic;
	uint32_t fb_id;		/* 0: none on the plane */
	uint64_t t_ns;		/* CLOCK_MONOTONIC */
	uint32_t vbl_seq;
	uint16_t w, h;		/* the fb's size in px */
	uint16_t tiles_x, tiles_y;
	uint32_t map_kind;	/* 0 none, 1 dumb, 2 dma-buf, 3 failed */
	uint32_t px[TILES_Y_MAX * TILES_X_MAX];
};

enum { MAP_NONE, MAP_DUMB, MAP_DMABUF, MAP_FAILED_KIND };

static uint64_t
now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * NS_PER_S + (uint64_t)ts.tv_nsec;
}

static int
xioctl(int fd, unsigned long req, void *arg)
{
	int r;

	do
		r = ioctl(fd, req, arg);
	while (r == -1 && (errno == EINTR || errno == EAGAIN));
	return r;
}

static void
gem_close(int fd, uint32_t handle)
{
	struct drm_gem_close c = { .handle = handle };

	if (handle)
		xioctl(fd, DRM_IOCTL_GEM_CLOSE, &c);
}

/* the fb's pixels mapped read-only: as a dumb buffer, else through a dma-buf */
static void *
map_fb(int fd, uint32_t handle, size_t bytes, uint32_t *kind)
{
	struct drm_mode_map_dumb md = { .handle = handle };
	void *p;

	if (!xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md)) {
		p = mmap(NULL, bytes, PROT_READ, MAP_SHARED, fd, (off_t)md.offset);
		if (p != MAP_FAILED) {
			*kind = MAP_DUMB;
			return p;
		}
	}
	struct drm_prime_handle ph = { .handle = handle, .flags = DRM_CLOEXEC, .fd = -1 };

	if (!xioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph)) {
		p = mmap(NULL, bytes, PROT_READ, MAP_SHARED, ph.fd, 0);
		close(ph.fd);
		if (p != MAP_FAILED) {
			*kind = MAP_DMABUF;
			return p;
		}
	}
	*kind = MAP_FAILED_KIND;
	return NULL;
}

static uint32_t
crtc_fb(int fd, uint32_t crtc_id)
{
	struct drm_mode_crtc c = { .crtc_id = crtc_id };

	if (xioctl(fd, DRM_IOCTL_MODE_GETCRTC, &c))
		return 0;
	return c.fb_id;
}

static void
sample(int fd, uint32_t fb_id, struct record *r)
{
	struct drm_mode_fb_cmd2 f = { .fb_id = fb_id };

	r->fb_id = fb_id;
	r->map_kind = MAP_NONE;
	if (!fb_id || xioctl(fd, DRM_IOCTL_MODE_GETFB2, &f) || !f.handles[0])
		return;
	size_t bytes = (size_t)f.pitches[0] * f.height + f.offsets[0];
	uint32_t kind;
	const uint8_t *p = map_fb(fd, f.handles[0], bytes, &kind);

	r->map_kind = kind;
	r->w = (uint16_t)f.width;
	r->h = (uint16_t)f.height;
	r->tiles_x = (uint16_t)((f.width + TILE_PX - 1) / TILE_PX);
	r->tiles_y = (uint16_t)((f.height + TILE_PX - 1) / TILE_PX);
	if (r->tiles_x > TILES_X_MAX)
		r->tiles_x = TILES_X_MAX;
	if (r->tiles_y > TILES_Y_MAX)
		r->tiles_y = TILES_Y_MAX;
	if (p) {
		for (unsigned ty = 0; ty < r->tiles_y; ty++) {
			unsigned y = ty * TILE_PX + TILE_PX / 2;

			if (y >= f.height)
				y = f.height - 1;
			const uint32_t *row =
				(const uint32_t *)(p + f.offsets[0] + (size_t)y * f.pitches[0]);
			for (unsigned tx = 0; tx < r->tiles_x; tx++) {
				unsigned x = tx * TILE_PX + TILE_PX / 2;

				if (x >= f.width)
					x = f.width - 1;
				r->px[ty * TILES_X_MAX + tx] = row[x];
			}
		}
		munmap((void *)p, bytes);
	}
	gem_close(fd, f.handles[0]);
}

static int
grab(const char *card, unsigned crtc_index, unsigned seconds, const char *out)
{
	int fd = open(card, O_RDWR | O_CLOEXEC);

	if (fd < 0) {
		perror(card);
		return 1;
	}
	/* never master: the compositor is */
	xioctl(fd, DRM_IOCTL_DROP_MASTER, NULL);

	FILE *o = fopen(out, "wb");

	if (!o) {
		perror(out);
		return 1;
	}
	struct drm_mode_card_res res = { 0 };
	uint32_t crtcs[CRTCS_MAX];

	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) {
		perror("GETRESOURCES");
		return 1;
	}
	if (res.count_crtcs > CRTCS_MAX)
		res.count_crtcs = CRTCS_MAX;
	struct drm_mode_card_res res2 = { .count_crtcs = res.count_crtcs,
					  .crtc_id_ptr = (uintptr_t)crtcs };
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res2) || crtc_index >= res.count_crtcs) {
		fprintf(stderr, "no crtc %u (%u)\n", crtc_index, res.count_crtcs);
		return 1;
	}
	uint32_t crtc_id = crtcs[crtc_index];
	uint64_t end = now_ns() + (uint64_t)seconds * NS_PER_S;
	struct record *r = calloc(1, sizeof(*r));
	unsigned n = 0, vbl_fail = 0;

	if (!r)
		return 1;
	fprintf(stderr, "scanout_tiles: crtc %u (id %u), %u s, to %s\n", crtc_index, crtc_id,
		seconds, out);
	while (now_ns() < end) {
		union drm_wait_vblank v = { 0 };

		v.request.type = _DRM_VBLANK_RELATIVE |
				 ((crtc_index << _DRM_VBLANK_HIGH_CRTC_SHIFT) &
				  _DRM_VBLANK_HIGH_CRTC_MASK);
		v.request.sequence = 1;
		uint32_t seq = 0;

		if (ioctl(fd, DRM_IOCTL_WAIT_VBLANK, &v)) {
			vbl_fail++;
			usleep(POLL_FALLBACK_US);
		} else {
			seq = v.reply.sequence;
		}
		memset(r, 0, sizeof(*r));
		r->magic = RECORD_MAGIC;
		r->t_ns = now_ns();
		r->vbl_seq = seq;
		sample(fd, crtc_fb(fd, crtc_id), r);
		if (fwrite(r, sizeof(*r), 1, o) != 1) {
			perror("write");
			return 1;
		}
		n++;
	}
	fclose(o);
	fprintf(stderr, "scanout_tiles: %u records, %u vblank waits failed\n", n, vbl_fail);
	return 0;
}

static unsigned
chan_diff(uint32_t a, uint32_t b)
{
	unsigned m = 0;

	for (unsigned c = 0; c < CHANNELS; c++) {
		int d = (int)((a >> (c * CHANNEL_BITS)) & CHANNEL_MAX) -
			(int)((b >> (c * CHANNEL_BITS)) & CHANNEL_MAX);

		d = d < 0 ? -d : d;
		if ((unsigned)d > m)
			m = (unsigned)d;
	}
	return m;
}

/* wrong: unlike the frame's colour m, or with a key colour (-k), like it */
static int
tile_wrong(uint32_t px, uint32_t m, unsigned tol, int use_key)
{
	unsigned d = chan_diff(px, m);

	return use_key ? d <= tol : d > tol;
}

/* the most common colour of the record's tiles */
static uint32_t
majority(const struct record *r)
{
	static uint32_t vals[TILES_X_MAX * TILES_Y_MAX];
	static unsigned cnt[TILES_X_MAX * TILES_Y_MAX];
	unsigned nv = 0, best = 0;

	for (unsigned ty = 0; ty < r->tiles_y; ty++)
		for (unsigned tx = 0; tx < r->tiles_x; tx++) {
			uint32_t v = r->px[ty * TILES_X_MAX + tx] & XRGB_RGB_MASK;
			unsigned i;

			for (i = 0; i < nv && vals[i] != v; i++)
				;
			if (i == nv) {
				vals[nv] = v;
				cnt[nv++] = 0;
			}
			cnt[i]++;
		}
	for (unsigned i = 1; i < nv; i++)
		if (cnt[i] > cnt[best])
			best = i;
	return nv ? vals[best] : 0;
}

static int
check(const char *in, unsigned tol, int verbose, int use_key, uint32_t key)
{
	FILE *f = fopen(in, "rb");
	struct record *r = calloc(1, sizeof(*r));
	unsigned n = 0, with_fb = 0, bad_frames = 0, max_wrong = 0, total_wrong = 0;
	uint64_t t0 = 0;
	uint32_t last_fb = 0;
	unsigned flips = 0;
	int armed = 0;

	if (!f || !r) {
		perror(in);
		return 1;
	}
	while (fread(r, sizeof(*r), 1, f) == 1) {
		if (r->magic != RECORD_MAGIC) {
			fprintf(stderr, "bad record %u\n", n);
			return 1;
		}
		n++;
		if (!r->fb_id || r->map_kind == MAP_NONE || r->map_kind == MAP_FAILED_KIND) {
			if (r->fb_id && verbose)
				printf("rec %u fb %u: not mapped (%u)\n", n - 1, r->fb_id,
				       r->map_kind);
			continue;
		}
		if (!t0)
			t0 = r->t_ns;
		with_fb++;
		if (r->fb_id != last_fb)
			flips++;
		last_fb = r->fb_id;

		uint32_t m = use_key ? key : majority(r);
		unsigned wrong = 0, x0 = TILES_X_MAX, y0 = TILES_Y_MAX, x1 = 0, y1 = 0;

		for (unsigned ty = 0; ty < r->tiles_y; ty++)
			for (unsigned tx = 0; tx < r->tiles_x; tx++)
				if (tile_wrong(r->px[ty * TILES_X_MAX + tx], m, tol, use_key)) {
					wrong++;
					x0 = tx < x0 ? tx : x0;
					y0 = ty < y0 ? ty : y0;
					x1 = tx > x1 ? tx : x1;
					y1 = ty > y1 ? ty : y1;
				}
		/* key mode: from the first frame without the key colour (the client's first frame whole) */
		if (use_key && !armed) {
			armed = !wrong;
			continue;
		}
		/* and up to the first frame all of it (the client gone, the compositor's black again) */
		if (use_key && wrong == (unsigned)r->tiles_x * r->tiles_y) {
			printf("rec %u: all key colour: the client is gone; stop\n", n - 1);
			break;
		}
		total_wrong += wrong;
		if (wrong > max_wrong)
			max_wrong = wrong;
		if (wrong) {
			bad_frames++;
			printf("rec %u t %.1f ms seq %u fb %u %ux%u map %u: %s %06x, %u wrong tiles, x %u-%u y %u-%u\n",
			       n - 1, (double)(r->t_ns - t0) / NS_PER_MS, r->vbl_seq, r->fb_id,
			       r->w, r->h, r->map_kind, use_key ? "key" : "majority", m, wrong, x0, x1, y0, y1);
			if (verbose)
				for (unsigned ty = 0; ty < r->tiles_y; ty++) {
					putchar(' ');
					for (unsigned tx = 0; tx < r->tiles_x; tx++)
						putchar(tile_wrong(r->px[ty * TILES_X_MAX + tx], m, tol, use_key)
							? '#' : '.');
					putchar('\n');
				}
		} else if (verbose) {
			printf("rec %u t %.1f ms seq %u fb %u: %s %06x, 0 wrong\n", n - 1,
			       (double)(r->t_ns - t0) / NS_PER_MS, r->vbl_seq, r->fb_id,
			       use_key ? "key" : "majority", m);
		}
	}
	printf("SUMMARY records %u with_fb %u fb_changes %u frames_with_wrong %u max_wrong_tiles %u total_wrong_tiles %u\n",
	       n, with_fb, flips, bad_frames, max_wrong, total_wrong);
	fclose(f);
	return 0;
}

static int
thumbs(const char *in, const char *dir)
{
	FILE *f = fopen(in, "rb");
	struct record *r = calloc(1, sizeof(*r));
	unsigned n = 0, k = 0;
	uint32_t prev_sum = 0;

	if (!f || !r)
		return 1;
	mkdir(dir, DIR_MODE);
	while (fread(r, sizeof(*r), 1, f) == 1) {
		uint32_t sum = r->fb_id;

		n++;
		if (!r->fb_id || r->map_kind == MAP_NONE || r->map_kind == MAP_FAILED_KIND)
			continue;
		for (unsigned i = 0; i < TILES_X_MAX * TILES_Y_MAX; i++)
			sum = sum * 31u + r->px[i];
		if (sum == prev_sum)
			continue;
		prev_sum = sum;

		char path[512];

		snprintf(path, sizeof(path), "%s/%04u-r%05u-fb%u.ppm", dir, k++, n - 1, r->fb_id);
		FILE *o = fopen(path, "wb");

		if (!o)
			return 1;
		fprintf(o, "P6\n%u %u\n255\n", r->tiles_x, r->tiles_y);
		for (unsigned ty = 0; ty < r->tiles_y; ty++)
			for (unsigned tx = 0; tx < r->tiles_x; tx++) {
				uint32_t v = r->px[ty * TILES_X_MAX + tx];
				uint8_t rgb[CHANNELS] = {
					(uint8_t)(v >> (2 * CHANNEL_BITS)),
					(uint8_t)(v >> CHANNEL_BITS), (uint8_t)v };

				fwrite(rgb, 1, sizeof(rgb), o);
			}
		fclose(o);
	}
	printf("%u distinct frames of %u records\n", k, n);
	return 0;
}

int
main(int argc, char **argv)
{
	const char *card = DEFAULT_CARD, *out = NULL;
	unsigned crtc = 0, seconds = DEFAULT_SECONDS, tol = 0;
	int verbose = 0, use_key = 0, opt;
	uint32_t key = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: %s grab|check|thumbs ...\n", argv[0]);
		return 2;
	}
	const char *cmd = argv[1];

	optind = 2;
	while ((opt = getopt(argc, argv, "D:c:t:o:r:k:v")) != -1) {
		switch (opt) {
		case 'D': card = optarg; break;
		case 'c': crtc = (unsigned)atoi(optarg); break;
		case 't': seconds = (unsigned)atoi(optarg); break;
		case 'o': out = optarg; break;
		case 'r': tol = (unsigned)atoi(optarg); break;
		case 'v': verbose = 1; break;
		case 'k': use_key = 1; key = (uint32_t)strtoul(optarg, NULL, 16) & XRGB_RGB_MASK; break;
		default: return 2;
		}
	}
	if (!strcmp(cmd, "grab") && out)
		return grab(card, crtc, seconds, out);
	if (!strcmp(cmd, "check") && optind < argc)
		return check(argv[optind], tol, verbose, use_key, key);
	if (!strcmp(cmd, "thumbs") && optind + 1 < argc)
		return thumbs(argv[optind], argv[optind + 1]);
	fprintf(stderr, "usage: %s grab [-D card] [-c crtc] [-t s] -o FILE | check [-r tol] [-k rgb] [-v] FILE | thumbs FILE DIR\n",
		argv[0]);
	return 2;
}
